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

    free(c.mem);
    puts("PASS A20 wrap and HMA bus");
    return 0;
}
