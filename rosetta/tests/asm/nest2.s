/* Middle level: spawn nest3.com (exits 77), verify via AH=4D, exit 78. */
    .code16
    .global _start
_start:
    pushw %cs
    popw %es
    movw $0x0400, %bx
    movw $0x4A00, %ax        /* AH=4Ah shrink */
    int $0x21
    jc fail
    pushw %cs
    popw %es
    movw $params, %bx
    movw $path, %dx
    movw $0x4B00, %ax
    int $0x21
    jc fail
    movw $0x4D00, %ax
    int $0x21
    cmpb $77, %al
    jne fail
    movw $0x4C4E, %ax        /* exit 78 */
    int $0x21
fail:
    movw $0x4C01, %ax
    int $0x21
path:
    .asciz "C:build/nest3.com"
    .align 2
params:
    .space 16
