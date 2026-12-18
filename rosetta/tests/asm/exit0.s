/* INT 21h AH=4Ch, AL=0 — smoke test: dispatch + exit path */
    .code16
    .global _start
_start:
    movw $0x4C00, %ax
    int $0x21
