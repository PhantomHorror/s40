/* 3-level EXEC: nested -> nest2 -> nest3(77); nest2 verifies 77 and
 * exits 78; this program verifies 78 (exit 0). */
    .code16
    .global _start
_start:
    /* shrink our block (initial load took the whole arena) */
    pushw %cs
    popw %es
    movw $0x0400, %bx
    movw $0x4A00, %ax
    int $0x21
    jc fail
    /* spawn nest2.com */
    pushw %cs
    popw %es
    movw $params, %bx
    movw $path, %dx
    movw $0x4B00, %ax
    int $0x21
    jc fail
    /* AH=4D: nest2's return code must be 78 */
    movw $0x4D00, %ax
    int $0x21
    cmpb $78, %al
    jne fail
    movw $0x4C00, %ax
    int $0x21
fail:
    movw $0x4C01, %ax
    int $0x21
path:
    .asciz "C:build/nest2.com"
    .align 2
params:
    .space 16
