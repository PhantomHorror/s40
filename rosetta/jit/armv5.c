/* SPDX-License-Identifier: MIT */
#include "armv5.h"
#ifdef ROSETTA_JIT
size_t rosetta_armv5_emit_one(const uint8_t *guest, size_t guest_len,
                             uint32_t *out, size_t capacity, size_t *consumed) {
    uint32_t lo, hi, offset;
    if (!guest || !out || !consumed || !guest_len) return 0;
    if (guest[0] == 0x90) {
        if (capacity < 1) return 0;
        out[0] = 0xe12fff1eu; /* bx lr, ARMv4T+ */
        *consumed = 1;
        return 1;
    }
    if (guest[0] < 0xb8 || guest[0] > 0xbf || guest_len < 3 || capacity < 4) return 0;
    lo = guest[1]; hi = guest[2]; offset = (guest[0] - 0xb8u) * 2u;
    /* A32 only. r0 points to an aligned x86 register array (not guest RAM).
     * ARM immediate rotate 24 encodes the high byte in bits 8..15. */
    out[0] = 0xe3a01000u | lo;         /* mov r1, #lo */
    out[1] = 0xe3811c00u | hi;         /* orr r1, r1, #hi<<8 */
    out[2] = 0xe1c010b0u | offset;     /* strh r1, [r0, #offset] */
    out[3] = 0xe12fff1eu;              /* bx lr */
    *consumed = 3;
    return 4;
}
#endif
