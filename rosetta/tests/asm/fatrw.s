/* A: FAT12 round-trip: create + write + close + reopen + read + verify
 * on the host-backed 1.44M image (fat_create/fat_write/fat_read path). */
    .code16
    .global _start
_start:
    /* AH=3Ch create A:FATTEST.TXT */
    movw $0x3C00, %ax
    xorw %cx, %cx
    movw $fname, %dx
    int $0x21
    jc fail
    movw %ax, %bx
    /* AH=40h write "FATOK" */
    movw $0x4000, %ax
    movw $msg, %dx
    movw $(msg_end - msg), %cx
    int $0x21
    jc fail
    cmpw $(msg_end - msg), %ax
    jne fail
    /* AH=3Eh close (syncs dir entry + FAT) */
    movw $0x3E00, %ax
    int $0x21
    jc fail
    /* AH=3Dh open read-only */
    movw $0x3D00, %ax
    movw $fname, %dx
    int $0x21
    jc fail
    movw %ax, %bx
    /* AH=3Fh read back */
    movw $0x3F00, %ax
    movw $buf, %dx
    movw $5, %cx
    int $0x21
    jc fail
    cmpw $5, %ax
    jne fail
    movw $buf, %si
    cmpb $'F', (%si)
    jne fail
    cmpb $'A', 1(%si)
    jne fail
    cmpb $'T', 2(%si)
    jne fail
    cmpb $'O', 3(%si)
    jne fail
    cmpb $'K', 4(%si)
    jne fail
    movw $0x3E00, %ax
    int $0x21
    /* AH=41h delete (exercises dir rewrite) */
    movw $0x4100, %ax
    movw $fname, %dx
    int $0x21
    jc fail
    /* success */
    movw $0x4C00, %ax
    int $0x21
fail:
    movw $0x4C01, %ax
    int $0x21

fname:
    .asciz "A:FATTEST.TXT"
msg:
    .ascii "FATOK"
msg_end:
    .align 2
buf:
    .space 16
