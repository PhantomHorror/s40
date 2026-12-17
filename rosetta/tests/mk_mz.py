#!/usr/bin/env python3
"""mk_mz.py <flat.bin> <out.exe> <marker_offset>

Wrap a flat 16-bit binary (linked at offset 0) in a minimal MZ header:
32-byte header, one relocation fixing `marker_offset` (a word that must
end up equal to the load paragraph).  Layout matches dos.c's MZ branch
(par_dir=2, code follows the header, reloc table at 0x1C)."""
import struct
import sys


def main():
    if len(sys.argv) != 4:
        print("usage: mk_mz.py flat.bin out.exe marker_off", file=sys.stderr)
        return 2
    code = open(sys.argv[1], "rb").read()
    marker = int(sys.argv[3], 0)

    hdr_paras = 2                      # 32-byte header
    total = 32 + len(code)
    pages = (total + 511) // 512
    last_page = total % 512 or 512

    hdr = bytearray(32)
    hdr[0:2] = b"MZ"
    struct.pack_into("<H", hdr, 2, last_page)   # bytes in last page
    struct.pack_into("<H", hdr, 4, pages)
    struct.pack_into("<H", hdr, 6, 1)           # 1 relocation
    struct.pack_into("<H", hdr, 8, hdr_paras)   # header size in paragraphs
    struct.pack_into("<H", hdr, 0x0A, 0)        # min extra paragraphs
    struct.pack_into("<H", hdr, 0x0C, 0x100)    # max extra (normal load)
    struct.pack_into("<H", hdr, 0x0E, 0)        # SS
    struct.pack_into("<H", hdr, 0x10, 0x100)    # SP
    struct.pack_into("<H", hdr, 0x12, 0)        # checksum
    struct.pack_into("<H", hdr, 0x14, 0)        # IP
    struct.pack_into("<H", hdr, 0x16, 0)        # CS
    struct.pack_into("<H", hdr, 0x18, 0x1C)     # reloc table offset
    struct.pack_into("<H", hdr, 0x1A, 0)        # overlay number
    # reloc entry: offset, segment (image-relative)
    struct.pack_into("<HH", hdr, 0x1C, marker, 0)

    with open(sys.argv[2], "wb") as f:
        f.write(bytes(hdr))
        f.write(code)
    return 0


if __name__ == "__main__":
    sys.exit(main())
