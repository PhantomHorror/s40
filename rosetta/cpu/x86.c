/* SPDX-License-Identifier: MIT */
/*
 * 8086/80186/80286 real-mode interpreter.
 *
 * Design rules:
 *  - every guest load/store is byte-granular (safe on ARM926EJ-S, which has
 *    no hardware unaligned LDR/LDRH access);
 *  - flags follow the published x86 rules for the instructions implemented;
 *  - unimplemented opcodes stop the machine with X86_STOP_FAULT and the
 *    faulting instruction recorded separately — never silently skipped.
 */
#include "x86.h"

#include <string.h>

/* ---------------------------------------------------------------- bus --- */

uint8_t x86_read8(x86 *c, uint32_t phys) {
    if (!c->a20_enabled) phys &= ~0x100000u;
    if (phys >= X86_MEM_SIZE) return 0xFF;
    return c->mem[phys];
}

void x86_write8(x86 *c, uint32_t phys, uint8_t v) {
    if (!c->a20_enabled) phys &= ~0x100000u;
    if (phys >= X86_MEM_SIZE) return;
    c->mem[phys] = v;
}

uint16_t x86_read16(x86 *c, uint32_t phys) {
    return (uint16_t)(x86_read8(c, phys) | ((uint16_t)x86_read8(c, phys + 1) << 8));
}

void x86_write16(x86 *c, uint32_t phys, uint16_t v) {
    x86_write8(c, phys, (uint8_t)v);
    x86_write8(c, phys + 1, (uint8_t)(v >> 8));
}

uint8_t x86_read8_seg(x86 *c, int seg, uint16_t off) {
    return x86_read8(c, x86_phys(c->seg[seg], off));
}
uint16_t x86_read16_seg(x86 *c, int seg, uint16_t off) {
    return x86_read16(c, x86_phys(c->seg[seg], off));
}
void x86_write8_seg(x86 *c, int seg, uint16_t off, uint8_t v) {
    x86_write8(c, x86_phys(c->seg[seg], off), v);
}
void x86_write16_seg(x86 *c, int seg, uint16_t off, uint16_t v) {
    x86_write16(c, x86_phys(c->seg[seg], off), v);
}

void x86_push16(x86 *c, uint16_t v) {
    c->r[R_SP] -= 2;
    x86_write16_seg(c, S_SS, c->r[R_SP], v);
}
uint16_t x86_pop16(x86 *c) {
    uint16_t v = x86_read16_seg(c, S_SS, c->r[R_SP]);
    c->r[R_SP] += 2;
    return v;
}

/* ------------------------------------------------------------ helpers --- */

static inline int parity(uint8_t v) {
    v ^= v >> 4; v ^= v >> 2; v ^= v >> 1;
    return (~v) & 1;
}

static void set_szp8(x86 *c, uint8_t r) {
    c->flags &= ~(F_SF | F_ZF | F_PF);
    if (r & 0x80) c->flags |= F_SF;
    if (r == 0)   c->flags |= F_ZF;
    if (parity(r)) c->flags |= F_PF;
}
static void set_szp16(x86 *c, uint16_t r) {
    c->flags &= ~(F_SF | F_ZF | F_PF);
    if (r & 0x8000) c->flags |= F_SF;
    if (r == 0)     c->flags |= F_ZF;
    if (parity((uint8_t)r)) c->flags |= F_PF;
}

static uint8_t add8(x86 *c, uint8_t a, uint8_t b, int carry) {
    unsigned r = (unsigned)a + b + (unsigned)carry;
    uint8_t res = (uint8_t)r;
    c->flags &= ~(F_CF | F_OF | F_AF);
    if (r > 0xFF) c->flags |= F_CF;
    if (((a ^ res) & (b ^ res) & 0x80)) c->flags |= F_OF;
    if (((a ^ b ^ res) & 0x10)) c->flags |= F_AF;
    set_szp8(c, res);
    return res;
}
static uint16_t add16(x86 *c, uint16_t a, uint16_t b, int carry) {
    unsigned r = (unsigned)a + b + (unsigned)carry;
    uint16_t res = (uint16_t)r;
    c->flags &= ~(F_CF | F_OF | F_AF);
    if (r > 0xFFFF) c->flags |= F_CF;
    if (((a ^ res) & (b ^ res) & 0x8000)) c->flags |= F_OF;
    if (((a ^ b ^ res) & 0x10)) c->flags |= F_AF;
    set_szp16(c, res);
    return res;
}
static uint8_t sub8(x86 *c, uint8_t a, uint8_t b, int borrow) {
    unsigned r = (unsigned)a - b - (unsigned)borrow;
    uint8_t res = (uint8_t)r;
    c->flags &= ~(F_CF | F_OF | F_AF);
    if (r > 0xFF) c->flags |= F_CF;
    if (((a ^ b) & (a ^ res) & 0x80)) c->flags |= F_OF;
    if (((a ^ b ^ res) & 0x10)) c->flags |= F_AF;
    set_szp8(c, res);
    return res;
}
static uint16_t sub16(x86 *c, uint16_t a, uint16_t b, int borrow) {
    unsigned r = (unsigned)a - b - (unsigned)borrow;
    uint16_t res = (uint16_t)r;
    c->flags &= ~(F_CF | F_OF | F_AF);
    if (r > 0xFFFF) c->flags |= F_CF;
    if (((a ^ b) & (a ^ res) & 0x8000)) c->flags |= F_OF;
    if (((a ^ b ^ res) & 0x10)) c->flags |= F_AF;
    set_szp16(c, res);
    return res;
}
static void logic8(x86 *c, uint8_t r) {
    c->flags &= ~(F_CF | F_OF | F_AF);
    set_szp8(c, r);
}
static void logic16(x86 *c, uint16_t r) {
    c->flags &= ~(F_CF | F_OF | F_AF);
    set_szp16(c, r);
}

/* ---------------------------------------------------------- decode ------ */

typedef struct {
    int mod, reg, rm;
    int is_reg;
    uint32_t addr;
    int default_seg;
} modrm_t;

static uint8_t fetch8(x86 *c) { return x86_read8_seg(c, S_CS, c->ip++); }
static uint16_t fetch16(x86 *c) {
    uint16_t v = x86_read16_seg(c, S_CS, c->ip);
    c->ip += 2;
    return v;
}

static modrm_t decode_modrm(x86 *c) {
    modrm_t m;
    uint8_t modrm = fetch8(c);
    m.mod = modrm >> 6;
    m.reg = (modrm >> 3) & 7;
    m.rm = modrm & 7;
    m.is_reg = 0;
    m.default_seg = S_DS;
    m.addr = 0;

    if (m.mod == 3) { m.is_reg = 1; return m; }

    uint16_t base = 0;
    if (m.rm == 6 && m.mod == 0) {
        base = fetch16(c);
        m.addr = x86_phys(c->seg[(c->seg_override >= 0) ? c->seg_override : S_DS], base);
        return m;
    }
    switch (m.rm) {
    case 0: base = (uint16_t)(c->r[R_BX] + c->r[R_SI]); break;
    case 1: base = (uint16_t)(c->r[R_BX] + c->r[R_DI]); break;
    case 2: base = (uint16_t)(c->r[R_BP] + c->r[R_SI]); break;
    case 3: base = (uint16_t)(c->r[R_BP] + c->r[R_DI]); break;
    case 4: base = c->r[R_SI]; break;
    case 5: base = c->r[R_DI]; break;
    case 6: base = c->r[R_BP]; m.default_seg = S_SS; break;
    case 7: base = c->r[R_BX]; break;
    }
    if (m.mod == 1) base = (uint16_t)(base + (int8_t)fetch8(c));
    else if (m.mod == 2) base = (uint16_t)(base + fetch16(c));

    int seg = (c->seg_override >= 0) ? c->seg_override : m.default_seg;
    m.addr = x86_phys(c->seg[seg], base);
    return m;
}

static uint8_t rm_read8(x86 *c, const modrm_t *m) {
    return m->is_reg ? x86_get_r8(c, m->rm) : x86_read8(c, m->addr);
}
static uint16_t rm_read16(x86 *c, const modrm_t *m) {
    return m->is_reg ? c->r[m->rm] : x86_read16(c, m->addr);
}
static void rm_write8(x86 *c, const modrm_t *m, uint8_t v) {
    if (m->is_reg) x86_set_r8(c, m->rm, v);
    else x86_write8(c, m->addr, v);
}
static void rm_write16(x86 *c, const modrm_t *m, uint16_t v) {
    if (m->is_reg) c->r[m->rm] = v;
    else x86_write16(c, m->addr, v);
}

/* ------------------------------------------------------------ ALU ------- */

static void alu8(x86 *c, int op, uint8_t a, uint8_t b, int wb, modrm_t *m,
                 int wb_reg, int reg_idx) {
    uint8_t r = 0;
    switch (op) {
    case 0: r = add8(c, a, b, 0); break;
    case 1: r = (uint8_t)(a | b); logic8(c, r); break;
    case 2: r = add8(c, a, b, (c->flags & F_CF) ? 1 : 0); break;
    case 3: r = sub8(c, a, b, (c->flags & F_CF) ? 1 : 0); break;
    case 4: r = (uint8_t)(a & b); logic8(c, r); break;
    case 5: r = sub8(c, a, b, 0); break;
    case 6: r = (uint8_t)(a ^ b); logic8(c, r); break;
    default: sub8(c, a, b, 0); return;      /* CMP: no write back */
    }
    if (wb) {
        if (wb_reg) x86_set_r8(c, reg_idx, r);
        else rm_write8(c, m, r);
    }
}
static void alu16(x86 *c, int op, uint16_t a, uint16_t b, int wb, modrm_t *m,
                  int wb_reg, int reg_idx) {
    uint16_t r = 0;
    switch (op) {
    case 0: r = add16(c, a, b, 0); break;
    case 1: r = (uint16_t)(a | b); logic16(c, r); break;
    case 2: r = add16(c, a, b, (c->flags & F_CF) ? 1 : 0); break;
    case 3: r = sub16(c, a, b, (c->flags & F_CF) ? 1 : 0); break;
    case 4: r = (uint16_t)(a & b); logic16(c, r); break;
    case 5: r = sub16(c, a, b, 0); break;
    case 6: r = (uint16_t)(a ^ b); logic16(c, r); break;
    default: sub16(c, a, b, 0); return;
    }
    if (wb) {
        if (wb_reg) c->r[reg_idx] = r;
        else rm_write16(c, m, r);
    }
}

/* ---------------------------------------------------------- shifts ----- */

static uint8_t shift8(x86 *c, int op, uint8_t v, unsigned count) {
    count &= 0x1F;
    if (count == 0) return v;
    unsigned cf_in = (c->flags & F_CF) ? 1 : 0;
    uint8_t res = v;
    unsigned i;
    switch (op) {
    case 0: /* ROL */
        for (i = 0; i < count; i++) {
            unsigned msb = (res & 0x80) ? 1 : 0;
            res = (uint8_t)((res << 1) | msb);
            c->flags = (c->flags & ~F_CF) | (msb ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((res & 0x80) ? 1 : 0) ^ ((c->flags & F_CF) ? 1 : 0)) ? F_OF : 0);
        break;
    case 1: /* ROR */
        for (i = 0; i < count; i++) {
            unsigned lsb = res & 1;
            res = (uint8_t)((res >> 1) | (lsb << 7));
            c->flags = (c->flags & ~F_CF) | (lsb ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((res & 0x80) ? 1 : 0) ^ ((res & 0x40) ? 1 : 0)) ? F_OF : 0);
        break;
    case 2: /* RCL */
        for (i = 0; i < count; i++) {
            unsigned msb = (res & 0x80) ? 1 : 0;
            unsigned newcf = msb;
            res = (uint8_t)((res << 1) | cf_in);
            cf_in = newcf;
            c->flags = (c->flags & ~F_CF) | (cf_in ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((res & 0x80) ? 1 : 0) ^ cf_in) ? F_OF : 0);
        break;
    case 3: /* RCR */
        for (i = 0; i < count; i++) {
            unsigned lsb = res & 1;
            unsigned newcf = lsb;
            res = (uint8_t)((res >> 1) | (cf_in << 7));
            cf_in = newcf;
            c->flags = (c->flags & ~F_CF) | (cf_in ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((res & 0x80) ? 1 : 0) ^ ((res & 0x40) ? 1 : 0)) ? F_OF : 0);
        break;
    case 4: case 6: /* SHL / SAL */
        for (i = 0; i < count; i++) {
            unsigned msb = (res & 0x80) ? 1 : 0;
            res = (uint8_t)(res << 1);
            c->flags = (c->flags & ~F_CF) | (msb ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((v & 0x80) ? 1 : 0) ^ ((c->flags & F_CF) ? 1 : 0)) ? F_OF : 0);
        break;
    case 5: /* SHR */
        if (count == 1) c->flags &= ~F_OF;
        for (i = 0; i < count; i++) {
            unsigned lsb = res & 1;
            res = (uint8_t)(res >> 1);
            c->flags = (c->flags & ~F_CF) | (lsb ? F_CF : 0);
        }
        break;
    default: /* SAR */
        if (count == 1) c->flags &= ~F_OF;
        for (i = 0; i < count; i++) {
            unsigned lsb = res & 1;
            res = (uint8_t)((res >> 1) | (res & 0x80));
            c->flags = (c->flags & ~F_CF) | (lsb ? F_CF : 0);
        }
        break;
    }
    set_szp8(c, res);
    return res;
}

static uint16_t shift16(x86 *c, int op, uint16_t v, unsigned count) {
    count &= 0x1F;
    if (count == 0) return v;
    unsigned cf_in = (c->flags & F_CF) ? 1 : 0;
    uint16_t res = v;
    unsigned i;
    switch (op) {
    case 0:
        for (i = 0; i < count; i++) {
            unsigned msb = (res & 0x8000) ? 1 : 0;
            res = (uint16_t)((res << 1) | msb);
            c->flags = (c->flags & ~F_CF) | (msb ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((res & 0x8000) ? 1 : 0) ^ ((c->flags & F_CF) ? 1 : 0)) ? F_OF : 0);
        break;
    case 1:
        for (i = 0; i < count; i++) {
            unsigned lsb = res & 1;
            res = (uint16_t)((res >> 1) | (lsb << 15));
            c->flags = (c->flags & ~F_CF) | (lsb ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((res & 0x8000) ? 1 : 0) ^ ((res & 0x4000) ? 1 : 0)) ? F_OF : 0);
        break;
    case 2:
        for (i = 0; i < count; i++) {
            unsigned msb = (res & 0x8000) ? 1 : 0;
            unsigned newcf = msb;
            res = (uint16_t)((res << 1) | cf_in);
            cf_in = newcf;
            c->flags = (c->flags & ~F_CF) | (cf_in ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((res & 0x8000) ? 1 : 0) ^ cf_in) ? F_OF : 0);
        break;
    case 3:
        for (i = 0; i < count; i++) {
            unsigned lsb = res & 1;
            unsigned newcf = lsb;
            res = (uint16_t)((res >> 1) | (cf_in << 15));
            cf_in = newcf;
            c->flags = (c->flags & ~F_CF) | (cf_in ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((res & 0x8000) ? 1 : 0) ^ ((res & 0x4000) ? 1 : 0)) ? F_OF : 0);
        break;
    case 4: case 6:
        for (i = 0; i < count; i++) {
            unsigned msb = (res & 0x8000) ? 1 : 0;
            res = (uint16_t)(res << 1);
            c->flags = (c->flags & ~F_CF) | (msb ? F_CF : 0);
        }
        if (count == 1)
            c->flags = (c->flags & ~F_OF) |
                       ((((v & 0x8000) ? 1 : 0) ^ ((c->flags & F_CF) ? 1 : 0)) ? F_OF : 0);
        break;
    case 5:
        if (count == 1) c->flags &= ~F_OF;
        for (i = 0; i < count; i++) {
            unsigned lsb = res & 1;
            res = (uint16_t)(res >> 1);
            c->flags = (c->flags & ~F_CF) | (lsb ? F_CF : 0);
        }
        break;
    default:
        if (count == 1) c->flags &= ~F_OF;
        for (i = 0; i < count; i++) {
            unsigned lsb = res & 1;
            res = (uint16_t)((res >> 1) | (res & 0x8000));
            c->flags = (c->flags & ~F_CF) | (lsb ? F_CF : 0);
        }
        break;
    }
    set_szp16(c, res);
    return res;
}

/* ------------------------------------------------------- conditions ---- */

static int cond(x86 *c, int cc) {
    int cf = !!(c->flags & F_CF), zf = !!(c->flags & F_ZF);
    int sf = !!(c->flags & F_SF), of = !!(c->flags & F_OF);
    int pf = !!(c->flags & F_PF);
    switch (cc & 0xF) {
    case 0x0: return of;
    case 0x1: return !of;
    case 0x2: return cf;
    case 0x3: return !cf;
    case 0x4: return zf;
    case 0x5: return !zf;
    case 0x6: return cf || zf;
    case 0x7: return !cf && !zf;
    case 0x8: return sf;
    case 0x9: return !sf;
    case 0xA: return pf;
    case 0xB: return !pf;
    case 0xC: return sf != of;
    case 0xD: return sf == of;
    case 0xE: return zf || (sf != of);
    default:  return !zf && (sf == of);
    }
}

/* ------------------------------------------------------- interrupts ---- */

void x86_interrupt(x86 *c, uint8_t vector) {
    if (c->int_hook && c->int_hook(c->int_ctx, c, vector))
        return; /* native service manages flags itself */
    x86_push16(c, (uint16_t)c->flags);
    x86_push16(c, c->seg[S_CS]);
    x86_push16(c, c->ip);
    c->flags &= ~(F_IF | F_TF);
    c->ip = x86_read16(c, (uint32_t)vector * 4);
    c->seg[S_CS] = x86_read16(c, (uint32_t)vector * 4 + 2);
}

/* ------------------------------------------------------ string ops ----- */

static int str_seg(x86 *c) {
    return (c->seg_override >= 0) ? c->seg_override : S_DS;
}

static void op_movs(x86 *c, int size) {
    int df = (c->flags & F_DF) ? -1 : 1;
    if (size == 1) {
        uint8_t v = x86_read8_seg(c, str_seg(c), c->r[R_SI]);
        x86_write8_seg(c, S_ES, c->r[R_DI], v);
        c->r[R_SI] = (uint16_t)(c->r[R_SI] + df);
        c->r[R_DI] = (uint16_t)(c->r[R_DI] + df);
    } else {
        uint16_t v = x86_read16_seg(c, str_seg(c), c->r[R_SI]);
        x86_write16_seg(c, S_ES, c->r[R_DI], v);
        c->r[R_SI] = (uint16_t)(c->r[R_SI] + 2 * df);
        c->r[R_DI] = (uint16_t)(c->r[R_DI] + 2 * df);
    }
}
static void op_stos(x86 *c, int size) {
    int df = (c->flags & F_DF) ? -1 : 1;
    if (size == 1) {
        x86_write8_seg(c, S_ES, c->r[R_DI], x86_get_r8(c, 0));
        c->r[R_DI] = (uint16_t)(c->r[R_DI] + df);
    } else {
        x86_write16_seg(c, S_ES, c->r[R_DI], c->r[R_AX]);
        c->r[R_DI] = (uint16_t)(c->r[R_DI] + 2 * df);
    }
}
static void op_lods(x86 *c, int size) {
    int df = (c->flags & F_DF) ? -1 : 1;
    if (size == 1) {
        x86_set_r8(c, 0, x86_read8_seg(c, str_seg(c), c->r[R_SI]));
        c->r[R_SI] = (uint16_t)(c->r[R_SI] + df);
    } else {
        c->r[R_AX] = x86_read16_seg(c, str_seg(c), c->r[R_SI]);
        c->r[R_SI] = (uint16_t)(c->r[R_SI] + 2 * df);
    }
}
static void op_scas(x86 *c, int size) {
    int df = (c->flags & F_DF) ? -1 : 1;
    if (size == 1) {
        sub8(c, x86_get_r8(c, 0), x86_read8_seg(c, S_ES, c->r[R_DI]), 0);
        c->r[R_DI] = (uint16_t)(c->r[R_DI] + df);
    } else {
        sub16(c, c->r[R_AX], x86_read16_seg(c, S_ES, c->r[R_DI]), 0);
        c->r[R_DI] = (uint16_t)(c->r[R_DI] + 2 * df);
    }
}
static void op_cmps(x86 *c, int size) {
    int df = (c->flags & F_DF) ? -1 : 1;
    if (size == 1) {
        sub8(c, x86_read8_seg(c, str_seg(c), c->r[R_SI]),
             x86_read8_seg(c, S_ES, c->r[R_DI]), 0);
        c->r[R_SI] = (uint16_t)(c->r[R_SI] + df);
        c->r[R_DI] = (uint16_t)(c->r[R_DI] + df);
    } else {
        sub16(c, x86_read16_seg(c, str_seg(c), c->r[R_SI]),
              x86_read16_seg(c, S_ES, c->r[R_DI]), 0);
        c->r[R_SI] = (uint16_t)(c->r[R_SI] + 2 * df);
        c->r[R_DI] = (uint16_t)(c->r[R_DI] + 2 * df);
    }
}

/* ------------------------------------------------------- BCD aids ------ */

static void op_daa(x86 *c) {
    uint8_t old = x86_get_r8(c, 0);
    uint8_t al = old;
    int old_cf = !!(c->flags & F_CF);
    int old_af = !!(c->flags & F_AF);
    c->flags &= ~(F_CF | F_AF);
    if ((al & 0x0F) > 9 || old_af) {
        al = (uint8_t)(al + 6);
        c->flags |= F_AF;
    }
    if (old > 0x99 || old_cf) {
        al = (uint8_t)(al + 0x60);
        c->flags |= F_CF;
    }
    x86_set_r8(c, 0, al);
    set_szp8(c, al);
}
static void op_das(x86 *c) {
    uint8_t old = x86_get_r8(c, 0);
    uint8_t al = old;
    int old_cf = !!(c->flags & F_CF);
    int old_af = !!(c->flags & F_AF);
    c->flags &= ~(F_CF | F_AF);
    if ((al & 0x0F) > 9 || old_af) {
        al = (uint8_t)(al - 6);
        c->flags |= F_AF;
    }
    if (old > 0x99 || old_cf) {
        al = (uint8_t)(al - 0x60);
        c->flags |= F_CF;
    }
    x86_set_r8(c, 0, al);
    set_szp8(c, al);
}
static void op_aaa(x86 *c) {
    uint8_t al = x86_get_r8(c, 0);
    uint8_t ah = x86_get_r8(c, 4);
    int old_af = !!(c->flags & F_AF);
    c->flags &= ~(F_CF | F_AF);
    if ((al & 0x0F) > 9 || old_af) {
        uint16_t ax = (uint16_t)(c->r[R_AX] + 0x0106);
        al = (uint8_t)ax; ah = (uint8_t)(ax >> 8);
        c->flags |= F_CF | F_AF;
    }
    x86_set_r8(c, 0, (uint8_t)(al & 0x0F));
    x86_set_r8(c, 4, ah);
}
static void op_aas(x86 *c) {
    uint8_t al = x86_get_r8(c, 0);
    uint8_t ah = x86_get_r8(c, 4);
    int old_af = !!(c->flags & F_AF);
    c->flags &= ~(F_CF | F_AF);
    if ((al & 0x0F) > 9 || old_af) {
        uint16_t ax = (uint16_t)(c->r[R_AX] - 0x0106);
        al = (uint8_t)ax; ah = (uint8_t)(ax >> 8);
        c->flags |= F_CF | F_AF;
    }
    x86_set_r8(c, 0, (uint8_t)(al & 0x0F));
    x86_set_r8(c, 4, ah);
}

/* --------------------------------------------------------- execute ----- */

#define FAULT() do { return -1; } while (0)

/* Execute one instruction body (prefixes already consumed).
 * rep: 0 none, 1 REP/REPE (F3), 2 REPNE (F2). */
static int exec_body(x86 *c, uint8_t op, int rep) {
    modrm_t m;

    /* ---- ALU block 00-3F: seven groups x six forms ---- */
    if ((op & 0xC7) == 0x00 && op < 0x40) {          /* Eb, Gb  (op & 7 == 0) */
        int group = op >> 3;
        if (group < 8) {
            m = decode_modrm(c);
            uint8_t a = rm_read8(c, &m), b = x86_get_r8(c, m.reg);
            alu8(c, group, a, b, 1, &m, 0, 0);
            return 0;
        }
    }
    if ((op & 0xC7) == 0x01 && op < 0x40) {          /* Ev, Gv */
        int group = op >> 3;
        if (group < 8) {
            m = decode_modrm(c);
            uint16_t a = rm_read16(c, &m), b = c->r[m.reg];
            alu16(c, group, a, b, 1, &m, 0, 0);
            return 0;
        }
    }
    if ((op & 0xC7) == 0x02 && op < 0x40) {          /* Gb, Eb */
        int group = op >> 3;
        if (group < 8) {
            m = decode_modrm(c);
            uint8_t a = x86_get_r8(c, m.reg), b = rm_read8(c, &m);
            alu8(c, group, a, b, 1, &m, 1, m.reg);
            return 0;
        }
    }
    if ((op & 0xC7) == 0x03 && op < 0x40) {          /* Gv, Ev */
        int group = op >> 3;
        if (group < 8) {
            m = decode_modrm(c);
            uint16_t a = c->r[m.reg], b = rm_read16(c, &m);
            alu16(c, group, a, b, 1, &m, 1, m.reg);
            return 0;
        }
    }
    if ((op & 0xC7) == 0x04 && op < 0x40) {          /* AL, Ib */
        int group = op >> 3;
        if (group < 8) {
            uint8_t imm = fetch8(c);
            alu8(c, group, x86_get_r8(c, 0), imm, 1, &m, 1, 0);
            return 0;
        }
    }
    if ((op & 0xC7) == 0x05 && op < 0x40) {          /* eAX, Iz */
        int group = op >> 3;
        if (group < 8) {
            uint16_t imm = fetch16(c);
            alu16(c, group, c->r[R_AX], imm, 1, &m, 1, R_AX);
            return 0;
        }
    }

    switch (op) {
    /* segment push/pop */
    case 0x06: x86_push16(c, c->seg[S_ES]); return 0;
    case 0x0E: x86_push16(c, c->seg[S_CS]); return 0;
    case 0x16: x86_push16(c, c->seg[S_SS]); return 0;
    case 0x1E: x86_push16(c, c->seg[S_DS]); return 0;
    case 0x07: c->seg[S_ES] = x86_pop16(c); return 0;
    case 0x0F: FAULT();                        /* 286 far jump / 386 sysexit */
    case 0x17: c->seg[S_SS] = x86_pop16(c); return 0;
    case 0x1F: c->seg[S_DS] = x86_pop16(c); return 0;

    case 0x27: op_daa(c); return 0;
    case 0x2F: op_das(c); return 0;
    case 0x37: op_aaa(c); return 0;
    case 0x3F: op_aas(c); return 0;

    /* inc/dec r16 */
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47: {
        int r = op & 7;
        int cf = c->flags & F_CF;
        c->r[r] = add16(c, c->r[r], 1, 0);
        c->flags = (c->flags & ~F_CF) | cf;
        return 0;
    }
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
        int r = op & 7;
        int cf = c->flags & F_CF;
        c->r[r] = sub16(c, c->r[r], 1, 0);
        c->flags = (c->flags & ~F_CF) | cf;
        return 0;
    }

    /* push/pop r16 */
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x54: case 0x55: case 0x56: case 0x57:
        x86_push16(c, c->r[op & 7]); return 0;
    case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        c->r[op & 7] = x86_pop16(c); return 0;

    /* 186+ */
    case 0x60: { /* PUSHA */
        uint16_t sp0 = c->r[R_SP];
        x86_push16(c, c->r[R_AX]); x86_push16(c, c->r[R_CX]);
        x86_push16(c, c->r[R_DX]); x86_push16(c, c->r[R_BX]);
        x86_push16(c, sp0);        x86_push16(c, c->r[R_BP]);
        x86_push16(c, c->r[R_SI]); x86_push16(c, c->r[R_DI]);
        return 0;
    }
    case 0x61: { /* POPA */
        c->r[R_DI] = x86_pop16(c); c->r[R_SI] = x86_pop16(c);
        c->r[R_BP] = x86_pop16(c);
        (void)x86_pop16(c);        /* SP */
        c->r[R_BX] = x86_pop16(c); c->r[R_DX] = x86_pop16(c);
        c->r[R_CX] = x86_pop16(c); c->r[R_AX] = x86_pop16(c);
        return 0;
    }
    case 0x62: { /* BOUND */
        m = decode_modrm(c);
        int16_t idx = (int16_t)c->r[m.reg];
        int16_t lo = (int16_t)x86_read16(c, m.addr);
        int16_t hi = (int16_t)x86_read16(c, m.addr + 2);
        if (idx < lo || idx > hi) x86_interrupt(c, 5);
        return 0;
    }
    case 0x63: FAULT();                       /* ARPL: protected mode only */
    case 0x68: x86_push16(c, fetch16(c)); return 0;
    case 0x69: { /* IMUL Gv, Ev, Iz */
        m = decode_modrm(c);
        int32_t src = (int16_t)rm_read16(c, &m);
        int32_t imm = (int16_t)fetch16(c);
        int32_t r = src * imm;
        c->r[m.reg] = (uint16_t)r;
        int wide = (r < -32768 || r > 32767);
        c->flags = (c->flags & ~(F_CF | F_OF)) | (wide ? (F_CF | F_OF) : 0);
        return 0;
    }
    case 0x6A: x86_push16(c, (uint16_t)(int16_t)(int8_t)fetch8(c)); return 0;
    case 0x6B: { /* IMUL Gv, Ev, Ib */
        m = decode_modrm(c);
        int32_t src = (int16_t)rm_read16(c, &m);
        int32_t imm = (int8_t)fetch8(c);
        int32_t r = src * imm;
        c->r[m.reg] = (uint16_t)r;
        int wide = (r < -32768 || r > 32767);
        c->flags = (c->flags & ~(F_CF | F_OF)) | (wide ? (F_CF | F_OF) : 0);
        return 0;
    }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: { /* INS / OUTS */
        int size = (op & 1) ? 2 : 1;
        int df = (c->flags & F_DF) ? -1 : 1;
        int dir_out = op >= 0x6E;               /* OUTS: DS:SI -> port */
        uint32_t port = c->r[R_DX];
        if (dir_out) {
            if (size == 1) {
                uint8_t v = x86_read8_seg(c, str_seg(c), c->r[R_SI]);
                if (c->port_out) c->port_out(c->io_ctx, (uint16_t)port, v, 1);
                c->r[R_SI] = (uint16_t)(c->r[R_SI] + df);
            } else {
                uint16_t v = x86_read16_seg(c, str_seg(c), c->r[R_SI]);
                if (c->port_out) c->port_out(c->io_ctx, (uint16_t)port, v, 2);
                c->r[R_SI] = (uint16_t)(c->r[R_SI] + 2 * df);
            }
        } else {
            if (size == 1) {
                uint8_t v = c->port_in ? c->port_in(c->io_ctx, (uint16_t)port, 1) : 0xFF;
                x86_write8_seg(c, S_ES, c->r[R_DI], v);
                c->r[R_DI] = (uint16_t)(c->r[R_DI] + df);
            } else {
                uint16_t v = c->port_in ? c->port_in(c->io_ctx, (uint16_t)port, 2) : 0xFFFF;
                x86_write16_seg(c, S_ES, c->r[R_DI], v);
                c->r[R_DI] = (uint16_t)(c->r[R_DI] + 2 * df);
            }
        }
        return 0;
    }

    /* Jcc short */
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B:
    case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        int8_t rel = (int8_t)fetch8(c);
        if (cond(c, op & 0xF)) c->ip = (uint16_t)(c->ip + rel);
        return 0;
    }

    /* grp1 80/81/83 */
    case 0x80: case 0x81: case 0x83: {
        int w = (op == 0x81);
        m = decode_modrm(c);
        if (op == 0x83) {
            uint16_t imm = (uint16_t)(int16_t)(int8_t)fetch8(c);
            uint16_t a = rm_read16(c, &m);
            alu16(c, m.reg, a, imm, 1, &m, 0, 0);
        } else if (w) {
            uint16_t imm = fetch16(c);
            uint16_t a = rm_read16(c, &m);
            alu16(c, m.reg, a, imm, 1, &m, 0, 0);
        } else {
            uint8_t imm = fetch8(c);
            uint8_t a = rm_read8(c, &m);
            alu8(c, m.reg, a, imm, 1, &m, 0, 0);
        }
        return 0;
    }
    case 0x84: /* TEST Eb, Gb */
        m = decode_modrm(c);
        logic8(c, (uint8_t)(rm_read8(c, &m) & x86_get_r8(c, m.reg)));
        return 0;
    case 0x85: /* TEST Ev, Gv */
        m = decode_modrm(c);
        logic16(c, (uint16_t)(rm_read16(c, &m) & c->r[m.reg]));
        return 0;
    case 0x86: { /* XCHG Eb, Gb */
        m = decode_modrm(c);
        uint8_t t = rm_read8(c, &m);
        rm_write8(c, &m, x86_get_r8(c, m.reg));
        x86_set_r8(c, m.reg, t);
        return 0;
    }
    case 0x87: { /* XCHG Ev, Gv */
        m = decode_modrm(c);
        uint16_t t = rm_read16(c, &m);
        rm_write16(c, &m, c->r[m.reg]);
        c->r[m.reg] = t;
        return 0;
    }
    case 0x88: /* MOV Eb, Gb */
        m = decode_modrm(c);
        rm_write8(c, &m, x86_get_r8(c, m.reg));
        return 0;
    case 0x89: /* MOV Ev, Gv */
        m = decode_modrm(c);
        rm_write16(c, &m, c->r[m.reg]);
        return 0;
    case 0x8A: /* MOV Gb, Eb */
        m = decode_modrm(c);
        x86_set_r8(c, m.reg, rm_read8(c, &m));
        return 0;
    case 0x8B: /* MOV Gv, Ev */
        m = decode_modrm(c);
        c->r[m.reg] = rm_read16(c, &m);
        return 0;
    case 0x8C: /* MOV Ev, Sw */
        m = decode_modrm(c);
        rm_write16(c, &m, c->seg[m.reg & 3]);
        return 0;
    case 0x8D: /* LEA */
        m = decode_modrm(c);
        if (m.is_reg) FAULT();
        /* recompute the offset-only address: re-walk by subtracting the
         * segment base is fragile; decode_modrm already folded the segment.
         * LEA needs the offset: re-derive from addr minus seg base. */
        {
            int seg = (c->seg_override >= 0) ? c->seg_override : m.default_seg;
            uint32_t base = (uint32_t)c->seg[seg] << 4;
            c->r[m.reg] = (uint16_t)(m.addr - base);
        }
        return 0;
    case 0x8E: /* MOV Sw, Ev (mod=11: rm is a general register source) */
        m = decode_modrm(c);
        if ((m.reg & 3) == S_CS) FAULT();
        c->seg[m.reg & 3] = rm_read16(c, &m);
        return 0;
    case 0x8F: /* POP Ev (grp1a) */
        m = decode_modrm(c);
        if (m.reg != 0) FAULT();
        rm_write16(c, &m, x86_pop16(c));
        return 0;

    /* XCHG eAX, r / CBW / CWD / far call / flags */
    case 0x90: return 0; /* NOP */
    case 0x91: case 0x92: case 0x93:
    case 0x94: case 0x95: case 0x96: case 0x97: {
        int r = op & 7;
        uint16_t t = c->r[R_AX];
        c->r[R_AX] = c->r[r];
        c->r[r] = t;
        return 0;
    }
    case 0x98: /* CBW */
        c->r[R_AX] = (uint16_t)(int16_t)(int8_t)x86_get_r8(c, 0);
        return 0;
    case 0x99: /* CWD */
        c->r[R_DX] = (c->r[R_AX] & 0x8000) ? 0xFFFF : 0;
        return 0;
    case 0x9A: { /* CALLF Ap */
        uint16_t off = fetch16(c), seg = fetch16(c);
        x86_push16(c, c->seg[S_CS]);
        x86_push16(c, c->ip);
        c->seg[S_CS] = seg;
        c->ip = off;
        return 0;
    }
    case 0x9B: return 0; /* WAIT */
    case 0x9C: x86_push16(c, (uint16_t)(c->flags | 0xF002)); return 0;
    case 0x9D: {
        uint16_t v = x86_pop16(c);
        c->flags = (v & 0x0FD5) | 0x0002;
        return 0;
    }
    case 0x9E: /* SAHF */
        c->flags = (c->flags & 0xFF00) | (x86_get_r8(c, 4) & 0xD5) | 0x02;
        return 0;
    case 0x9F: /* LAHF */
        x86_set_r8(c, 4, (uint8_t)((c->flags & 0xD5) | 0x02));
        return 0;

    /* MOV moffs / string ops */
    case 0xA0: {
        uint16_t off = fetch16(c);
        int seg = (c->seg_override >= 0) ? c->seg_override : S_DS;
        x86_set_r8(c, 0, x86_read8_seg(c, seg, off));
        return 0;
    }
    case 0xA1: {
        uint16_t off = fetch16(c);
        int seg = (c->seg_override >= 0) ? c->seg_override : S_DS;
        c->r[R_AX] = x86_read16_seg(c, seg, off);
        return 0;
    }
    case 0xA2: {
        uint16_t off = fetch16(c);
        int seg = (c->seg_override >= 0) ? c->seg_override : S_DS;
        x86_write8_seg(c, seg, off, x86_get_r8(c, 0));
        return 0;
    }
    case 0xA3: {
        uint16_t off = fetch16(c);
        int seg = (c->seg_override >= 0) ? c->seg_override : S_DS;
        x86_write16_seg(c, seg, off, c->r[R_AX]);
        return 0;
    }
    case 0xA4: case 0xA5: case 0xA6: case 0xA7:
    case 0xAA: case 0xAB: case 0xAC: case 0xAD:
    case 0xAE: case 0xAF: {
        int size = (op & 1) ? 2 : 1;
        int kind = op & ~1;
        int is_cond = (kind == 0xA6 || kind == 0xAE); /* CMPS / SCAS */
        if (rep && c->r[R_CX] == 0) return 0;
        for (;;) {
            switch (kind) {
            case 0xA4: op_movs(c, size); break;
            case 0xA6: op_cmps(c, size); break;
            case 0xAA: op_stos(c, size); break;
            case 0xAC: op_lods(c, size); break;
            default:   op_scas(c, size); break;
            }
            if (!rep) break;
            c->r[R_CX]--;
            if (c->r[R_CX] == 0) break;
            if (is_cond) {
                if (rep == 1 && !(c->flags & F_ZF)) break;   /* REPE  */
                if (rep == 2 && (c->flags & F_ZF)) break;    /* REPNE */
            }
        }
        return 0;
    }
    case 0xA8: /* TEST AL, Ib */
        logic8(c, (uint8_t)(x86_get_r8(c, 0) & fetch8(c)));
        return 0;
    case 0xA9: /* TEST AX, Iz */
        logic16(c, (uint16_t)(c->r[R_AX] & fetch16(c)));
        return 0;

    /* MOV r, imm */
    case 0xB0: case 0xB1: case 0xB2: case 0xB3:
    case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        x86_set_r8(c, op & 7, fetch8(c)); return 0;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        c->r[op & 7] = fetch16(c); return 0;

    /* 186+ shifts by immediate */
    case 0xC0: case 0xC1: {
        int w = (op == 0xC1);
        m = decode_modrm(c);
        unsigned cnt = fetch8(c);
        if (w) rm_write16(c, &m, shift16(c, m.reg, rm_read16(c, &m), cnt));
        else   rm_write8(c, &m, shift8(c, m.reg, rm_read8(c, &m), cnt));
        return 0;
    }
    case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        int w = (op & 1);
        m = decode_modrm(c);
        unsigned cnt = (op >= 0xD2) ? x86_get_r8(c, 1) : 1;
        if (w) rm_write16(c, &m, shift16(c, m.reg, rm_read16(c, &m), cnt));
        else   rm_write8(c, &m, shift8(c, m.reg, rm_read8(c, &m), cnt));
        return 0;
    }

    case 0xC2: { /* RET Iw */
        uint16_t n = fetch16(c);
        c->ip = x86_pop16(c);
        c->r[R_SP] = (uint16_t)(c->r[R_SP] + n);
        return 0;
    }
    case 0xC3: /* RET */
        c->ip = x86_pop16(c);
        return 0;
    case 0xC4: { /* LES */
        m = decode_modrm(c);
        if (m.is_reg) FAULT();
        c->r[m.reg] = x86_read16(c, m.addr);
        c->seg[S_ES] = x86_read16(c, m.addr + 2);
        return 0;
    }
    case 0xC5: { /* LDS */
        m = decode_modrm(c);
        if (m.is_reg) FAULT();
        c->r[m.reg] = x86_read16(c, m.addr);
        c->seg[S_DS] = x86_read16(c, m.addr + 2);
        return 0;
    }
    case 0xC6: /* MOV Eb, Ib */
        m = decode_modrm(c);
        rm_write8(c, &m, fetch8(c));
        return 0;
    case 0xC7: /* MOV Ev, Iz */
        m = decode_modrm(c);
        rm_write16(c, &m, fetch16(c));
        return 0;
    case 0xC8: { /* ENTER Iw, Ib */
        uint16_t size = fetch16(c);
        uint8_t level = (uint8_t)(fetch8(c) & 0x1F);
        x86_push16(c, c->r[R_BP]);
        uint16_t frame = c->r[R_SP];
        unsigned i;
        for (i = 1; i < level; i++) {
            c->r[R_BP] = (uint16_t)(c->r[R_BP] - 2);
            x86_push16(c, x86_read16_seg(c, S_SS, c->r[R_BP]));
        }
        if (level > 0) x86_push16(c, frame);
        c->r[R_BP] = frame;
        c->r[R_SP] = (uint16_t)(c->r[R_SP] - size);
        return 0;
    }
    case 0xC9: /* LEAVE */
        c->r[R_SP] = c->r[R_BP];
        c->r[R_BP] = x86_pop16(c);
        return 0;
    case 0xCA: { /* RETF Iw */
        uint16_t n = fetch16(c);
        c->ip = x86_pop16(c);
        c->seg[S_CS] = x86_pop16(c);
        c->r[R_SP] = (uint16_t)(c->r[R_SP] + n);
        return 0;
    }
    case 0xCB: /* RETF */
        c->ip = x86_pop16(c);
        c->seg[S_CS] = x86_pop16(c);
        return 0;
    case 0xCC: x86_interrupt(c, 3); return 0;
    case 0xCD: { uint8_t v = fetch8(c); x86_interrupt(c, v); return 0; }
    case 0xCE: if (c->flags & F_OF) x86_interrupt(c, 4); return 0;
    case 0xCF: /* IRET */
        c->ip = x86_pop16(c);
        c->seg[S_CS] = x86_pop16(c);
        c->flags = (x86_pop16(c) & 0x0FD5) | 0x0002;
        return 0;

    case 0xD4: { /* AAM */
        uint8_t base = fetch8(c);
        if (base == 0) { x86_interrupt(c, 0); return 0; }
        uint8_t al = x86_get_r8(c, 0);
        x86_set_r8(c, 4, (uint8_t)(al / base));
        x86_set_r8(c, 0, (uint8_t)(al % base));
        set_szp8(c, x86_get_r8(c, 0));
        return 0;
    }
    case 0xD5: { /* AAD */
        uint8_t base = fetch8(c);
        uint8_t al = (uint8_t)(x86_get_r8(c, 0) + x86_get_r8(c, 4) * base);
        x86_set_r8(c, 0, al);
        x86_set_r8(c, 4, 0);
        set_szp8(c, al);
        return 0;
    }
    case 0xD6: /* SALC (undocumented, 8086+) */
        x86_set_r8(c, 0, (c->flags & F_CF) ? 0xFF : 0x00);
        return 0;
    case 0xD7: { /* XLAT */
        int seg = (c->seg_override >= 0) ? c->seg_override : S_DS;
        x86_set_r8(c, 0, x86_read8_seg(c, seg, (uint16_t)(c->r[R_BX] + x86_get_r8(c, 0))));
        return 0;
    }
    case 0xD8: case 0xD9: case 0xDA: case 0xDB:
    case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        FAULT(); /* x87 ESC: no FPU on this machine; explicit stop */

    /* loops */
    case 0xE0: case 0xE1: case 0xE2: {
        int8_t rel = (int8_t)fetch8(c);
        c->r[R_CX]--;
        int take = 0;
        if (op == 0xE2) take = (c->r[R_CX] != 0);
        else if (op == 0xE1) take = (c->r[R_CX] != 0) && (c->flags & F_ZF);
        else take = (c->r[R_CX] != 0) && !(c->flags & F_ZF);
        if (take) c->ip = (uint16_t)(c->ip + rel);
        return 0;
    }
    case 0xE3: { /* JCXZ */
        int8_t rel = (int8_t)fetch8(c);
        if (c->r[R_CX] == 0) c->ip = (uint16_t)(c->ip + rel);
        return 0;
    }
    case 0xE4: { uint8_t p = fetch8(c); x86_set_r8(c, 0, c->port_in ? c->port_in(c->io_ctx, p, 1) : 0xFF); return 0; }
    case 0xE5: { uint8_t p = fetch8(c); c->r[R_AX] = c->port_in ? c->port_in(c->io_ctx, p, 2) : 0xFFFF; return 0; }
    case 0xE6: { uint8_t p = fetch8(c); if (c->port_out) c->port_out(c->io_ctx, p, x86_get_r8(c, 0), 1); return 0; }
    case 0xE7: { uint8_t p = fetch8(c); if (c->port_out) c->port_out(c->io_ctx, p, c->r[R_AX], 2); return 0; }
    case 0xE8: { /* CALL Jz */
        uint16_t rel = fetch16(c);
        x86_push16(c, c->ip);
        c->ip = (uint16_t)(c->ip + rel);
        return 0;
    }
    case 0xE9: { /* JMP Jz */
        uint16_t rel = fetch16(c);
        c->ip = (uint16_t)(c->ip + rel);
        return 0;
    }
    case 0xEA: { /* JMPF Ap */
        uint16_t off = fetch16(c), seg = fetch16(c);
        c->ip = off;
        c->seg[S_CS] = seg;
        return 0;
    }
    case 0xEB: { /* JMP Jb */
        int8_t rel = (int8_t)fetch8(c);
        c->ip = (uint16_t)(c->ip + rel);
        return 0;
    }
    case 0xEC: x86_set_r8(c, 0, c->port_in ? c->port_in(c->io_ctx, c->r[R_DX], 1) : 0xFF); return 0;
    case 0xED: c->r[R_AX] = c->port_in ? c->port_in(c->io_ctx, c->r[R_DX], 2) : 0xFFFF; return 0;
    case 0xEE: if (c->port_out) c->port_out(c->io_ctx, c->r[R_DX], x86_get_r8(c, 0), 1); return 0;
    case 0xEF: if (c->port_out) c->port_out(c->io_ctx, c->r[R_DX], c->r[R_AX], 2); return 0;

    case 0xF1: FAULT(); /* INT1 / ICEBP */
    case 0xF4: /* HLT */
        c->halted = 1;
        c->stop_reason = X86_STOP_HLT;
        return 0;
    case 0xF5: c->flags ^= F_CF; return 0;

    case 0xF6: case 0xF7: {
        int w = (op == 0xF7);
        m = decode_modrm(c);
        switch (m.reg) {
        case 0: case 1: /* TEST */
            if (w) logic16(c, (uint16_t)(rm_read16(c, &m) & fetch16(c)));
            else   logic8(c, (uint8_t)(rm_read8(c, &m) & fetch8(c)));
            return 0;
        case 2: /* NOT */
            if (w) rm_write16(c, &m, (uint16_t)~rm_read16(c, &m));
            else   rm_write8(c, &m, (uint8_t)~rm_read8(c, &m));
            return 0;
        case 3: { /* NEG */
            if (w) {
                uint16_t v = rm_read16(c, &m);
                uint16_t r = sub16(c, 0, v, 0);
                rm_write16(c, &m, r);
            } else {
                uint8_t v = rm_read8(c, &m);
                uint8_t r = sub8(c, 0, v, 0);
                rm_write8(c, &m, r);
            }
            return 0;
        }
        case 4: /* MUL */
            if (w) {
                uint16_t v = rm_read16(c, &m);
                uint32_t r = (uint32_t)c->r[R_AX] * v;
                c->r[R_AX] = (uint16_t)r;
                c->r[R_DX] = (uint16_t)(r >> 16);
                c->flags = (c->flags & ~(F_CF | F_OF)) |
                           ((c->r[R_DX]) ? (F_CF | F_OF) : 0);
            } else {
                uint8_t v = rm_read8(c, &m);
                uint16_t r = (uint16_t)x86_get_r8(c, 0) * v;
                c->r[R_AX] = r;
                c->flags = (c->flags & ~(F_CF | F_OF)) |
                           ((r & 0xFF00) ? (F_CF | F_OF) : 0);
            }
            return 0;
        case 5: /* IMUL */
            if (w) {
                int32_t v = (int16_t)rm_read16(c, &m);
                int32_t r = (int16_t)c->r[R_AX] * v;
                c->r[R_AX] = (uint16_t)r;
                c->r[R_DX] = (uint16_t)((uint32_t)r >> 16);
                int wide = (r < -32768 || r > 32767);
                c->flags = (c->flags & ~(F_CF | F_OF)) | (wide ? (F_CF | F_OF) : 0);
            } else {
                int16_t v = (int8_t)rm_read8(c, &m);
                int16_t r = (int8_t)x86_get_r8(c, 0) * v;
                c->r[R_AX] = (uint16_t)r;
                int wide = (r < -128 || r > 127);
                c->flags = (c->flags & ~(F_CF | F_OF)) | (wide ? (F_CF | F_OF) : 0);
            }
            return 0;
        case 6: /* DIV */
            if (w) {
                uint16_t d = rm_read16(c, &m);
                if (d == 0) { x86_interrupt(c, 0); return 0; }
                uint32_t n = ((uint32_t)c->r[R_DX] << 16) | c->r[R_AX];
                uint32_t q = n / d, r = n % d;
                if (q > 0xFFFF) { x86_interrupt(c, 0); return 0; }
                c->r[R_AX] = (uint16_t)q;
                c->r[R_DX] = (uint16_t)r;
            } else {
                uint8_t d = rm_read8(c, &m);
                if (d == 0) { x86_interrupt(c, 0); return 0; }
                uint16_t n = c->r[R_AX];
                uint16_t q = n / d, r = n % d;
                if (q > 0xFF) { x86_interrupt(c, 0); return 0; }
                x86_set_r8(c, 0, (uint8_t)q);
                x86_set_r8(c, 4, (uint8_t)r);
            }
            return 0;
        default: /* IDIV */
            if (w) {
                int16_t d = (int16_t)rm_read16(c, &m);
                if (d == 0) { x86_interrupt(c, 0); return 0; }
                int32_t n = (int32_t)(((uint32_t)c->r[R_DX] << 16) | c->r[R_AX]);
                int32_t q = n / d, r = n % d;
                if (q < -32768 || q > 32767) { x86_interrupt(c, 0); return 0; }
                c->r[R_AX] = (uint16_t)q;
                c->r[R_DX] = (uint16_t)r;
            } else {
                int8_t d = (int8_t)rm_read8(c, &m);
                if (d == 0) { x86_interrupt(c, 0); return 0; }
                int16_t n = (int16_t)c->r[R_AX];
                int16_t q = (int16_t)(n / d), r = (int16_t)(n % d);
                if (q < -128 || q > 127) { x86_interrupt(c, 0); return 0; }
                x86_set_r8(c, 0, (uint8_t)q);
                x86_set_r8(c, 4, (uint8_t)r);
            }
            return 0;
        }
    }

    case 0xF8: c->flags &= ~F_CF; return 0;
    case 0xF9: c->flags |= F_CF; return 0;
    case 0xFA: c->flags &= ~F_IF; return 0;
    case 0xFB: c->flags |= F_IF; return 0;
    case 0xFC: c->flags &= ~F_DF; return 0;
    case 0xFD: c->flags |= F_DF; return 0;

    case 0xFE: { /* grp4: INC/DEC Eb */
        m = decode_modrm(c);
        if (m.reg == 0) {
            int cf = c->flags & F_CF;
            rm_write8(c, &m, add8(c, rm_read8(c, &m), 1, 0));
            c->flags = (c->flags & ~F_CF) | cf;
        } else if (m.reg == 1) {
            int cf = c->flags & F_CF;
            rm_write8(c, &m, sub8(c, rm_read8(c, &m), 1, 0));
            c->flags = (c->flags & ~F_CF) | cf;
        } else FAULT();
        return 0;
    }
    case 0xFF: { /* grp5 */
        m = decode_modrm(c);
        switch (m.reg) {
        case 0: {
            int cf = c->flags & F_CF;
            rm_write16(c, &m, add16(c, rm_read16(c, &m), 1, 0));
            c->flags = (c->flags & ~F_CF) | cf;
            return 0;
        }
        case 1: {
            int cf = c->flags & F_CF;
            rm_write16(c, &m, sub16(c, rm_read16(c, &m), 1, 0));
            c->flags = (c->flags & ~F_CF) | cf;
            return 0;
        }
        case 2: /* CALL near Ev */
            x86_push16(c, c->ip);
            c->ip = rm_read16(c, &m);
            return 0;
        case 3: { /* CALLF Ev */
            if (m.is_reg) FAULT();
            uint16_t off = x86_read16(c, m.addr), seg = x86_read16(c, m.addr + 2);
            x86_push16(c, c->seg[S_CS]);
            x86_push16(c, c->ip);
            c->seg[S_CS] = seg;
            c->ip = off;
            return 0;
        }
        case 4: /* JMP near Ev */
            c->ip = rm_read16(c, &m);
            return 0;
        case 5: { /* JMPF Ev */
            if (m.is_reg) FAULT();
            uint16_t off = x86_read16(c, m.addr), seg = x86_read16(c, m.addr + 2);
            c->seg[S_CS] = seg;
            c->ip = off;
            return 0;
        }
        case 6: /* PUSH Ev */
            x86_push16(c, rm_read16(c, &m));
            return 0;
        default: FAULT();
        }
    }

    default:
        FAULT(); /* unimplemented opcode: explicit stop */
    }
}

int x86_step(x86 *c) {
    uint16_t start_cs = c->seg[S_CS], start_ip = c->ip;
    if (c->halted) { c->stop_reason = X86_STOP_HLT; return X86_STOP_HLT; }
    c->seg_override = -1;
    int rep = 0;
    uint8_t op;
    for (;;) {
        op = fetch8(c);
        if (op == 0x26) { c->seg_override = S_ES; continue; }
        if (op == 0x2E) { c->seg_override = S_CS; continue; }
        if (op == 0x36) { c->seg_override = S_SS; continue; }
        if (op == 0x3E) { c->seg_override = S_DS; continue; }
        if (op == 0xF0) continue;                 /* LOCK */
        if (op == 0xF2) { rep = 2; continue; }
        if (op == 0xF3) { rep = 1; continue; }
        break;
    }
    if (exec_body(c, op, rep) != 0) {
        unsigned i;
        c->fault_cs = start_cs;
        c->fault_ip = start_ip;
        for (i = 0; i < 3; i++)
            c->fault_bytes[i] = x86_read8(c, x86_phys(start_cs, (uint16_t)(start_ip + i)));
        c->stop_reason = X86_STOP_FAULT;
        return X86_STOP_FAULT;
    }
    c->insn++;
    if (op == 0xf4 && c->halted) {
        unsigned i;
        /* Keep the instruction address rather than the already advanced IP. */
        c->fault_cs = start_cs;
        c->fault_ip = start_ip;
        for (i = 0; i < 3; i++)
            c->fault_bytes[i] = x86_read8(c, x86_phys(start_cs, (uint16_t)(start_ip + i)));
        c->stop_reason = X86_STOP_HLT;
        return X86_STOP_HLT;
    }
    if (c->budget && c->insn >= c->budget) {
        c->stop_reason = X86_STOP_BUDGET;
        return X86_STOP_BUDGET;
    }
    return X86_STOP_NONE;
}

int x86_run(x86 *c) {
    int rc;
    do {
        rc = x86_step(c);
    } while (rc == X86_STOP_NONE);
    c->stop_reason = rc;
    return rc;
}
