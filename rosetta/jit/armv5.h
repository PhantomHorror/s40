/* SPDX-License-Identifier: MIT */
#ifndef ROSETTA_JIT_ARMV5_H
#define ROSETTA_JIT_ARMV5_H
#include <stddef.h>
#include <stdint.h>

#ifdef ROSETTA_JIT
/* Experimental *emitter only*, NOT an executable guest block or dispatcher.
 * Emits the register effect of one unprefixed 8086 MOV r16,imm16 or NOP.
 * The emitted A32 routine receives a pointer to an aligned uint16_t[8] in r0,
 * clobbers r1, and returns with bx lr. It does not update IP, flags, instruction
 * counts, faults, or guest memory. Returns the number of ARM words written,
 * or zero for an unsupported/truncated instruction or insufficient capacity;
 * on failure neither output nor consumed are changed. Never execute output
 * without the future cache, coherency, SMC and dispatcher implementation. */
size_t rosetta_armv5_emit_one(const uint8_t *guest, size_t guest_len,
                             uint32_t *out, size_t capacity, size_t *consumed);
#endif
#endif
