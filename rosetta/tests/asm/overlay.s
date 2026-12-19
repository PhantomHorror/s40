/* 4B03 uses ES:BX as a parameter block, not a load segment. */
.code16
.global _start
_start:
    pushw %cs
    popw %es
    movw $params, %bx
    movw $path, %dx
    movw $0x4b03, %ax
    int $0x21
    jc fail
    movw $0x2000, %ax
    movw %ax, %es
    cmpw $0x1235, %es:0
    jne fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
path: .asciz "C:build/ovtest.exe"
.align 2
params: .word 0x2000, 0x1234
