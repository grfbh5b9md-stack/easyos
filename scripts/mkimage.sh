#!/bin/sh
# Build a bootable UEFI USB image (GPT + FAT32 ESP with systemd-boot).
#
#   ./scripts/mkimage.sh            -> build/easyos-usb.img
#
# Write it to a stick with:
#   sudo dd if=build/easyos-usb.img of=/dev/diskN bs=4m
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build"
ESP="$BUILD/esp"
IMG="$BUILD/easyos-usb.img"
MNT="$BUILD/mnt"

[ -f "$BUILD/vmlinuz" ] || { echo "run build.sh initramfs first" >&2; exit 1; }
[ -f "$BUILD/initramfs.cpio.gz" ] || { echo "run build.sh initramfs first" >&2; exit 1; }

EFI_SRC=${EFI_SRC:-$ROOT/.cache/sdboot/usr/lib/systemd/boot/efi/systemd-bootx64.efi}
[ -f "$EFI_SRC" ] || { echo "missing bootloader: $EFI_SRC" >&2; exit 1; }

say() { printf '\033[1;36m==>\033[0m %s\n' "$*"; }

say "staging esp"
rm -rf "$ESP"
mkdir -p "$ESP/EFI/BOOT" "$ESP/loader/entries"
cp "$EFI_SRC" "$ESP/EFI/BOOT/BOOTX64.EFI"
cp "$BUILD/vmlinuz" "$ESP/vmlinuz"
cp "$BUILD/initramfs.cpio.gz" "$ESP/initrd.gz"

cat > "$ESP/loader/loader.conf" <<'EOF'
default easyos
timeout 0
console-mode max
EOF

cat > "$ESP/loader/entries/easyos.conf" <<'EOF'
title   easyOS 0.1
linux   /vmlinuz
initrd  /initrd.gz
options console=tty0 console=ttyS0,115200 quiet loglevel=3 vt.global_cursor_default=0
EOF

# If the firmware gives up and drops to the EFI Shell, this runs by itself.
cat > "$ESP/startup.nsh" <<'EOF2'
@echo -off
for %d in fs0 fs1 fs2 fs3
  if exist %d:\EFI\BOOT\BOOTX64.EFI then
    %d:\EFI\BOOT\BOOTX64.EFI
  endif
endfor
EOF2

say "creating gpt/fat32 image"
python3 "$ROOT/scripts/mkdisk.py" "$ESP" "$IMG" 128 | sed 's/^/    /'
ls -lh "$IMG" | sed 's/^/    /'
say "done: $IMG"
