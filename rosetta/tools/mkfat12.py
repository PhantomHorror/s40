#!/usr/bin/env python3
"""Create a new (never overwrite) larger experimental Rosetta FAT12 image."""
import argparse
import struct
from pathlib import Path

SECTOR = 512
ROOT_ENTRIES = 512
SPC = 16  # 8 KiB clusters; 16 MiB remains below FAT12's cluster limit


def geometry(mib):
    sectors = mib * 1024 * 1024 // SECTOR
    if not 1 <= sectors <= 65535:
        raise ValueError("volume must fit the 16-bit FAT12 BPB sector count")
    root_sectors = (ROOT_ENTRIES * 32 + 511) // 512
    fat_sectors = 1
    while True:
        clusters = (sectors - 1 - 2 * fat_sectors - root_sectors) // SPC
        needed = ((clusters + 2) * 3 + 1) // 2
        next_size = (needed + SECTOR - 1) // SECTOR
        if next_size <= fat_sectors:
            break
        fat_sectors = next_size
    if not (0 < clusters < 4085):
        raise ValueError("invalid FAT12 cluster count")
    return sectors, fat_sectors, clusters


def create(path, mib):
    sectors, fatsz, clusters = geometry(mib)
    boot = bytearray(SECTOR)
    boot[:11] = b'\xeb\x3c\x90ROSETTA '
    struct.pack_into('<HBHBHHBHHHII', boot, 11, SECTOR, SPC, 1, 2,
                     ROOT_ENTRIES, sectors, 0xf8, fatsz, 32, 2, 0, 0)
    boot[36] = 0x80
    boot[38] = 0x29
    struct.pack_into('<I', boot, 39, 0x53343052)
    boot[43:54] = b'ROSETTA    '
    boot[54:62] = b'FAT12   '
    boot[510:512] = b'\x55\xaa'
    # Exclusive creation ensures an existing image is never replaced.
    with Path(path).open('xb') as output:
        output.truncate(sectors * SECTOR)
        output.seek(0)
        output.write(boot)
        for fat in (0, 1):
            output.seek((1 + fat * fatsz) * SECTOR)
            output.write(b'\xf8\xff\xff')
    return sectors, fatsz, clusters


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('path', help='new image path (must not already exist)')
    parser.add_argument('--mib', type=int, choices=(4, 8, 16), default=16)
    args = parser.parse_args()
    try:
        sectors, fatsz, clusters = create(args.path, args.mib)
    except (OSError, ValueError) as error:
        parser.exit(1, f'{error}\n')
    print(f'Created {args.path}: {sectors * SECTOR} bytes, FAT12, '
          f'{clusters} data clusters of {SPC * SECTOR} bytes, {fatsz} sectors/FAT.')
    print('Experimental: only use disposable backups; FAT writes are not reliable.')


if __name__ == '__main__':
    main()
