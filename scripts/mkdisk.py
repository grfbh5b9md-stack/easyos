#!/usr/bin/env python3
"""Build a bootable UEFI disk image (GPT + FAT32 ESP) without root.

Writes the GPT by hand, then lets mtools format and fill the partition, so
the result is a plain .img you can dd onto a USB stick.

Usage: mkdisk.py ESPDIR OUT.img [SIZE_MB]
"""

import os
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib

SECTOR = 512
ESP_GUID = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")


def guid_bytes(u):
    return u.bytes_le


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def build_gpt(path, total_sectors, part_first, part_last, part_name):
    disk_guid = uuid.uuid4()
    part_guid = uuid.uuid4()

    # --- protective MBR
    mbr = bytearray(SECTOR)
    entry = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1,
                        min(total_sectors - 1, 0xFFFFFFFF))
    mbr[446:446 + 16] = entry
    mbr[510:512] = b"\x55\xAA"

    # --- partition entry
    entries = bytearray(128 * 128)
    name = part_name.encode("utf-16-le")[:72]
    entries[0:16] = guid_bytes(ESP_GUID)
    entries[16:32] = guid_bytes(part_guid)
    entries[32:40] = struct.pack("<Q", part_first)
    entries[40:48] = struct.pack("<Q", part_last)
    entries[48:56] = struct.pack("<Q", 0)
    entries[56:56 + len(name)] = name

    entries_crc = crc32(entries)

    def header(my_lba, alt_lba, entries_lba):
        hdr = bytearray(92)
        hdr[0:8] = b"EFI PART"
        struct.pack_into("<I", hdr, 8, 0x00010000)
        struct.pack_into("<I", hdr, 12, 92)
        struct.pack_into("<I", hdr, 16, 0)
        struct.pack_into("<I", hdr, 20, 0)
        struct.pack_into("<Q", hdr, 24, my_lba)
        struct.pack_into("<Q", hdr, 32, alt_lba)
        struct.pack_into("<Q", hdr, 40, 34)
        struct.pack_into("<Q", hdr, 48, total_sectors - 34)
        hdr[56:72] = guid_bytes(disk_guid)
        struct.pack_into("<Q", hdr, 72, entries_lba)
        struct.pack_into("<I", hdr, 80, 128)
        struct.pack_into("<I", hdr, 84, 128)
        struct.pack_into("<I", hdr, 88, entries_crc)
        struct.pack_into("<I", hdr, 16, crc32(bytes(hdr)))
        return bytes(hdr)

    with open(path, "r+b") as fh:
        fh.seek(0)
        fh.write(mbr)
        fh.write(header(1, total_sectors - 1, 2))
        fh.write(entries)
        fh.seek((total_sectors - 33) * SECTOR)
        fh.write(entries)
        fh.seek((total_sectors - 1) * SECTOR)
        fh.write(header(total_sectors - 1, 1, total_sectors - 33))


def main():
    if len(sys.argv) < 3:
        sys.stderr.write(__doc__)
        return 2
    espdir, out = sys.argv[1], sys.argv[2]
    size_mb = int(sys.argv[3]) if len(sys.argv) > 3 else 128

    size = size_mb * 1024 * 1024
    total_sectors = size // SECTOR
    part_first = 2048
    part_last = total_sectors - 34
    part_bytes = (part_last - part_first + 1) * SECTOR

    print("image   %s (%.0f MiB)" % (out, size_mb))
    with open(out, "wb") as fh:
        fh.truncate(size)

    # format + fill the partition in a scratch file, then splice it in
    with tempfile.TemporaryDirectory() as tmp:
        part = os.path.join(tmp, "part.img")
        with open(part, "wb") as fh:
            fh.truncate(part_bytes)

        subprocess.run(["mformat", "-i", part, "-F", "-v", "EASYOS", "::"], check=True)
        for name in sorted(os.listdir(espdir)):
            src = os.path.join(espdir, name)
            subprocess.run(["mcopy", "-i", part, "-s", "-Q", src, "::"], check=True)

        with open(part, "rb") as pf, open(out, "r+b") as of:
            of.seek(part_first * SECTOR)
            while True:
                chunk = pf.read(1 << 20)
                if not chunk:
                    break
                of.write(chunk)

    build_gpt(out, total_sectors, part_first, part_last, "EASYOS")
    print("ready   dd if=%s of=/dev/diskN bs=4m" % out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
