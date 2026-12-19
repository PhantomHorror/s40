/* Check a large independently populated FAT12 file past the 1.44 MB mark. */
    .arch i8086
    .code16
    .global _start
_start:
    movw $0x3d00, %ax
    movw $fname, %dx
    int $0x21
    jc fail
    movw %ax, %bx
    movw $0x4200, %ax
    movw $0x0030, %cx       /* offset 3 MiB */
    xorw %dx, %dx
    int $0x21
    jc fail
    movw $0x3f00, %ax
    movw $buf, %dx
    movw $12, %cx
    int $0x21
    jc fail
    cmpw $12, %ax
    jne fail
    movw $buf, %si
    movw $expected, %di
    movw $12, %cx
    cld
    repe cmpsb
    jne fail
    movw $0x3e00, %ax
    int $0x21
    jc fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
fname: .asciz "A:BIG.DAT"
expected: .ascii "BIG-FAT12-OK"
buf: .space 12
