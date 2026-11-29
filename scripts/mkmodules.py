#!/usr/bin/env python3
"""Pick the handful of kernel modules easyOS needs and unpack them.

We do not ship the full 140 MB module tree. This script:
  * pulls a fixed list of modules out of the stock Alpine kernel package
  * decompresses them (no modprobe, so no compressed module support needed)
  * reads .modinfo depends= to order them correctly
  * writes /etc/modules.load, which init reads

Usage: mkmodules.py KERNEL_APK ROOTFS KVER
"""

import gzip
import os
import struct
import sys

WANT = [
    "kernel/drivers/input/mouse/psmouse.ko.gz",
    "kernel/drivers/input/evdev.ko.gz",
    "kernel/drivers/input/mousedev.ko.gz",
    "kernel/drivers/hid/hid.ko.gz",
    "kernel/drivers/hid/hid-generic.ko.gz",
    "kernel/drivers/hid/usbhid/usbhid.ko.gz",
    "kernel/drivers/usb/common/usb-common.ko.gz",
    "kernel/drivers/usb/common/usb-common.ko.gz",
    "kernel/drivers/usb/core/usbcore.ko.gz",
    "kernel/drivers/usb/host/uhci-hcd.ko.gz",
    "kernel/drivers/usb/host/ehci-hcd.ko.gz",
    "kernel/drivers/usb/host/ohci-hcd.ko.gz",
    "kernel/drivers/usb/host/uhci-hcd.ko.gz",
    "kernel/drivers/usb/host/ehci-hcd.ko.gz",
    "kernel/drivers/usb/host/ohci-hcd.ko.gz",
    "kernel/drivers/usb/host/xhci-hcd.ko.gz",
    "kernel/drivers/usb/host/xhci-pci.ko.gz",
]


def read_ko_strings(data):
    """Return the .modinfo strings of an ELF relocatable object."""
    if data[:4] != b"\x7fELF":
        return []
    shoff = struct.unpack_from("<Q", data, 0x28)[0]
    shentsize = struct.unpack_from("<H", data, 0x3A)[0]
    shnum = struct.unpack_from("<H", data, 0x3C)[0]
    shstrndx = struct.unpack_from("<H", data, 0x3E)[0]

    def sh(i):
        off = shoff + i * shentsize
        name, stype = struct.unpack_from("<II", data, off)
        offset = struct.unpack_from("<Q", data, off + 0x18)[0]
        size = struct.unpack_from("<Q", data, off + 0x20)[0]
        return name, stype, offset, size

    _, _, stroff, _ = sh(shstrndx)
    out = []
    for i in range(shnum):
        nameoff, stype, offset, size = sh(i)
        end = data.index(b"\0", stroff + nameoff)
        sname = data[stroff + nameoff:end].decode()
        if sname == ".modinfo":
            blob = data[offset:offset + size]
            out = [s.decode("utf-8", "replace") for s in blob.split(b"\0") if s]
    return out


def module_name(path):
    return os.path.basename(path).replace(".ko.gz", "").replace(".ko", "")


def main():
    if len(sys.argv) < 4:
        sys.stderr.write(__doc__)
        return 2
    apk, rootfs, kver = sys.argv[1], sys.argv[2], sys.argv[3]

    # read every wanted member out of the apk
    members = {}
    try:
        with gzip.open(apk, "rb") as fh:
            data = fh.read()
    except OSError as exc:
        sys.stderr.write("cannot read %s: %s\n" % (apk, exc))
        return 1

    # walk the tar stream by hand so we only keep what we need
    pos = 0
    while pos + 512 <= len(data):
        hdr = data[pos:pos + 512]
        if hdr[:1] == b"\0":
            break
        name = hdr[:100].split(b"\0")[0].decode()
        size = int(hdr[124:136].split(b"\0")[0].strip() or b"0", 8)
        body = data[pos + 512:pos + 512 + size]
        pos += 512 + ((size + 511) // 512) * 512
        for want in WANT:
            if name.endswith(want):
                members[want] = body
                if name.startswith("lib/modules/"):
                    kver = name.split("/")[2]
                break

    dest = os.path.join(rootfs, "lib/modules", kver)
    os.makedirs(dest, exist_ok=True)

    dest = os.path.join(rootfs, "lib/modules", kver)
    os.makedirs(dest, exist_ok=True)

    load_order = []
    deps_seen = {}
    for want, body in sorted(members.items()):
        blob = gzip.decompress(body)
        mod = module_name(want)
        modinfo = read_ko_strings(blob)
        deps = ""
        for line in modinfo:
            if line.startswith("depends="):
                deps = line.split("=", 1)[1]
        deps_seen[mod] = [d for d in deps.split(",") if d]

        outpath = os.path.join(dest, want.replace(".gz", ""))
        os.makedirs(os.path.dirname(outpath), exist_ok=True)
        with open(outpath, "wb") as fh:
            fh.write(blob)

    # topological order inside our little set
    done = set()

    def visit(mod, stack):
        if mod in done or mod not in deps_seen:
            return
        if mod in stack:
            return
        stack.add(mod)
        for dep in deps_seen[mod]:
            visit(dep, stack)
        stack.discard(mod)
        done.add(mod)
        load_order.append(mod)

    for mod in deps_seen:
        visit(mod, set())

    # modules.dep for good measure
    paths = {}
    for want in members:
        rel = want.replace(".gz", "")
        paths[module_name(want)] = "/lib/modules/%s/%s" % (kver, rel)

    with open(os.path.join(dest, "modules.dep"), "w") as fh:
        for mod, deps in deps_seen.items():
            if mod in paths:
                fh.write("%s: %s\n" % (paths[mod].replace("/lib/modules/%s/" % kver, ""),
                                        " ".join(paths.get(d, d + ".ko").replace("/lib/modules/%s/" % kver, "")
                                                 for d in deps)))

    with open(os.path.join(rootfs, "etc/modules.load"), "w") as fh:
        for mod in load_order:
            fh.write(paths.get(mod, mod) + "\n")

    extra = sorted(set(d for deps in deps_seen.values() for d in deps if d not in deps_seen))
    print("modules: %s" % " ".join(load_order))
    if extra:
        print("modules: assuming built-in: %s" % " ".join(extra))
    return 0


if __name__ == "__main__":
    sys.exit(main())
