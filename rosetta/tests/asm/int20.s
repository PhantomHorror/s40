/* INT 20h — terminate through the E5h stub */
    .code16
    .global _start
_start:
    int $0x20
    movw $0x4C63, %ax        /* not reached; exit 99 if it returns */
    int $0x21
