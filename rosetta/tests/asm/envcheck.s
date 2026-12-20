/* DOS 3+ environment terminator, trailer count and fully qualified name. */
.code16
.arch i8086
.global _start
_start:
    movw 0x2c, %ax
    testw %ax, %ax
    jz fail
    movw %ax, %es
    xorw %di, %di
    movw $296, %cx
scan:
    cmpb $0, %es:(%di)
    jne next
    cmpb $0, %es:1(%di)
    je trailer
next:
    incw %di
    loop scan
    jmp fail
trailer:
    addw $2, %di
    cmpw $1, %es:(%di)
    jne fail
    addw $2, %di
    movw $expected, %si
compare:
    lodsb
    scasb
    jne fail
    testb %al, %al
    jne compare
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
expected: .asciz "C:\\BUILD\\ENVCHECK.COM"
