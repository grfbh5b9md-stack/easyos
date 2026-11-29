#!/bin/sh
# Assemble a compile sysroot with the X11 headers, so easyDE can be built as
# an X client on a Mac (or anywhere) with the musl zig toolchain.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CACHE="$ROOT/.cache"
SYS="$CACHE/sysroot"
APKDEV="$CACHE/apkdev"
MIRROR=${MIRROR:-https://mirrors.aliyun.com/alpine}
BRANCH=${BRANCH:-v3.24}

DEV="libx11-dev xorgproto libxcb-dev libxau-dev libxdmcp-dev xtrans"

say() { printf '\033[1;36m==>\033[0m %s\n' "$*"; }

mkdir -p "$APKDEV"
say "resolving headers"
python3 "$ROOT/scripts/resolve.py" "$CACHE/APKINDEX" $DEV > "$CACHE/devpkgs.txt"

say "downloading"
while read -r name ver; do
	f="$APKDEV/$name-$ver.apk"
	[ -f "$f" ] && continue
	for repo in main community; do
		curl -fsS -m 90 -o "$f" "$MIRROR/$BRANCH/$repo/x86_64/$name-$ver.apk" 2>/dev/null && break
	done
done < "$CACHE/devpkgs.txt"

say "extracting into $SYS"
rm -rf "$SYS"
mkdir -p "$SYS/usr/include" "$SYS/usr/lib"
for f in "$APKDEV"/*.apk; do
	tar -xzf "$f" -C "$SYS" --exclude='.PKGINFO' --exclude='.SIGN.*' \
		--exclude='.post-*' --exclude='.pre-*' --exclude='.trigger' 2>/dev/null || true
done

# the linker needs the runtime libraries too: take them from the guest rootfs
say "adding runtime libs"
for lib in libX11.so.6 libXau.so.6 libXdmcp.so.6 libxcb.so.1 libbsd.so.0 libmd.so.0; do
	src="$ROOT/build/rootfs/usr/lib/$lib"
	[ -f "$src" ] && cp "$src" "$SYS/usr/lib/$lib"
done
for base in X11 Xau Xdmcp xcb; do
	if [ -f "$SYS/usr/lib/lib$base.so.6.0.0" ] && [ ! -e "$SYS/usr/lib/lib$base.so" ]; then
		ln -sf "lib$base.so.6.0.0" "$SYS/usr/lib/lib$base.so"
	fi
done
for pair in "libX11.so:libX11.so.6" "libXau.so:libXau.so.6" "libXdmcp.so:libXdmcp.so.6" "libxcb.so:libxcb.so.1"; do
	link=${pair%%:*}
	target=${pair##*:}
	[ -e "$SYS/usr/lib/$link" ] || ln -sf "$target" "$SYS/usr/lib/$link"
done

say "sysroot $(du -sh "$SYS" | cut -f1) at $SYS"
