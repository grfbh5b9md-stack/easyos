#!/bin/sh
# Boot easyOS under qemu with UEFI firmware - the firmware framebuffer is
# what easyDE draws into.
#
#   ./scripts/run.sh              windowed (cocoa)
#   ./scripts/run.sh --headless   no window, VNC on 127.0.0.1:9
#   ./scripts/run.sh --serial     console on this terminal instead of tty2
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build"
IMG="$BUILD/easyos-usb.img"
QEMU=${QEMU:-qemu-system-x86_64}

command -v "$QEMU" >/dev/null 2>&1 || { echo "qemu-system-x86_64 not found" >&2; exit 1; }
[ -f "$IMG" ] || { echo "run 'make image' first" >&2; exit 1; }

PREFIX=$(brew --prefix 2>/dev/null || echo /opt/homebrew)
CODE_FD=${CODE_FD:-$PREFIX/share/qemu/edk2-x86_64-code.fd}
VARS_FD="$BUILD/efivars.fd"
[ -f "$CODE_FD" ] || { echo "missing $CODE_FD" >&2; exit 1; }
cp "$PREFIX/share/qemu/edk2-i386-vars.fd" "$VARS_FD"

display="-display cocoa"
serial="-serial file:$BUILD/serial.log"
for arg in "$@"; do
	case "$arg" in
	--headless) display="-vnc 127.0.0.1:9" ;;
	--serial) serial="-serial mon:stdio" ;;
	esac
done

# shellcheck disable=SC2086
exec "$QEMU" \
	-machine q35 -m 1024 -smp 2 \
	-drive if=pflash,format=raw,readonly=on,file="$CODE_FD" \
	-drive if=pflash,format=raw,file="$VARS_FD" \
	-drive "file=$IMG",format=raw,if=none,id=disk \
	-device virtio-blk-pci,drive=disk \
	-vga std $display $serial
