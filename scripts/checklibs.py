#!/usr/bin/env python3
"""Check that every shared library an ELF binary needs exists in the rootfs.

Usage: checklibs.py ROOTFS [dir ...]
Exits non-zero when something is missing, which is the fastest way to catch
a broken userland without booting anything.
"""

import os
import struct
import sys

DT_NEEDED = 1


def elf_needed(path):
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:4] != b"\x7fELF" or data[4] != 2:  # 64-bit only
        return []
    e_shoff = struct.unpack_from("<Q", data, 0x28)[0]
    e_shentsize = struct.unpack_from("<H", data, 0x3A)[0]
    e_shnum = struct.unpack_from("<H", data, 0x3C)[0]

    dyn = None
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_type = struct.unpack_from("<I", data, off + 4)[0]
        if sh_type == 6:  # SHT_DYNAMIC
            dyn_off = struct.unpack_from("<Q", data, off + 0x18)[0]
            dyn_size = struct.unpack_from("<Q", data, off + 0x20)[0]
            dyn_link = struct.unpack_from("<I", data, off + 0x28)[0]
            dyn = (dyn_off, dyn_size, dyn_link)
            break
    if dyn is None:
        return []

    dyn_off, dyn_size, strtab_idx = dyn
    stroff = None
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        if i == strtab_idx:
            stroff = struct.unpack_from("<Q", data, off + 0x18)[0]
    if stroff is None:
        return []

    needed = []
    for pos in range(dyn_off, dyn_off + dyn_size, 16):
        tag, val = struct.unpack_from("<qQ", data, pos)
        if tag == 0:
            break
        if tag == DT_NEEDED:
            end = data.index(b"\0", stroff + val)
            needed.append(data[stroff + val:end].decode())
    return needed


def main():
    if len(sys.argv) < 2:
        sys.stderr.write(__doc__)
        return 2
    root = sys.argv[1]
    dirs = sys.argv[2:] or ["bin", "sbin", "usr/bin", "usr/sbin"]

    have = set()
    for base in ("lib", "usr/lib", "lib64", "usr/lib64"):
        d = os.path.join(root, base)
        if os.path.isdir(d):
            for f in os.listdir(d):
                have.add(f)

    missing = {}
    checked = 0
    for d in dirs:
        full = os.path.join(root, d)
        if not os.path.isdir(full):
            continue
        for f in sorted(os.listdir(full)):
            p = os.path.join(full, f)
            if not os.path.isfile(p) or os.path.islink(p):
                continue
            try:
                need = elf_needed(p)
            except Exception:
                continue
            if need:
                checked += 1
            for lib in need:
                # musl's loader resolves libc.so to itself, no file needed
                if lib.startswith("ld-musl") or lib == "libc.so" or lib in have:
                    continue
                missing.setdefault(lib, []).append("%s/%s" % (d, f))

    print("checked %d dynamic binaries" % checked)
    if missing:
        for lib, users in sorted(missing.items()):
            print("MISSING %-32s needed by %s" % (lib, ", ".join(users[:4])))
        return 1
    print("all shared libraries resolved")
    return 0


if __name__ == "__main__":
    sys.exit(main())
