/* Blocked console read: AH=01h waits until a key arrives, returns its
 * ASCII code as the exit status.  The runner injects 'A' after a delay. */
    .code16
    .global _start
_start:
    movw $0x0100, %ax        /* AH=01h: buffered input, echoes */
    int $0x21
    movb $0x4C, %ah          /* AL still holds the key's ASCII */
    int $0x21
