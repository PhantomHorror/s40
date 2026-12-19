/* Decimal/ASCII adjustments must use the incoming auxiliary carry. */
.code16
.global _start
_start:
    movw $0x0000, %ax
    movb $0x12, %ah
    sahf
    movb $1, %al
    daa
    lahf
    cmpb $7, %al
    jne fail
    testb $0x10, %ah
    jz fail
    movb $0x12, %ah
    sahf
    movb $7, %al
    das
    lahf
    cmpb $1, %al
    jne fail
    testb $0x10, %ah
    jz fail
    movb $0x12, %ah
    sahf
    movw $0x0001, %ax
    aaa
    pushf
    cmpw $0x0107, %ax
    jne fail
    popf
    lahf
    andb $0x11, %ah
    cmpb $0x11, %ah
    jne fail
    movb $0x12, %ah
    sahf
    movw $0x0107, %ax
    aas
    pushf
    cmpw $0x0001, %ax
    jne fail
    popf
    lahf
    andb $0x11, %ah
    cmpb $0x11, %ah
    jne fail
    /* 386+ AAA/AAS adjust the whole AX, including AL carry/borrow. */
    movw $0x00ff, %ax
    aaa
    cmpw $0x0205, %ax
    jne fail
    movw $0x0010, %ax
    pushw $0x0012
    popf
    aas
    cmpw $0xff0a, %ax
    jne fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
