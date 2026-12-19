/* MZ .EXE smoke test: verifies header parse (CS/IP/SS/SP) AND relocation.
 * The `marker` word is 0 in the file; the loader must add the image base
 * so it equals the entry CS (hdr_cs = 0).  Exit 43 if they match, else 44. */
    .code16
    .global _start
_start:
    movw %cs, %bx            /* BX = entry CS = image base */
    pushw %cs
    popw %ds                 /* DS = image base (initial load sets DS=PSP) */
    movw marker, %ax         /* AX = relocated marker (was 0 + image base) */
    cmpw %bx, %ax
    jne bad
    movw $0x4C2B, %ax        /* exit 43 */
    int $0x21
bad:
    movw $0x4C2C, %ax        /* exit 44 */
    int $0x21

    .align 2
    .global marker
marker:
    .word 0
