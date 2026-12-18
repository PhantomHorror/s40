/* Find first/next: create FIND1.TXT + FIND2.TXT on C:, then AH=4E/4F
 * with pattern FIND*.TXT must enumerate exactly 2 entries (exit code 2). */
    .code16
    .global _start
_start:
    /* create + close FIND1.TXT */
    movw $0x3C00, %ax
    xorw %cx, %cx
    movw $f1, %dx
    int $0x21
    jc fail1
    movw %ax, %bx
    movw $0x3E00, %ax
    int $0x21
    /* create + close FIND2.TXT */
    movw $0x3C00, %ax
    xorw %cx, %cx
    movw $f2, %dx
    int $0x21
    jc fail2
    movw %ax, %bx
    movw $0x3E00, %ax
    int $0x21
    /* find first */
    movw $0x4E00, %ax        /* AH=4Eh, CX=attr 0 */
    xorw %cx, %cx
    movw $pat, %dx
    int $0x21
    jc fail3
    movb $1, %bl             /* count = 1 */
next:
    movw $0x4F00, %ax        /* AH=4Fh, CX unchanged (0) */
    int $0x21
    jc done
    addb $1, %bl
    jmp next
done:
    movb %bl, %al            /* exit code = count; suite expects 2 */
    movb $0x4C, %ah
    int $0x21
fail1:
    movw $0x4C01, %ax
    int $0x21
fail2:
    movw $0x4C02, %ax
    int $0x21
fail3:
    movw $0x4C03, %ax
    int $0x21
f1:
    .asciz "C:FIND1.TXT"
f2:
    .asciz "C:FIND2.TXT"
pat:
    .asciz "C:FIND*.TXT"
