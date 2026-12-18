/* SPDX-License-Identifier: MIT */
#include "machine.h"
#include <string.h>

struct machine {
    rosetta_hal *h;
    x86 c;
    bios *b;
    dos *d;
    uint32_t slice;
};

/* ------------------------------------------------------------- hooks --- */

static int int_hook(void *ctx, x86 *cpu, uint8_t vector) {
    machine *m = (machine *)ctx;
    switch (vector) {
    case 0xE0: case 0xE1: case 0xE2: case 0xE3:
        bios_int(m->b, cpu, vector);   /* OK or BLOCKED: the stub's IRET
                                        * (or the rewound `int`) handles it */
        return 1;
    case 0xE4: case 0xE5: case 0xE6:
        dos_int(m->d, cpu, vector);
        return 1;
    default:
        return 0;                     /* normal IVT dispatch */
    }
}

static uint8_t io_in(void *ctx, uint16_t port, int width) {
    machine *m = (machine *)ctx;
    return (uint8_t)bios_port_in(m->b, port, width);
}

static void io_out(void *ctx, uint16_t port, uint32_t value, int width) {
    machine *m = (machine *)ctx;
    bios_port_out(m->b, port, (uint16_t)value, width);
}

/* ---------------------------------------------------------- lifecycle --- */

machine *machine_create(rosetta_hal *h) {
    machine *m;
    if (!h || !h->alloc) return NULL;
    m = (machine *)h->alloc(h->ctx, (uint32_t)sizeof *m);
    if (!m) return NULL;
    memset(m, 0, sizeof *m);
    m->h = h;
    m->slice = 200000;
    m->c.mem = (uint8_t *)h->alloc(h->ctx, X86_MEM_SIZE);
    if (!m->c.mem) { h->free(h->ctx, m); return NULL; }
    memset(m->c.mem, 0, X86_MEM_SIZE);
    m->c.port_in = io_in;
    m->c.port_out = io_out;
    m->c.io_ctx = m;
    m->c.int_hook = int_hook;
    m->c.int_ctx = m;
    m->b = bios_create(h, &m->c);
    m->d = dos_create(h, &m->c, m->b);
    if (!m->b || !m->d) { machine_destroy(m); return NULL; }
    machine_reset(m);
    return m;
}

void machine_destroy(machine *m) {
    rosetta_hal *h;
    if (!m) return;
    h = m->h;
    if (m->d) dos_destroy(m->d);
    if (m->b) bios_destroy(m->b);
    if (m->c.mem) h->free(h->ctx, m->c.mem);
    h->free(h->ctx, m);
}

void machine_reset(machine *m) {
    x86 *c = &m->c;
    memset(c->r, 0, sizeof c->r);
    memset(c->seg, 0, sizeof c->seg);
    c->a20_enabled = 0;            /* PC/AT reset: A20 gated */
    c->ip = 0xFFF0;
    c->seg[S_CS] = 0xF000;
    c->flags = 0x0002;                 /* reserved bit set, IF off */
    c->halted = 0;
    c->insn = 0;
    c->budget = 0;
    c->stop_reason = X86_STOP_NONE;
    c->seg_override = -1;
    bios_reset(m->b);
    dos_reset(m->d);
}

int machine_load(machine *m, const char *path, const char *cmdtail) {
    return dos_load_program(m->d, &m->c, path,
                            cmdtail ? cmdtail : "");
}

/* ---------------------------------------------------------- run loop --- */

int machine_run(machine *m, uint64_t max_ms) {
    x86 *c = &m->c;
    uint64_t t0 = m->h->ticks_ms(m->h->ctx);
    uint64_t last_present = t0;
    int rc = X86_STOP_NONE;

    bios_poll(m->b);                   /* keys queued before the run */
    for (;;) {
        if (dos_exited(m->d)) { rc = X86_STOP_EXIT; break; }
        /* x86_step compares the budget to the cumulative instruction count. */
        c->budget = c->insn + m->slice;
        if (c->budget < c->insn) c->budget = UINT64_MAX;
        rc = x86_run(c);
        bios_poll(m->b);
        {
            uint64_t now = m->h->ticks_ms(m->h->ctx);
            if (now - last_present >= 33) {
                bios_present(m->b);
                last_present = now;
            }
        }
        if (dos_exited(m->d)) { rc = X86_STOP_EXIT; break; }
        if (rc == X86_STOP_BUDGET) {
            if (max_ms &&
                m->h->ticks_ms(m->h->ctx) - t0 >= max_ms)
                break;                 /* timeout: caller sees _BUDGET */
            continue;
        }
        break;                         /* HLT / FAULT / EXIT */
    }
    c->budget = 0;
    bios_present(m->b);
    return rc;
}

void machine_set_instruction_slice(machine *m, uint32_t instructions) {
    m->slice = instructions ? instructions : 200000;
}

/* ---------------------------------------------------------- accessors --- */

x86   *machine_cpu(machine *m)  { return &m->c; }
bios  *machine_bios(machine *m) { return m->b; }
dos   *machine_dos(machine *m)  { return m->d; }
int    machine_exited(machine *m) { return dos_exited(m->d); }
uint8_t machine_exit_code(machine *m) { return dos_exit_code(m->d); }
