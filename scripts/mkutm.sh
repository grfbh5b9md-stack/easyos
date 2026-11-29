#!/bin/sh
# Create an easyOS virtual machine inside UTM, with the disk already attached
# and UEFI boot switched on.
#
# UTM has no headless "create VM with a drive" API, so this works in two
# steps: let UTM generate a configuration that is valid for its own version,
# then patch in the disk image and the UEFI flag.
#
#   ./scripts/mkutm.sh
#
# macOS will ask "Terminal wants to control UTM" the first time - allow it.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build"
IMG="$BUILD/easyos.qcow2"
NAME=${NAME:-easyOS}

[ -f "$IMG" ] || { echo "run 'make utm' first" >&2; exit 1; }

say() { printf '\033[1;36m==>\033[0m %s\n' "$*"; }

say "asking UTM to create '$NAME'"
if ! osascript <<EOF
tell application "UTM"
	make new virtual machine with properties {backend:qemu, configuration:{name:"$NAME", architecture:"x86_64", memory:1024, cores:2}}
end tell
EOF
then
	echo "UTM refused the AppleScript request." >&2
	echo "Open System Settings > Privacy & Security > Automation and allow this app" >&2
	echo "to control UTM, then run this script again." >&2
	exit 1
fi

DOCS="$HOME/Library/Containers/com.utmapp.UTM/Data/Documents"
BUNDLE="$DOCS/$NAME.utm"
if [ ! -d "$BUNDLE" ]; then
	BUNDLE=$(ls -d "$DOCS"/*.utm 2>/dev/null | tail -1 || true)
fi
[ -d "$BUNDLE" ] || { echo "cannot find the new .utm bundle in $DOCS" >&2; exit 1; }

say "attaching the disk and enabling UEFI in $(basename "$BUNDLE")"
mkdir -p "$BUNDLE/Data"
cp "$IMG" "$BUNDLE/Data/easyOS.qcow2"

python3 - "$BUNDLE" <<'PY'
import os, plistlib, sys, uuid

bundle = sys.argv[1]
path = os.path.join(bundle, "config.plist")
with open(path, "rb") as fh:
    cfg = plistlib.load(fh)

qemu = cfg.setdefault("QEMU", {})
qemu["UEFIBoot"] = True
qemu.setdefault("RNGDevice", True)

drives = cfg.setdefault("Drive", [])
drives[:] = [d for d in drives if d.get("ImageName") != "easyOS.qcow2"]
drives.append({
    "Identifier": str(uuid.uuid4()).upper(),
    "ImageName": "easyOS.qcow2",
    "ImageType": "disk",
    "Interface": "virtio",
    "ReadOnly": False,
})

with open(path, "wb") as fh:
    plistlib.dump(cfg, fh, fmt=plistlib.FMT_XML)

print("    disk : Data/easyOS.qcow2 (virtio)")
print("    uefi : on")
PY

say "done - open UTM and press play on '$NAME'"
