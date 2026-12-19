/* SPDX-License-Identifier: MIT */
/* Test-only adapter for comparing emitted register effects with x86_step. */
#include "../cpu/x86.h"
#include <string.h>

int jit_reference(const uint8_t *ins, const uint16_t *before, uint16_t *after,
                  uint32_t *flags, uint16_t *ip, uint64_t *retired) {
    static uint8_t memory[X86_MEM_SIZE];
    x86 c;
    memset(&c, 0, sizeof c);
    memset(memory, 0, sizeof memory);
    c.mem = memory; c.ip = 0x100; c.flags = *flags;
    memcpy(c.r, before, sizeof c.r);
    memcpy(memory + c.ip, ins, 3);
    if (x86_step(&c) != X86_STOP_NONE) return -1;
    memcpy(after, c.r, sizeof c.r);
    *flags = c.flags; *ip = c.ip; *retired = c.insn;
    return 0;
}
