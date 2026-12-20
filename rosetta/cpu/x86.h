/* SPDX-License-Identifier: MIT */
/*
 * 8086/80186/80286 real-mode CPU + 1 MB (+64 KB HMA) memory bus.
 *
 * Correctness-first interpreter (Step 1 of the engine plan).  All guest
 * memory access goes through byte-granular helpers so the code is safe on
 * cores without hardware unaligned LDR/LDRH (ARM926EJ-S).
 */
#ifndef ROSETTA_X86_H
#define ROSETTA_X86_H

#include <stdint.h>
#include <stddef.h>

/* Guest physical memory: 1 MiB conventional + 64 KiB HMA window.
 * A20 defaults off; when enabled the HMA is linear at 0x100000..0x10FFFF. */
#define X86_MEM_SIZE   0x110000u
#define X86_HMA_BASE   0x100000u

/* Register indices */
enum { R_AX = 0, R_CX, R_DX, R_BX, R_SP, R_BP, R_SI, R_DI };
enum { S_ES = 0, S_CS, S_SS, S_DS };

/* Flags */
#define F_CF 0x0001u
#define F_PF 0x0004u
#define F_AF 0x0010u
#define F_ZF 0x0040u
#define F_SF 0x0080u
#define F_TF 0x0100u
#define F_IF 0x0200u
#define F_DF 0x0400u
#define F_OF 0x0800u

typedef struct x86 x86;

/* Port I/O hooks (PIT/PIC/keyboard/video ports are emulated by the DOS/BIOS
 * layer; anything else is forwarded here). */
typedef uint8_t (*x86_port_in_fn)(void *ctx, uint16_t port, int width);
typedef void (*x86_port_out_fn)(void *ctx, uint16_t port, uint32_t value, int width);

struct x86 {
    uint16_t r[8];      /* AX CX DX BX SP BP SI DI */
    uint16_t seg[4];    /* ES CS SS DS */
    uint16_t ip;
    uint32_t flags;

    uint8_t *mem;       /* X86_MEM_SIZE bytes, owned by the machine */
    int a20_enabled;    /* disabled at reset; guest A20 controls not yet emulated */

    int halted;
    uint64_t insn;      /* instructions retired (budget / tracing) */
    uint64_t budget;    /* stop after this many instructions (0 = free) */

    /* segment override while decoding the current instruction, -1 = none */
    int seg_override;

    /* I/O */
    x86_port_in_fn  port_in;
    x86_port_out_fn port_out;
    void *io_ctx;

    /* Software-interrupt dispatch: return 1 if handled natively. */
    int (*int_hook)(void *ctx, x86 *cpu, uint8_t vector);
    void *int_ctx;

    /* On FAULT, the start of the instruction (including prefixes) and its
     * first three bytes. IP itself may already have advanced during decode. */
    uint16_t fault_cs, fault_ip;
    uint8_t fault_bytes[3];
    int stop_reason;
};

enum { X86_STOP_NONE = 0, X86_STOP_HLT, X86_STOP_BUDGET, X86_STOP_FAULT,
       X86_STOP_EXIT };

/* ---- bus (byte-granular, unaligned-safe) ---- */
uint8_t  x86_read8 (x86 *c, uint32_t phys);
uint16_t x86_read16(x86 *c, uint32_t phys);
void     x86_write8 (x86 *c, uint32_t phys, uint8_t v);
void     x86_write16(x86 *c, uint32_t phys, uint16_t v);

static inline uint32_t x86_phys(uint16_t seg, uint16_t off) {
    return ((uint32_t)seg << 4) + off;   /* bus helpers apply A20 */
}

/* ---- register helpers ---- */
static inline uint8_t x86_get_r8(const x86 *c, int i) {
    /* i: 0=AL,1=CL,2=DL,3=BL,4=AH,5=CH,6=DH,7=BH */
    return (i & 4) ? (uint8_t)(c->r[i & 3] >> 8) : (uint8_t)c->r[i & 3];
}
static inline void x86_set_r8(x86 *c, int i, uint8_t v) {
    uint16_t *reg = &c->r[i & 3];
    if (i & 4) *reg = (uint16_t)((*reg & 0x00FF) | ((uint16_t)v << 8));
    else       *reg = (uint16_t)((*reg & 0xFF00) | v);
}

/* ---- memory helpers through seg:off ---- */
uint8_t  x86_read8_seg (x86 *c, int seg, uint16_t off);
uint16_t x86_read16_seg(x86 *c, int seg, uint16_t off);
void     x86_write8_seg (x86 *c, int seg, uint16_t off, uint8_t v);
void     x86_write16_seg(x86 *c, int seg, uint16_t off, uint16_t v);

/* ---- stack ---- */
void     x86_push16(x86 *c, uint16_t v);
uint16_t x86_pop16 (x86 *c);

/* ---- interrupts ---- */
void x86_interrupt(x86 *c, uint8_t vector);

/* Execute until HLT / budget / fault.  Returns the stop reason. */
int x86_run(x86 *c);

/* Single step (used by tests and the debugger). */
int x86_step(x86 *c);

#endif /* ROSETTA_X86_H */
