/* Regression for PC reset A20 wrap, including a word crossing 1 MiB. */
#include "../cpu/x86.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    x86 c;
    memset(&c, 0, sizeof c);
    c.mem = calloc(1, X86_MEM_SIZE);
    if (!c.mem) return 1;

    if (x86_read8(&c, 0x200000) != 0xff) return 6;
    x86_write8(&c, 0x1234, 0x5a);
    if (x86_read8(&c, x86_phys(0xffff, 0x1244)) != 0x5a) return 2;
    x86_write16(&c, 0xfffff, 0x1234);
    if (x86_read8(&c, 0xfffff) != 0x34 || x86_read8(&c, 0) != 0x12 ||
        x86_read16(&c, 0xfffff) != 0x1234) return 3;

    c.a20_enabled = 1;
    x86_write8(&c, 0x101234, 0xa5);
    if (x86_read8(&c, 0x1234) != 0x5a ||
        x86_read8(&c, 0x101234) != 0xa5) return 4;
    x86_write16(&c, 0xfffff, 0x5678);
    if (x86_read8(&c, 0x100000) != 0x56 || x86_read8(&c, 0) != 0x12 ||
        x86_read16(&c, 0xfffff) != 0x5678) return 5;

    /* Fault address includes prefixes and wraps the 16-bit instruction IP. */
    c.seg[S_CS] = 0x1000; c.ip = 0xffff;
    x86_write8(&c, x86_phys(0x1000, 0xffff), 0x26);
    x86_write8(&c, x86_phys(0x1000, 0x0000), 0x0f);
    x86_write8(&c, x86_phys(0x1000, 0x0001), 0x42);
    if (x86_step(&c) != X86_STOP_FAULT || c.fault_cs != 0x1000 ||
        c.fault_ip != 0xffff || c.fault_bytes[0] != 0x26 ||
        c.fault_bytes[1] != 0x0f || c.fault_bytes[2] != 0x42) return 7;

    /* A halt on the budget boundary must report HLT, with the original
     * prefixed instruction address and bytes (not the next IP). */
    c.seg[S_CS] = 0x1000; c.ip = 0xffff;
    x86_write8(&c, x86_phys(0x1000, 0xffff), 0x26);
    x86_write8(&c, x86_phys(0x1000, 0x0000), 0xf4);
    x86_write8(&c, x86_phys(0x1000, 0x0001), 0x42);
    c.budget = c.insn + 1;
    if (x86_step(&c) != X86_STOP_HLT || c.fault_cs != 0x1000 ||
        c.fault_ip != 0xffff || c.fault_bytes[0] != 0x26 ||
        c.fault_bytes[1] != 0xf4 || c.fault_bytes[2] != 0x42 ||
        c.ip != 1 || x86_step(&c) != X86_STOP_HLT) return 8;

    free(c.mem);
    puts("PASS A20 wrap, HMA bus, and fault/HLT diagnostics");
    return 0;
}
