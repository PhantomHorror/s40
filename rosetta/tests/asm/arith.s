/* Interpreter sanity: (7*6+2) -> exit code 44 */
    .code16
    .global _start
_start:
    movb $7, %al
    movb $6, %bl
    mulb %bl                 /* AX = 42 */
    addb $2, %al             /* AL = 44 */
    movb $0x4C, %ah
    int $0x21
