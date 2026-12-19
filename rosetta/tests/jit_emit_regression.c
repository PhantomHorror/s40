/* SPDX-License-Identifier: MIT */
#include "../jit/armv5.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

int main(void) {
    uint8_t op[] = {0xbf, 0x34, 0x12};
    uint32_t words[] = {0xdeadbeef,0xdeadbeef,0xdeadbeef,0xdeadbeef};
    size_t consumed = 99;
    assert(!rosetta_armv5_emit_one(op, 2, words, 4, &consumed));
    assert(!rosetta_armv5_emit_one(op, 3, words, 3, &consumed));
    assert(words[0] == 0xdeadbeef && consumed == 99);
    assert(rosetta_armv5_emit_one(op, 3, words, 4, &consumed) == 4 && consumed == 3);
    assert(words[0] == 0xe3a01034 && words[1] == 0xe3811c12);
    assert(words[2] == 0xe1c010be && words[3] == 0xe12fff1e);
    op[0] = 0x90;
    assert(rosetta_armv5_emit_one(op, 1, words, 1, &consumed) == 1 && consumed == 1);
    op[0] = 0x66; /* prefixes and other opcodes must fall back */
    words[0] = 0xdeadbeef; consumed = 99;
    assert(!rosetta_armv5_emit_one(op, 3, words, 4, &consumed));
    assert(words[0] == 0xdeadbeef && consumed == 99);
    puts("PASS experimental ARMv5 emitter encoding and fallback");
    return 0;
}
