/* Leaf: exit 77. */
    .code16
    .global _start
_start:
    movw $0x4C4D, %ax
    int $0x21
