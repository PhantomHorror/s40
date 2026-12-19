"""Independently populate a FAT12 image for the large read regression."""
import struct
import sys
from pathlib import Path

path = Path(sys.argv[1])
with path.open('r+b') as f:
    boot = f.read(512)
    spc = boot[13]
    reserved, = struct.unpack_from('<H', boot, 14)
    fats = boot[16]
    entries, = struct.unpack_from('<H', boot, 17)
    fatsz, = struct.unpack_from('<H', boot, 22)
    root = reserved + fats * fatsz
    data = root + (entries * 32 + 511) // 512
    cluster_bytes = spc * 512
    offset = 3 * 1024 * 1024
    length = offset + 12
    nclusters = (length + cluster_bytes - 1) // cluster_bytes
    fat = bytearray(fatsz * 512)
    fat[:3] = bytes([boot[21], 0xff, 0xff])
    for cluster in range(2, nclusters + 2):
        value = cluster + 1 if cluster < nclusters + 1 else 0xfff
        pos = cluster * 3 // 2
        word = fat[pos] | (fat[pos + 1] << 8)
        word = (word & 0x000f) | (value << 4) if cluster & 1 else (word & 0xf000) | value
        fat[pos:pos + 2] = struct.pack('<H', word)
    for copy in range(fats):
        f.seek((reserved + copy * fatsz) * 512)
        f.write(fat)
    entry = bytearray(32)
    entry[:11] = b'BIG     DAT'
    entry[11] = 0x20
    struct.pack_into('<H', entry, 26, 2)
    struct.pack_into('<I', entry, 28, length)
    f.seek(root * 512)
    f.write(entry)
    f.seek(data * 512 + offset)
    f.write(b'BIG-FAT12-OK')
