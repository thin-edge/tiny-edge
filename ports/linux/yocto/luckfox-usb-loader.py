#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Pack idbloader.img so that upgrade_tool can run it from memory.

    luckfox-usb-loader.py download.bin idbloader.img test-loader.bin

A board in Maskrom mode takes a memory setup program (code 471) and a program
to run (code 472) over USB, and writes neither to the flash. The vendor's
download.bin holds the two; this replaces them with those of idbloader.img.
Its header, with the checksums the chip looks at, has the same format in both.
"""
import hashlib
import struct
import sys

SECTOR = 512
HEADER = 4 * SECTOR
ENTRY = 57


def crc(data):
    value = 0
    for byte in data:
        value ^= byte << 24
        for _ in range(8):
            value = (value << 1) ^ (0x104C10DB7 if value & 0x80000000 else 0)
    return struct.pack("<I", value)


def images(idb):
    """Return the header and the two programs of an idbloader.img."""
    if idb[:4] != b"RKNS" or hashlib.sha256(idb[:0x600]).digest() != idb[0x600:0x620]:
        sys.exit("idbloader.img: no valid header")
    parts = [idb[:HEADER]]
    for at in (0x78, 0x78 + 88):
        start, count = struct.unpack_from("<HH", idb, at)
        part = idb[start * SECTOR:(start + count) * SECTOR]
        if not part or hashlib.sha256(part).digest() != idb[at + 24:at + 56]:
            sys.exit("idbloader.img: wrong checksum")
        parts.append(part)
    return parts


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as file:
        vendor = file.read()
    with open(sys.argv[2], "rb") as file:
        new = images(file.read())
    if vendor[:4] != b"LDR " or crc(vendor[:-4]) != vendor[-4:]:
        sys.exit("download.bin: not a loader, or damaged")

    # Number, offset and size of the entries for 471, 472 and the flash
    tables = [struct.unpack_from("<BIB", vendor, at) for at in (25, 31, 37)]
    if [t[0] for t in tables[:2]] != [2, 1] or any(t[2] != ENTRY for t in tables):
        sys.exit("download.bin: unknown layout")
    entries = [offset + i * ENTRY for count, offset, _ in tables[:2] for i in range(count)]

    # Without the flash entries, the file cannot be written to a board
    out = bytearray(vendor[:entries[-1] + ENTRY])
    struct.pack_into("<BIB", out, 37, 0, len(out), ENTRY)
    for at, data in zip(entries, new):
        struct.pack_into("<II", out, at + 45, len(out), len(data))
        out += data
    with open(sys.argv[3], "wb") as file:
        file.write(out + crc(out))


if __name__ == "__main__":
    main()
