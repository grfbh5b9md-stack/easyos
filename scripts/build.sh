#!/bin/sh
# easyOS build driver.
#
#   ./scripts/build.sh fetch      download kernel + packages
#   ./scripts/build.sh rootfs     assemble build/rootfs
#   ./scripts/build.sh initramfs  pack build/initramfs.cpio.gz
#   ./scripts/build.sh iso        build build/easyos.iso
#   ./scripts/build.sh all
#
# Everything is fetched from a public Alpine mirror; no Linux host needed.

set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CACHE="$ROOT/.cache"
BUILD="$ROOT/build"
APKDIR="$CACHE/apks"

MIRROR=${MIRROR:-https://mirrors.aliyun.com/alpine}
BRANCH=${BRANCH:-v3.24}

PACKAGES="tzdata busybox busybox-binsh bash coreutils grep sed gawk findutils tar less nano mount util-linux-misc ncurses-terminfo-base"
# X11: the server plus libinput. mesa/llvmpipe is ~180 MB installed and only
# buys GL acceleration - Xorg runs fine without it (glamor falls back).
X11_PACKAGES="xorg-server xf86-input-libinput xkeyboard-config eudev fluxbox polybar tint2 xterm feh font-dejavu mc mousepad galculator xclock gdk-pixbuf-loaders adwaita-icon-theme"
X11_SKIP="llvm22-libs mesa spirv-tools libglvnd mesa-dri-gallium"

say() { printf '\033[1;36m==>\033[0m %s\n' "$*"; }
die() { printf '\033[1;31merror:\033[0m %s\n' "$*" >&2; exit 1; }

get() { # get URL DEST
	if [ -s "$2" ]; then return 0; fi
	mkdir -p "$(dirname "$2")"
	curl -fsSL --retry 3 --retry-delay 2 -m 600 -o "$2.part" "$1" || die "download failed: $1"
	mv "$2.part" "$2"
}

# ------------------------------------------------------------------ fetch
do_fetch() {
	mkdir -p "$CACHE" "$APKDIR"
	say "index $BRANCH"
	for repo in main community; do
		get "$MIRROR/$BRANCH/$repo/x86_64/APKINDEX.tar.gz" "$CACHE/APKINDEX-$repo.tar.gz"
		tar -xOf "$CACHE/APKINDEX-$repo.tar.gz" APKINDEX > "$CACHE/APKINDEX-$repo"
	done
	cat "$CACHE/APKINDEX-main" "$CACHE/APKINDEX-community" > "$CACHE/APKINDEX"

	say "resolving userland"
	if [ "${WITH_X11:-1}" = "1" ]; then
		roots="$PACKAGES $X11_PACKAGES"
	else
		roots="$PACKAGES"
	fi
	python3 "$ROOT/scripts/resolve.py" "$CACHE/APKINDEX" $roots > "$CACHE/pkgs.raw"
	skip=""
	for s in $X11_SKIP; do skip="$skip -e ^$s\$"; done
	# shellcheck disable=SC2086
	grep -vE "($(echo $X11_SKIP | tr ' ' '|')) " "$CACHE/pkgs.raw" > "$CACHE/pkgs.txt" || cp "$CACHE/pkgs.raw" "$CACHE/pkgs.txt"
	cut -d' ' -f1 "$CACHE/pkgs.txt" | tr '\n' ' ' | fold -w 76 | sed 's/^/    /'
	echo

	say "downloading packages"
	while read -r name ver; do
		if [ ! -f "$APKDIR/$name-$ver.apk" ]; then
			get "$MIRROR/$BRANCH/main/x86_64/$name-$ver.apk" "$APKDIR/$name-$ver.apk" 2>/dev/null ||
				get "$MIRROR/$BRANCH/community/x86_64/$name-$ver.apk" "$APKDIR/$name-$ver.apk"
		fi
	done < "$CACHE/pkgs.txt"

	kver=$(awk '$1=="linux-lts"{print $2}' "$CACHE/pkgs.txt" 2>/dev/null || true)
	if [ -z "${kver:-}" ]; then
		kver=$(grep -A1 '^P:linux-lts$' "$CACHE/APKINDEX" | sed -n 's/^V://p' | head -1)
	fi
	[ -n "$kver" ] || die "cannot find linux-lts version"
	echo "$kver" > "$CACHE/kver"
	say "downloading kernel linux-lts-$kver (large)"
	get "$MIRROR/$BRANCH/main/x86_64/linux-lts-$kver.apk" "$CACHE/linux-lts-$kver.apk"

	# UEFI bootloader: systemd-boot, taken from a Debian package
	if [ ! -f "$CACHE/sdboot/usr/lib/systemd/boot/efi/systemd-bootx64.efi" ]; then
		debver=${SDBOOT_VER:-257.13-1~deb13u1}
		say "downloading systemd-boot $debver"
		get "${DEBIAN:-https://mirrors.aliyun.com/debian}/pool/main/s/systemd/systemd-boot-efi_${debver}_amd64.deb" \
			"$CACHE/sdboot.deb"
		rm -rf "$CACHE/sdboot" "$CACHE/deb"
		mkdir -p "$CACHE/sdboot" "$CACHE/deb"
		( cd "$CACHE/deb" && ar x ../sdboot.deb && tar -xf data.tar.* \
			./usr/lib/systemd/boot/efi/systemd-bootx64.efi )
		mv "$CACHE/deb/usr/lib/systemd" "$CACHE/sdboot/usr/" 2>/dev/null ||
			mkdir -p "$CACHE/sdboot/usr" && mv "$CACHE/deb/usr/lib" "$CACHE/sdboot/usr/"
		rm -rf "$CACHE/deb"
	fi
}

# ----------------------------------------------------------------- rootfs
do_rootfs() {
	[ -f "$CACHE/pkgs.txt" ] || die "run 'fetch' first"
	mkdir -p "$BUILD"
	rm -rf "$BUILD/rootfs"
	root="$BUILD/rootfs"
	mkdir -p "$root"/{bin,sbin,etc,proc,sys,dev,tmp,run,root,usr/bin,usr/sbin,usr/lib,var/log,lib}

	say "unpacking userland"
	while read -r name ver; do
		tar -xzf "$APKDIR/$name-$ver.apk" -C "$root" --exclude='.PKGINFO' --exclude='.SIGN.*' \
			--exclude='.post-*' --exclude='.pre-*' --exclude='.trigger' 2>/dev/null ||
			die "unpack failed: $name"
	done < "$CACHE/pkgs.txt"

	say "installing easyOS files"
	cp -R "$ROOT/src/rootfs/." "$root/"
	chmod 755 "$root/init"

	mkdir -p "$root/usr/bin"
	for bin in easyde easyde-x easytui easyboot; do
		[ -f "$BUILD/bin/$bin" ] && cp "$BUILD/bin/$bin" "$root/usr/bin/$bin"
	done
	chmod 755 "$root/usr/bin/"* 2>/dev/null || true

	# GTK's stock icons are SVG in Adwaita, and this image has no working SVG
	# decoder - drop the scalable set so GTK falls back to the PNG sizes
	rm -rf "$root"/usr/share/icons/Adwaita/scalable
	python3 - "$root/usr/share/icons/Adwaita/index.theme" <<'EOF'
import sys
p = sys.argv[1]
try:
    lines = open(p).read().split("\n")
except OSError:
    sys.exit(0)
out = []
for ln in lines:
    if "scalable" in ln:
        ln = ",".join(t for t in ln.split(",") if "scalable" not in t) if ln.startswith(("Directories", "ScaledDirectories", "Context")) and "=" in ln else ln
        ln = ln.replace("scalable/", "")
    out.append(ln)
open(p, "w").write("\n".join(out))
EOF

	# passwd/group/shadow and a couple of dirs the GNU tools expect
	mkdir -p "$root/usr/share/terminfo" "$root/etc/profile.d" "$root/root"
	printf 'root:x:0:0:root:/root:/bin/bash\nnobody:x:65534:65534:nobody:/:/sbin/nologin\n' > "$root/etc/passwd"
	printf 'root:x:0:root\nnobody:x:65534:\n' > "$root/etc/group"
	printf 'root:x:0:0:99999:7:::\n' > "$root/etc/shadow"
	chmod 600 "$root/etc/shadow"
	printf 'easyos\n' > "$root/etc/hostname"

	# artwork: boot splash + desktop wallpaper (optional, needs docs/art/*.png)
	if python3 -c "import PIL" 2>/dev/null; then
		boot=$(ls -t "$ROOT"/docs/art/boot*.png 2>/dev/null | head -1 || true)
		wall=$(ls -t "$ROOT"/docs/art/wall*.png 2>/dev/null | head -1 || true)
		[ -n "${boot:-}" ] || boot=${wall:-}
		if [ -n "${boot:-}" ]; then
			mkdir -p "$root/usr/share/easyos"
			python3 "$ROOT/scripts/mksplash.py" "$boot" "$root/usr/share/easyos/splash.bin" | sed 's/^/    /'
			[ -n "${wall:-}" ] || wall=$boot
			python3 "$ROOT/scripts/mksplash.py" "$wall" "$root/usr/share/easyos/wallpaper.bin" --brand \
				--png "$root/usr/share/easyos/wallpaper.png" | sed 's/^/    /'
		fi
	fi

	kver=$(cat "$CACHE/kver")
	python3 "$ROOT/scripts/mkmodules.py" "$CACHE/linux-lts-$kver.apk" "$root" "$kver" | sed 's/^/    /'

	say "rootfs $(du -sh "$root" | cut -f1)"
}

# -------------------------------------------------------------- initramfs
do_initramfs() {
	[ -d "$BUILD/rootfs" ] || die "run 'rootfs' first"
	kver=$(cat "$CACHE/kver")
	say "packing initramfs"
	python3 "$ROOT/scripts/mkcpio.py" "$BUILD/rootfs" "$BUILD/initramfs.cpio.gz"
	if [ ! -f "$BUILD/vmlinuz" ]; then
		tar -xOf "$CACHE/linux-lts-$kver.apk" boot/vmlinuz-lts > "$BUILD/vmlinuz"
	fi
	cp "$BUILD/initramfs.cpio.gz" "$BUILD/easyos-initramfs.cpio.gz"
	ls -lh "$BUILD/vmlinuz" "$BUILD/initramfs.cpio.gz" | sed 's/^/    /'
}

case "${1:-all}" in
fetch) do_fetch ;;
rootfs) do_rootfs ;;
initramfs) do_initramfs ;;
iso) python3 "$ROOT/scripts/mkiso.py" ;;
all)
	do_fetch
	do_rootfs
	do_initramfs
	python3 "$ROOT/scripts/mkiso.py" || say "iso step skipped (missing bootloader files)"
	;;
*) die "unknown stage: $1" ;;
esac
