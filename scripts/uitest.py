#!/usr/bin/env python3
"""Drive the easyOS desktop over QMP and save screenshots.

Boots the image headless, waits, then performs a scripted pointer sequence
so the GUI can be checked without a human at the keyboard.

Usage: uitest.py OUTDIR [--wait 45]
"""

import json
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
SOCK = "/tmp/easyos-qmp.sock"

W, H = 1280, 800


def qemu_cmd():
    prefix = subprocess.run(["brew", "--prefix"], capture_output=True, text=True).stdout.strip()
    fw = os.path.join(prefix, "share/qemu/edk2-x86_64-code.fd")
    vars_fd = os.path.join(BUILD, "efivars.fd")
    subprocess.run(["cp", os.path.join(prefix, "share/qemu/edk2-i386-vars.fd"), vars_fd], check=True)
    return [
        "qemu-system-x86_64",
        "-machine", "q35", "-m", "1024", "-smp", "2",
        "-drive", f"if=pflash,format=raw,readonly=on,file={fw}",
        "-drive", f"if=pflash,format=raw,file={vars_fd}",
        "-drive", f"file=fat:rw:{BUILD}/esp,format=raw,if=none,id=esp",
        "-device", "virtio-blk-pci,drive=esp",
        "-vga", "std",
        "-display", "none",
        "-serial", f"file:{BUILD}/serial.log",
        "-qmp", f"unix:{SOCK},server,nowait",
    ]


class Qmp:
    pos = [W // 2, H // 2]

    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        for _ in range(100):
            try:
                self.sock.connect(path)
                break
            except OSError:
                time.sleep(0.1)
        self.f = self.sock.makefile("rw")
        self.f.readline()  # greeting
        self.cmd("qmp_capabilities")

    def cmd(self, name, **args):
        msg = {"execute": name}
        if args:
            msg["arguments"] = args
        self.f.write(json.dumps(msg) + "\n")
        self.f.flush()
        while True:
            line = self.f.readline()
            if not line:
                raise RuntimeError("qmp closed")
            obj = json.loads(line)
            if "return" in obj or "error" in obj:
                return obj

    def abs_to(self, px, py):
        """Move the pointer with relative events (works for ps/2 and usb mice)."""
        cur = self.pos
        dx, dy = px - cur[0], py - cur[1]
        self.pos = [px, py]
        while dx or dy:
            sx = max(-40, min(40, dx))
            sy = max(-40, min(40, dy))
            events = []
            if sx:
                events.append({"type": "rel", "data": {"axis": "x", "value": sx}})
            if sy:
                events.append({"type": "rel", "data": {"axis": "y", "value": sy}})
            self.cmd("input-send-event", events=events)
            dx -= sx
            dy -= sy
            time.sleep(0.02)
        time.sleep(0.2)

    def click(self):
        self.cmd("input-send-event", events=[
            {"type": "btn", "data": {"down": True, "button": "left"}}])
        time.sleep(0.12)
        self.cmd("input-send-event", events=[
            {"type": "btn", "data": {"down": False, "button": "left"}}])
        time.sleep(0.6)

    def shot(self, path):
        self.cmd("screendump", filename=path)
        for _ in range(50):
            if os.path.exists(path):
                time.sleep(0.3)
                return
            time.sleep(0.1)


def main():
    if len(sys.argv) < 2:
        sys.stderr.write(__doc__)
        return 2
    outdir = sys.argv[1]
    wait = 45
    if "--wait" in sys.argv:
        wait = int(sys.argv[sys.argv.index("--wait") + 1])
    os.makedirs(outdir, exist_ok=True)
    if os.path.exists(SOCK):
        os.unlink(SOCK)

    log = open(os.path.join(BUILD, "serial.log"), "w")
    proc = subprocess.Popen(qemu_cmd(), stdout=subprocess.DEVNULL, stderr=log)
    try:
        qmp = Qmp(SOCK)
        time.sleep(wait)

        ppm = "/tmp/ui-%d.ppm"
        qmp.shot(ppm % 1)              # initial desktop
        qmp.abs_to(29, 120)            # Files icon in the dock
        qmp.click()
        qmp.shot(ppm % 2)              # files window open
        qmp.abs_to(29, 174)            # About icon
        qmp.click()
        qmp.shot(ppm % 3)              # about window as well
        qmp.abs_to(400, 300)           # park the pointer in the desktop
        qmp.shot(ppm % 4)
        print("done")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()

    from PIL import Image
    for i in (1, 2, 3):
        src = ppm % i
        if os.path.exists(src):
            dst = os.path.join(outdir, "ui%d.png" % i)
            Image.open(src).save(dst)
            print("wrote", dst)
    return 0


if __name__ == "__main__":
    sys.exit(main())
