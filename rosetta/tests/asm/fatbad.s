/* Unsupported FAT16 BPB must not be accepted as a FAT12 A: volume. */
    .code16
    .global _start
_start:
    movw $0x3600, %ax
    movb $1, %dl
    int $0x21
    cmpw $0xffff, %ax
    jne fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
