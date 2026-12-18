/* AH=25h/35h interrupt vector set/get round-trip on vector 80h, plus a
 * direct IVT memory check (DS=0, [0x80*4]). */
    .code16
    .global _start
_start:
    movw $handler, %dx
    movb $0x80, %al
    movb $0x25, %ah          /* AH=25h: set vector AL=80h to DS:DX */
    int $0x21
    movb $0x80, %al
    movb $0x35, %ah          /* AH=35h: get vector -> ES:BX */
    int $0x21
    /* ES must equal CS */
    movw %es, %ax
    movw %cs, %dx
    cmpw %dx, %ax
    jne fail1
    /* BX must equal handler offset */
    movw $handler, %dx
    cmpw %dx, %bx
    jne fail2
    /* IVT[80h] word at 0000:0200 must be the handler offset */
    pushw %ds
    xorw %ax, %ax
    movw %ax, %ds
    cmpw $handler, 0x200
    popw %ds
    jne fail3
    movw $0x4C00, %ax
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
handler:
    iret
