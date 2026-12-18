/* C: file I/O round-trip: create, write, close, reopen, read, verify */
    .code16
    .global _start
_start:
    /* AH=3Ch create/truncate C:\HELLO.TXT */
    movw $0x3C00, %ax
    xorw %cx, %cx
    movw $fname, %dx
    int $0x21
    jc fail
    movw %ax, %bx
    /* AH=40h write "HELLO" */
    movw $0x4000, %ax
    movw $msg, %dx
    movw $(msg_end - msg), %cx
    int $0x21
    jc fail
    cmpw $(msg_end - msg), %ax
    jne fail
    /* AH=3Eh close */
    movw $0x3E00, %ax
    int $0x21
    jc fail
    /* AH=3Dh open read-only */
    movw $0x3D00, %ax
    movw $fname, %dx
    int $0x21
    jc fail
    movw %ax, %bx
    /* AH=3Fh read 5 bytes */
    movw $0x3F00, %ax
    movw $buf, %dx
    movw $5, %cx
    int $0x21
    jc fail
    cmpw $5, %ax
    jne fail
    /* verify contents */
    movw $buf, %si
    cmpb $'H', (%si)
    jne fail
    cmpb $'E', 1(%si)
    jne fail
    cmpb $'L', 2(%si)
    jne fail
    cmpb $'L', 3(%si)
    jne fail
    cmpb $'O', 4(%si)
    jne fail
    /* AH=3Eh close */
    movw $0x3E00, %ax
    int $0x21
    /* success */
    movw $0x4C00, %ax
    int $0x21
fail:
    movw $0x4C01, %ax
    int $0x21

fname:
    .asciz "C:\\HELLO.TXT"
msg:
    .ascii "HELLO"
msg_end:
    .align 2
buf:
    .space 16
