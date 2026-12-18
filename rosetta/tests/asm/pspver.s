/* DOS date/time + PSP introspection: exit with PSP[0x50] == 0x21 (CD 21
 * at PSP:50) verified, else 99.  Also exercises AH=30h (version). */
    .code16
    .global _start
_start:
    movw $0x3000, %ax        /* AH=30h: get version */
    int $0x21
    cmpb $4, %al             /* MS-DOS major 4 */
    jne bad
    /* DS still PSP for a COM file: check [DS:50] == 0x21CD */
    cmpw $0x21CD, 0x50
    jne bad
    /* AH=19h: current drive (0=A:, 2=C:) — anything is fine, just run it */
    movw $0x1900, %ax
    int $0x21
    movw $0x4C00, %ax
    int $0x21
bad:
    movw $0x4C63, %ax        /* exit 99 */
    int $0x21
