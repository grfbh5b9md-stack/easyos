#!/usr/bin/env python3
"""Boot the image, click dock icons by index (re-detecting them each time), screenshot."""
import json
import os
import socket
import subprocess
import sys
import time

from PIL import Image

IMG = sys.argv[1] if len(sys.argv) > 1 else "/tmp/app1.qcow2"
OUT = sys.argv[2] if len(sys.argv) > 2 else "/tmp/apps.png"
PICKS = [int(x) for x in (sys.argv[3].split(",") if len(sys.argv) > 3 else ["1", "3"])]
W, H = 1280, 800
SOCK = "/tmp/qapps.sock"

prefix = subprocess.run(["brew", "--prefix"], capture_output=True, text=True).stdout.strip()
vars_fd = "/tmp/efi-apps.fd"
subprocess.run(["cp", f"{prefix}/share/qemu/edk2-i386-vars.fd", vars_fd], check=True)

cmd = [
    "qemu-system-x86_64", "-machine", "q35,i8042=off", "-accel", "tcg,tb-size=1024",
    "-cpu", "Skylake-Client", "-smp", "2", "-m", "2048",
    "-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={prefix}/share/qemu/edk2-x86_64-code.fd",
    "-drive", f"if=pflash,format=raw,unit=1,file={vars_fd}",
    "-device", "virtio-vga", "-usb",
    "-device", "usb-kbd,bus=usb-bus.0", "-device", "usb-tablet,bus=usb-bus.0",
    "-drive", f"if=none,media=disk,id=d0,file={IMG}", "-device", "ide-hd,bus=ide.0,drive=d0",
    "-display", "none", "-serial", "file:/tmp/apps.log",
    "-qmp", f"unix:{SOCK},server,nowait",
]
if os.path.exists(SOCK):
    os.unlink(SOCK)
proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
for _ in range(200):
    try:
        sock.connect(SOCK)
        break
    except OSError:
        time.sleep(0.1)
fh = sock.makefile("rw")
fh.readline()


def qmp(name, **args):
    msg = {"execute": name}
    if args:
        msg["arguments"] = args
    fh.write(json.dumps(msg) + "\n")
    fh.flush()
    while True:
        obj = json.loads(fh.readline())
        if "return" in obj or "error" in obj:
            return obj


def shot(ppm):
    qmp("screendump", filename=ppm)
    time.sleep(2)
    img = Image.open(ppm).convert("RGB")
    img.save(ppm.replace(".ppm", ".png"))
    return img


def dock_icons(img):
    """x centres of the cyan-bordered icons in the bottom strip."""
    px = img.load()
    cols = []
    for x in range(img.width):
        seen = False
        for y in range(img.height - 80, img.height - 4):
            r, g, b = px[x, y]
            if g > 150 and b > 170 and r < 110:
                seen = True
                break
        if seen:
            cols.append(x)
    groups = []
    for x in cols:
        if groups and x - groups[-1][-1] <= 4:
            groups[-1].append(x)
        else:
            groups.append([x])
    return [(g[0] + g[-1]) // 2 for g in groups if len(g) > 8]


qmp("qmp_capabilities")
time.sleep(60)

for idx in PICKS:
    img = shot("/tmp/click-%d.ppm" % idx)
    xs = dock_icons(img)
    if idx >= len(xs):
        print("no icon #%d (found %d)" % (idx, len(xs)))
        continue
    x, y = xs[idx], H - 34
    print("click icon #%d at %d,%d" % (idx, x, y))
    qmp("input-send-event", events=[
        {"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / (W - 1))}},
        {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / (H - 1))}}])
    time.sleep(0.5)
    qmp("input-send-event", events=[{"type": "btn", "data": {"down": True, "button": "left"}}])
    time.sleep(0.2)
    qmp("input-send-event", events=[{"type": "btn", "data": {"down": False, "button": "left"}}])
    time.sleep(4)

shot(OUT.replace(".png", ".ppm"))
proc.terminate()
proc.wait(timeout=10)
print("done ->", OUT)
