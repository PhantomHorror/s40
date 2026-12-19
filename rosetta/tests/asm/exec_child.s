/* EXEC child: terminate with code 77. */
    .code16
    .global _start
_start:
    movw $0x4C4D, %ax         /* AH=4Ch AL=77 */
    int $0x21
