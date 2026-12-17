/* INT 21h AH=4Ch, AL=42h — exit code propagation */
    .code16
    .global _start
_start:
    movw $0x4C2A, %ax
    int $0x21
