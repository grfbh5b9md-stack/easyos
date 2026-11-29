#!/bin/sh
# Boot easyOS headless, wait, grab a screenshot of the graphical desktop,
# then quit. Handy for checking the UI without a window.
#
#   ./scripts/screenshot.sh out.png [seconds]
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build"
ESP="$BUILD/esp"
OUT=${1:-$BUILD/shot.png}
WAIT=${2:-20}
QEMU=${QEMU:-qemu-system-x86_64}
PREFIX=$(brew --prefix 2>/dev/null || echo /opt/homebrew)
PPM="$BUILD/shot.ppm"

cp "$PREFIX/share/qemu/edk2-i386-vars.fd" "$BUILD/efivars.fd"
rm -f "$PPM" "$BUILD/serial.log"

{
	sleep "$WAIT"
	echo "screendump $PPM"
	sleep 2
	echo quit
} | "$QEMU" \
	-machine q35 -m 1024 -smp 2 \
	-drive if=pflash,format=raw,readonly=on,file="$PREFIX/share/qemu/edk2-x86_64-code.fd" \
	-drive if=pflash,format=raw,file="$BUILD/efivars.fd" \
	-drive file="fat:rw:$ESP",format=raw,if=none,id=esp \
	-device virtio-blk-pci,drive=esp \
	-vga std \
	-vnc 127.0.0.1:9 -monitor stdio -serial "file:$BUILD/serial.log" >/dev/null 2>&1 || true

if [ ! -f "$PPM" ]; then
	echo "no screenshot produced; see $BUILD/serial.log" >&2
	exit 1
fi

python3 - "$PPM" "$OUT" <<'EOF'
import sys
from PIL import Image
Image.open(sys.argv[1]).save(sys.argv[2])
print("wrote", sys.argv[2])
EOF
