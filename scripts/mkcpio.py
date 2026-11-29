#!/usr/bin/env python3
"""Pack a directory into a newc cpio archive owned by root, for initramfs.

Usage: mkcpio.py ROOTFS OUT.cpio[.gz]
macOS bsdcpio cannot force uid/gid, so we write the archive ourselves.
"""

import gzip
import os
import stat
import sys

S_IFDIR = stat.S_IFDIR
S_IFREG = stat.S_IFREG
S_IFLNK = stat.S_IFLNK
S_IFCHR = stat.S_IFCHR
S_IFBLK = stat.S_IFBLK


def pad4(n):
    return (4 - (n % 4)) % 4


def write_entry(out, name, mode, data, ino, nlink, rdevmajor=0, rdevminor=0):
    namez = name.encode() + b"\0"
    fields = [
        ino,
        mode,
        0,  # uid
        0,  # gid
        nlink,
        0,  # mtime
        len(data),
        0,  # devmajor
        0,  # devminor
        rdevmajor,
        rdevminor,
        len(namez),
        0,  # check
    ]
    hdr = b"070701" + b"".join(b"%08X" % f for f in fields)
    out.write(hdr)
    out.write(namez)
    out.write(b"\0" * pad4(110 + len(namez)))
    out.write(data)
    out.write(b"\0" * pad4(len(data)))


def main():
    if len(sys.argv) < 3:
        sys.stderr.write(__doc__)
        return 2
    root, dest = sys.argv[1], sys.argv[2]

    gz = dest.endswith(".gz")
    raw = gzip.open(dest, "wb", compresslevel=9) if gz else open(dest, "wb")

    entries = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        filenames.sort()
        for name in dirnames + filenames:
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root)
            entries.append(rel)
    entries.sort(key=lambda p: (p.count("/"), p))

    ino = 1
    # root dir first
    st = os.lstat(root)
    write_entry(raw, ".", S_IFDIR | 0o755, b"", ino, 2)
    ino += 1

    for rel in entries:
        full = os.path.join(root, rel)
        st = os.lstat(full)
        name = rel
        mode = st.st_mode
        if stat.S_ISDIR(mode):
            write_entry(raw, name, S_IFDIR | (mode & 0o7777), b"", ino, 2)
        elif stat.S_ISLNK(mode):
            write_entry(raw, name, S_IFLNK | 0o777, os.readlink(full).encode(), ino, 1)
        elif stat.S_ISREG(mode):
            with open(full, "rb") as fh:
                data = fh.read()
            write_entry(raw, name, S_IFREG | (mode & 0o7777), data, ino, 1)
        elif stat.S_ISCHR(mode) or stat.S_ISBLK(mode):
            kind = S_IFCHR if stat.S_ISCHR(mode) else S_IFBLK
            major, minor = os.major(st.st_rdev), os.minor(st.st_rdev)
            write_entry(raw, name, kind | (mode & 0o7777), b"", ino, 1, major, minor)
        else:
            continue
        ino += 1

    # trailer
    write_entry(raw, "TRAILER!!!", 0, b"", 0, 1)
    raw.close()

    print("packed %d entries -> %s (%.1f MiB)" % (len(entries) + 2, dest,
                                                  os.path.getsize(dest) / 1048576))
    return 0


if __name__ == "__main__":
    sys.exit(main())
