/* Narrow find fallback for backends with open/size but no enumeration. */
    .code16
    .arch i8086
    .global _start
_start:
    /* A literal file is found once. */
    movw $0x4e00, %ax
    xorw %cx, %cx
    movw $exact, %dx
    int $0x21
    jc fail
    cmpb $'C', 0xa7 /* DTA filename extension: 0x80+0x1e+9 */
    jne fail
    movw $0x4f00, %ax
    int $0x21
    jnc fail
    cmpw $18, %ax
    jne fail
    /* The limited .??? probe emits COM, EXE, BAT in that order. */
    movw $0x4e00, %ax
    xorw %cx, %cx
    movw $extensions, %dx
    int $0x21
    jc fail
    cmpb $'C', 0xa7
    jne fail
    movw $0x4f00, %ax
    int $0x21
    jc fail
    cmpb $'E', 0xa7
    jne fail
    movw $0x4f00, %ax
    int $0x21
    jc fail
    cmpb $'B', 0xa7
    jne fail
    movw $0x4f00, %ax
    int $0x21
    jnc fail
    /* Arbitrary wildcard enumeration is not fabricated. */
    movw $0x4e00, %ax
    xorw %cx, %cx
    movw $wildcard, %dx
    int $0x21
    jnc fail
    movw $0x4e00, %ax
    xorw %cx, %cx
    movw $wildname, %dx
    int $0x21
    jnc fail
    movw $0x4c00, %ax
    int $0x21
fail:
    movw $0x4c01, %ax
    int $0x21
exact:      .asciz "C:build\\TESTPROB.COM"
extensions: .asciz "C:build\\TESTPROB.???"
wildcard:   .asciz "C:build\\*.COM"
wildname:   .asciz "C:build\\TES?PROB.???"
