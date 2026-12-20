/* FAT reads stop at the directory entry's logical size, not cluster end. */
    .code16
    .arch i8086
    .global _start
_start:
    movw $0x3d00, %ax
    movw $fname, %dx
    int $0x21
    jc fail
    movw %ax, %bx
    movw $0x3f00, %ax
    movw $buf, %dx
    movw $512, %cx
    int $0x21
    jc fail
    cmpw $7, %ax
    jne fail
    movw $buf, %si
    movw $expected, %di
    movw $7, %cx
    cld
    repe cmpsb
    jne fail
    cmpb $0x5a, buf+7       /* beyond EOF must remain untouched */
    jne fail
    movw $0x3f00, %ax
    movw $buf, %dx
    movw $512, %cx
    int $0x21
    jc fail
    testw %ax, %ax
    jne fail
    /* Seeking past EOF must also return zero without unsigned underflow. */
    movw $0x4200, %ax
    xorw %cx, %cx
    movw $100, %dx
    int $0x21
    jc fail
    movw $0x3f00, %ax
    movw $buf, %dx
    movw $512, %cx
    int $0x21
    jc fail
    testw %ax, %ax
    jne fail
    /* A read from offset 5 returns the final two bytes, not the padding. */
    movw $0x4200, %ax
    xorw %cx, %cx
    movw $5, %dx
    int $0x21
    jc fail
    movw $0x3f00, %ax
    movw $buf, %dx
    movw $512, %cx
    int $0x21
    jc fail
    cmpw $2, %ax
    jne fail
    cmpw $0x0a0d, buf
    jne fail
    movw $0x3e00, %ax
    int $0x21
    jc fail
    /* FCB reads must also stop at logical EOF (the implementation's partial
     * record status is tested here, not full DOS FCB padding semantics). */
    movw $fcb, %dx
    movb $0x0f, %ah
    int $0x21
    testb %al, %al
    jne fail
    movw $buf, %dx
    movb $0x1a, %ah
    int $0x21
    movw $fcb, %dx
    movb $0x14, %ah
    int $0x21
    cmpb $1, %al
    jne fail
    cmpb $0x5a, buf+7
    jne fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
fname: .asciz "A:SMALL.DAT"
expected: .ascii "SHORT\r\n"
fcb: .byte 1                /* A: */
     .ascii "SMALL   DAT"
     .fill 25, 1, 0
buf: .fill 512, 1, 0x5a
