/* AH=4Ah reports the maximum size of THIS block in BX on error 8.
 * Include a free successor, a separately allocated blocker, an occupied
 * successor and an invalid block. */
.code16
.arch i8086
.global _start
_start:
    pushw %cs
    popw %es
    movw $0x400, %bx
    movw $0x4a00, %ax
    int $0x21
    jc fail
    movw $0x10, %bx
    movw $0x4800, %ax
    int $0x21
    jc fail
    movw %ax, first
    movw $0x20, %bx
    movw $0x4800, %ax
    int $0x21
    jc fail
    movw %ax, %es
    movw $0x10, %bx
    movw $0x4800, %ax
    int $0x21
    jc fail
    movw $0x4900, %ax
    int $0x21
    jc fail
    movw first, %ax
    movw %ax, %es
    movw $0xffff, %bx
    movw $0x4a00, %ax
    int $0x21
    jnc fail
    cmpw $8, %ax
    jne fail
    cmpw $0x31, %bx
    jne fail
    /* Repeat the standard DOS probe with the returned maximum. */
    movw $0x4a00, %ax
    int $0x21
    jc fail
    movw $0xffff, %bx
    movw $0x4a00, %ax
    int $0x21
    jnc fail
    cmpw $8, %ax
    jne fail
    cmpw $0x31, %bx
    jne fail
    xorw %ax, %ax
    movw %ax, %es
    movw $1, %bx
    movw $0x4a00, %ax
    int $0x21
    jnc fail
    cmpw $9, %ax
    jne fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
first: .word 0
