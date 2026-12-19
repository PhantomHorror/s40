/* KEYCHECK.COM: show BIOS words or DOS character bytes, including arrows. */
    .code16
    .arch i8086
    .global _start
_start:
    movw $intro, %dx
    movb $9, %ah
    int $0x21
choose:
    xorw %ax, %ax
    int $0x16
    cmpb $'b', %al
    je bios_mode
    cmpb $'B', %al
    je bios_mode
    cmpb $'d', %al
    je dos_mode
    cmpb $'D', %al
    je dos_mode
    cmpb $27, %al
    je quit
    jmp choose
bios_mode:
    movw $bios_msg, %dx
    movb $9, %ah
    int $0x21
bios_next:
    xorw %ax, %ax
    int $0x16
    movw %ax, %bp
    movw $bios_label, %dx
    movb $9, %ah
    int $0x21
    movw %bp, %ax
    call hexword
    call newline
    movw %bp, %ax
    cmpb $27, %al
    je quit
    jmp bios_next
dos_mode:
    movw $dos_msg, %dx
    movb $9, %ah
    int $0x21
dos_next:
    movb $8, %ah
    int $0x21
    xorb %ah, %ah
    movw %ax, %bp
    movw $dos_label, %dx
    movb $9, %ah
    int $0x21
    movw %bp, %ax
    call hexword
    call newline
    cmpw $27, %bp
    je quit
    jmp dos_next
quit:
    movw $0x4c00, %ax
    int $0x21
/* Prints AX as four hexadecimal digits, preserving BP. */
hexword:
    movw %ax, %si
    movw $4, %cx
hex_loop:
    rolw $1, %si
    rolw $1, %si
    rolw $1, %si
    rolw $1, %si
    movw %si, %dx
    andb $15, %dl
    addb $'0', %dl
    cmpb $'9', %dl
    jbe hex_digit
    addb $7, %dl
hex_digit:
    pushw %cx
    movb $2, %ah
    int $0x21
    popw %cx
    loop hex_loop
    ret
newline:
    movw $nl, %dx
    movb $9, %ah
    int $0x21
    ret
intro: .ascii "KEYCHECK: press B for BIOS, D for DOS. Esc exits.$"
bios_msg: .ascii "\r\nBIOS: arrow words 4800 5000 4B00 4D00.\r\n$"
dos_msg: .ascii "\r\nDOS: arrows are 0000 then 0048/0050/004B/004D.\r\n$"
bios_label: .ascii "BIOS AX=$"
dos_label: .ascii "DOS AL=$"
nl: .ascii "\r\n$"
