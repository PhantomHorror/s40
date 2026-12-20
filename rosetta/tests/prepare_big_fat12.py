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
    # A tiny file occupies a whole cluster, with nonzero padding to make
    # reads beyond its declared EOF observable to guest code.
    small_cluster = nclusters + 2
    parent_cluster, child_cluster = small_cluster + 1, small_cluster + 2
    for cluster in (small_cluster, parent_cluster, child_cluster):
        pos = cluster * 3 // 2
        word = fat[pos] | (fat[pos + 1] << 8)
        word = (word & 0x000f) | (0xfff << 4) if cluster & 1 else (word & 0xf000) | 0xfff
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
    small = bytearray(32)
    small[:11] = b'SMALL   DAT'
    small[11] = 0x20
    struct.pack_into('<H', small, 26, small_cluster)
    struct.pack_into('<I', small, 28, 7)
    f.write(small)
    def directory_entry(name, cluster):
        e = bytearray(32)
        e[:11] = name
        e[11] = 0x10
        struct.pack_into('<H', e, 26, cluster)
        return e
    f.write(directory_entry(b'PARENT     ', parent_cluster))
    f.seek(data * 512 + offset)
    f.write(b'BIG-FAT12-OK')
    f.seek((data + (small_cluster - 2) * spc) * 512)
    f.write(b'SHORT\r\n' + b'X' * (cluster_bytes - 7))
    f.seek((data + (parent_cluster - 2) * spc) * 512)
    f.write(directory_entry(b'.          ', parent_cluster))
    f.write(directory_entry(b'..         ', 0))
    f.write(directory_entry(b'CHILD      ', child_cluster))
    f.seek((data + (child_cluster - 2) * spc) * 512)
    f.write(directory_entry(b'.          ', child_cluster))
    f.write(directory_entry(b'..         ', parent_cluster))
