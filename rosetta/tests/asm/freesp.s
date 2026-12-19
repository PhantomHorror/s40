/* AH=36 free space: C: (host) and A: (FAT12) must report CX=512 and
 * BX > 0 without CF. */
    .code16
    .global _start
_start:
    movb $2, %dl             /* C: */
    movw $0x3600, %ax
    int $0x21
    jc fail
    cmpw $512, %cx
    jne fail
    cmpw $0, %bx
    je fail
    cmpw $0xFFFF, %ax
    je fail
    movb $0, %dl             /* A: */
    movw $0x3600, %ax
    int $0x21
    jc fail
    cmpw $512, %cx
    jne fail
    cmpw $0, %bx
    je fail
    movw $0x4C00, %ax
    int $0x21
fail:
    movw $0x4C01, %ax
    int $0x21
