/* DOS 4 extended open, EA stubs, and FCB parse preservation. */
.code16
.arch i8086
.global _start
_start:
    pushw %ds
    popw %es
    movw $fcb, %di
    movw $pattern, %si
    movw $0x290e, %ax
    int $0x21
    cmpb $1, %al
    jne fail
    cmpb $3, fcb
    jne fail
    cmpw $0x3f3f, fcb+9
    jne fail
    cmpb $'?', fcb+11
    jne fail
    cmpb $13, (%si)
    jne fail
    /* Create, re-open and replace a host file, with action reporting. */
    movw $path, %si
    movw $0x6c00, %ax
    movw $2, %bx
    xorw %cx, %cx
    movw $0x0100, %dx
    int $0x21
    jc fail
    cmpw $2, %cx
    jne fail
    movw %ax, %bx
    movw $text, %dx
    movw $3, %cx
    movb $0x40, %ah
    int $0x21
    jc fail
    movb $0x3e, %ah
    int $0x21
    /* Fail-if-present must not truncate the file or leak a handle. */
    movw $0x6c00, %ax
    movw $2, %bx
    xorw %dx, %dx
    int $0x21
    jnc fail
    movw $0x6c00, %ax
    movw $2, %bx
    movw $1, %dx
    int $0x21
    jc fail
    cmpw $1, %cx
    jne fail
    movw %ax, %bx
    movw $0x4202, %ax
    xorw %cx, %cx
    xorw %dx, %dx
    int $0x21
    jc fail
    cmpw $3, %ax
    jne fail
    orw %dx, %dx
    jnz fail
    movw $0x5702, %ax
    movw $2, %cx
    movw $ea, %di
    int $0x21
    jc fail
    cmpw $2, %cx
    jne fail
    cmpw $0, ea
    jne fail
    movw $0x5704, %ax
    int $0x21
    jc fail
    movb $0x3e, %ah
    int $0x21
    movw $0x6c00, %ax
    movw $2, %bx
    movw $2, %dx
    int $0x21
    jc fail
    cmpw $3, %cx
    jne fail
    movw %ax, %bx
    movw $0x4202, %ax
    xorw %cx, %cx
    xorw %dx, %dx
    int $0x21
    jc fail
    orw %dx, %ax
    jnz fail
    movb $0x3e, %ah
    int $0x21
    movw $path, %dx
    movb $0x41, %ah
    int $0x21
    jc fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
pattern: .ascii "*\r"
fcb: .byte 3
     .ascii "OLDNAME ???"
     .space 24
path: .asciz "build/XOPEN.TMP"
text: .ascii "abc"
ea: .word 0xffff
