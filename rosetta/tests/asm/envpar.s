/* EXEC a child which checks its inherited environment trailer. */
    .code16
    .global _start
_start:
    /* shrink our block first (real programs do this before EXEC:
     * the initial load took the whole arena) */
    pushw %cs
    popw %es
    movw $0x0400, %bx        /* keep 1024 paragraphs (16 KB) */
    movw $0x4A00, %ax        /* AH=4Ah resize memory block */
    int $0x21
    jc fail
    pushw %cs
    popw %es
    movw $params, %bx         /* ES:BX = parameter block */
    movw $childpath, %dx      /* DS:DX = program path */
    movw $0x4B00, %ax         /* AL=0: load and execute */
    int $0x21
    jc fail
    movw $0x4D00, %ax         /* AL = child's return code */
    int $0x21
    cmpb $0, %al
    jne fail
    movw $0x4C00, %ax
    int $0x21
fail:
    movw $0x4C01, %ax
    int $0x21

childpath:
    .asciz "C:build/envcheck.com"
    .align 2
params:
    .space 16                 /* env=0, tail=0:0, FCBs=0:0 (all zero) */
