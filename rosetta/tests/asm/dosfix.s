/* INT 21h direct console ZF, DPB pointer and list-of-lists pointers. */
.code16
.global _start
_start:
    movw $0x06ff, %dx
    movb $6, %ah
    int $0x21
    jnz fail
    testb %al, %al
    jnz fail
    /* Seed the BIOS keyboard buffer via INT 16h AH=05h. */
    movw $0x1e61, %cx
    movw $0x0500, %ax
    int $0x16
    movw $0x06ff, %dx
    movb $6, %ah
    int $0x21
    jz fail
    cmpb $'a', %al
    jne fail
    pushw %ds
    movb $0x1f, %ah
    int $0x21
    cmpw $0x0140, %bx
    jne fail
    movw %ds, %ax
    cmpw $0xf000, %ax
    jne fail
    popw %ds
    movb $0x52, %ah
    int $0x21
    cmpw $0xe033, %es:40(%bx)
    jne fail
    cmpw $0xe033, %es:42(%bx)
    jne fail
    cmpw $0xe033, %es:55(%bx)
    jne fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
