/* Opening a file with DS=0 must not overwrite guest memory with the DOS SFT. */
    .code16
    .global _start
_start:
    xorw %ax, %ax
    movw %ax, %es
    movw $name, %si
    movw $0x6000, %di
    movw $(name_end-name), %cx
    cld
    rep movsb
    movw %ax, %ds
    movb $0x5a, 0xf19f
    movw $0x3d00, %ax
    movw $0x6000, %dx
    int $0x21
    jc fail
    movw %ax, %bx
    cmpb $0x5a, 0xf19f
    jne fail
    movw $0x3e00, %ax
    int $0x21
    jc fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
name:
    .asciz "C:\\HELLO.TXT"
name_end:
