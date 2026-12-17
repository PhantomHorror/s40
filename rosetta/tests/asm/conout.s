/* Console output: AH=09 $-string + AH=02 single char must land in the
 * B800 text buffer (asserted by the runner with --expect-text). */
    .code16
    .global _start
_start:
    movw $0x0900, %ax
    movw $msg, %dx
    int $0x21
    movw $0x0200, %ax        /* AH=02h, DL=character */
    movb $'!', %dl
    int $0x21
    movw $0x4C00, %ax
    int $0x21
msg:
    .ascii "ROSETTA$"
