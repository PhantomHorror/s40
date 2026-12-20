/* SPDX-License-Identifier: MIT */
/*
 * DOS kernel: MS-DOS 4.00 semantics on top of the x86 engine.
 * Structures verified against the source drop:
 *   MCB   -> inc/arena.inc   (sig, owner, size paras, reserved3, name8)
 *   PSP   -> inc/pdb.inc     (FilPerProc=20, JFN table, env, user stack...)
 *   DPB   -> inc/dpb.inc     (31 bytes)
 *   CDS   -> inc/curdir.inc  (curdir_list, DIRSTRLEN=67, 88 bytes)
 *   LoL   -> inc/sysvar.inc  (SysInitVars, 71 bytes; AH=52h returns it)
 *   EXEC  -> dos/exec.asm    (COM: largest block, SP=min(64K,blk)-100h+FEh,
 *                             MZ: header NOT loaded, image right after PSP
 *                             unless max_BSS==0 (top of block), relocations
 *                             add the image segment)
 *   disk  -> FAT12 on A: (storage device), host namespace on C: (fs_*).
 */
#define _GNU_SOURCE
#include "dos.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../rom.h"

#define ARENA_SYS0    0x0050u  /* first MCB (physical 0x500; IVT/BDA above
                                * are outside the chain, like a real DOS) */
#define MCB_OWNER_SYS 8u

#define ERR_INVALID 0x0001u
#define ERR_NOFILE  0x0002u
#define ERR_NOPATH  0x0003u
#define ERR_TOOMANY 0x0004u
#define ERR_ACCESS  0x0005u
#define ERR_BADHND  0x0006u
#define ERR_MCB     0x0007u
#define ERR_NOMEM   0x0008u
#define ERR_BADBLK  0x0009u
#define ERR_INUSE   0x000Cu
#define ERR_NOFILES 0x0012u
#define ERR_BADDRV  0x000Fu

enum { SFT_FREE = 0, SFT_CON, SFT_AUX, SFT_PRN, SFT_HOST, SFT_FAT };

struct sft {
    uint16_t ref;
    uint8_t kind;
    uint8_t mode;          /* 0=ro 1=wo 2=rw */
    uint16_t host;
    uint32_t pos;
    uint32_t size;
    uint16_t cluster;      /* FAT start cluster */
    uint16_t owner;        /* PSP that opened it */
    uint16_t dir_cluster;  /* FAT dir entry location */
    uint16_t dir_index;
    char name11[11];
    char path[37];
};

struct fcbopen {
    uint8_t used;
    uint16_t owner;
    uint16_t fcb_seg, fcb_off;
    uint8_t kind;
    uint8_t mode;
    uint16_t host;
    uint16_t cluster, dir_cluster, dir_index;
    uint32_t size;
    char name11[11];
};

struct execframe {
    uint16_t ip, cs, ss, sp, flags;
    uint16_t ax, bx, cx, dx, si, di, bp, ds, es;
    uint16_t psp;
    uint8_t used;
};

struct dos {
    rosetta_hal *h;
    x86 *c;
    bios *b;

    char cwd[2][80];       /* 0=A: 1=C: (no drive, no trailing backslash) */
    uint8_t cur_drive;     /* DOS numbering: 0=A, 2=C */

    struct sft sft[DOS_SFT_ENTRIES];
    struct fcbopen fcb[8];
    struct execframe frame[16];
    int depth;
    uint16_t cur_psp;
    uint8_t last_exit;
    int exited;
    uint8_t resident;

    uint16_t dta_seg, dta_off;
    struct {
        int active;
        int kind;           /* 1=FAT 2=host enumeration 3=bounded probes */
        uint16_t dir_cluster;
        uint16_t index;
        uint8_t drive;      /* internal index */
        uint8_t fcb_style, attr;
        char pat[13];       /* 8.3 pattern (FAT) */
        char hostpat[144];  /* host pattern (C:) */
    } find;

    int line_active;        /* 1 = AH=0Ah, 2 = handle read */
    uint16_t line_seg, line_off, line_want;
    uint8_t line_pos, line_buf[256];
    uint8_t con_extended_pending, con_extended_scan;

    int bpb_ok;
    uint16_t bytes_sec, reserved, root_ents, totsec, spc;
    uint8_t fats, media;
    uint16_t fatsz, fat_sec[2], root_sec, root_secs, data_sec, nclusters;
    struct { int valid; uint32_t lba; uint8_t data[512]; } cache[2];

    uint8_t verify;
    uint16_t ext_ax;
    uint8_t ext_class, ext_action, ext_loc;
    int temp_counter;
    uint16_t msg_seg[5], msg_off[5]; /* INT 2Fh/122Eh get/set pairs */
};

/* --------------------------------------------------------- utilities --- */

static void ret_flags(x86 *c, uint16_t f) {
    uint16_t offset = (uint16_t)(c->r[R_SP] + 4);
    uint16_t saved = x86_read16_seg(c, S_SS, offset);
    /* The INT instruction cleared live IF/TF on entry; preserve the caller's
     * saved values while reporting the service's CF/ZF and other results. */
    f = (uint16_t)((f & ~(F_IF | F_TF)) | (saved & (F_IF | F_TF)));
    c->flags = f;
    x86_write16_seg(c, S_SS, offset, f);
}
static void set_ok(x86 *c)   { ret_flags(c, (uint16_t)(c->flags & ~F_CF)); }
static void set_err(dos *d, x86 *c, uint16_t code) {
    d->ext_ax = code;
    d->ext_class = 2; d->ext_action = 3; d->ext_loc = 1;
    c->r[R_AX] = code;
    ret_flags(c, (uint16_t)(c->flags | F_CF));
}

/* Undo the private-vector frame and rewind to re-execute the `int`. */
/* Block inside the E4 stub: rewind to re-execute `int E4` after the
 * machine loop pumps input.  The caller's INT 21h frame stays on the
 * stack; the stub's IRET returns to the guest once the call succeeds. */
static int block_here(x86 *c) {
    c->ip = (uint16_t)(c->ip - 2);
    return DOS_BLOCKED;
}

static uint32_t gphys(x86 *c, int seg, uint16_t off) {
    return x86_phys(c->seg[seg], off);
}
static void gwrite(x86 *c, int seg, uint16_t off, const void *src, uint32_t n) {
    uint32_t p = gphys(c, seg, off), i;
    const uint8_t *s = (const uint8_t *)src;
    for (i = 0; i < n; i++) x86_write8(c, p + i, s[i]);
}
/* Write to an absolute segment:offset (PSP/DTA work with arbitrary DS). */
static void pw(x86 *c, uint16_t seg, uint16_t off, const void *src, uint32_t n) {
    uint32_t p = ((uint32_t)seg << 4) + off, i;
    const uint8_t *b = (const uint8_t *)src;
    for (i = 0; i < n; i++) x86_write8(c, p + i, b[i]);
}
static uint8_t pr8(x86 *c, uint16_t seg, uint16_t off) {
    return x86_read8(c, ((uint32_t)seg << 4) + off);
}
static uint16_t pr16(x86 *c, uint16_t seg, uint16_t off) {
    uint32_t p = ((uint32_t)seg << 4) + off;
    return (uint16_t)(x86_read8(c, p) | (x86_read8(c, p + 1) << 8));
}
static void pw16(x86 *c, uint16_t seg, uint16_t off, uint16_t v) {
    uint8_t b[2];
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    pw(c, seg, off, b, 2);
}

static uint16_t dos_date(bios *b) { uint16_t d, t; bios_datetime(b, &d, &t); return d; }
static uint16_t dos_time(bios *b) { uint16_t d, t; bios_datetime(b, &d, &t); return t; }

/* ------------------------------------------------------ arenas (MCB) --- */

/* MCB layout per MS-DOS 4.00 inc/arena.inc:
 *   +0 signature, +1 owner (word), +3 size in paragraphs (word),
 *   +6 reserved (3), +8 owner name (8) */
static uint16_t mcb_size(dos *d, uint16_t m) {
    return x86_read16(d->c, (uint32_t)m * 16 + 3);
}
static uint16_t mcb_owner(dos *d, uint16_t m) {
    return x86_read16(d->c, (uint32_t)m * 16 + 1);
}
static int mcb_valid(dos *d, uint16_t m) {
    uint8_t s = x86_read8(d->c, (uint32_t)m * 16);
    return s == 'M' || s == 'Z';
}
static void mcb_set(dos *d, uint16_t m, uint8_t sig, uint16_t owner, uint16_t size) {
    uint32_t p = (uint32_t)m * 16;
    int i;
    x86_write8(d->c, p, sig);
    x86_write16(d->c, p + 1, owner);
    x86_write16(d->c, p + 3, size);
    x86_write8(d->c, p + 5, 0);
    x86_write8(d->c, p + 6, 0);
    x86_write8(d->c, p + 7, 0);
    for (i = 0; i < 8; i++) x86_write8(d->c, p + 8 + i, 0);
}
static uint16_t mcb_next(dos *d, uint16_t m) {
    return (uint16_t)(m + mcb_size(d, m) + 1);
}
static int mcb_of_block(dos *d, uint16_t seg, uint16_t *out) {
    uint16_t m = ARENA_SYS0;
    int guard = 0;
    while (guard++ < 512 && mcb_valid(d, m)) {
        if ((uint16_t)(m + 1) == seg) { *out = m; return 0; }
        uint16_t n = mcb_next(d, m);
        if (n <= m) break;
        m = n;
    }
    return -1;
}

static int arena_alloc(dos *d, uint16_t req, uint16_t *out) {
    x86 *c = d->c;
    uint16_t m = ARENA_SYS0;
    int guard = 0;
    if (req == 0) return -1;
    while (guard++ < 512 && mcb_valid(d, m)) {
        uint16_t sz = mcb_size(d, m);
        if (mcb_owner(d, m) == 0 && sz >= req) {
            {
                /* DOS: the new block's owner is the caller's PSP (the
                 * initial load has cur_psp=0 -> temp owner = block seg;
                 * exec re-owns to the child PSP right after). */
                uint16_t own = d->cur_psp ? d->cur_psp
                                          : (uint16_t)(m + 1);
                if (sz >= (uint16_t)(req + 2)) {
                    uint8_t osig = x86_read8(c, (uint32_t)m * 16);
                    /* first part always has a successor -> 'M';
                     * remainder keeps the original end-of-chain signature */
                    mcb_set(d, m, 'M', own, req);
                    mcb_set(d, (uint16_t)(m + req + 1), osig, 0,
                            (uint16_t)(sz - req - 1));
                } else {
                    /* absorbed whole: owner only, signature untouched */
                    x86_write16(c, (uint32_t)m * 16 + 1, own);
                }
            }
            *out = (uint16_t)(m + 1);
            return 0;
        }
        uint16_t n = mcb_next(d, m);
        if (n <= m) break;
        m = n;
    }
    return -1;
}

static int arena_largest(dos *d, uint16_t *out) {
    uint16_t m = ARENA_SYS0, best = 0;
    int guard = 0;
    while (guard++ < 512 && mcb_valid(d, m)) {
        if (mcb_owner(d, m) == 0) {
            uint16_t sz = mcb_size(d, m);
            if (sz > best) best = sz;
        }
        uint16_t n = mcb_next(d, m);
        if (n <= m) break;
        m = n;
    }
    *out = best;
    return best ? 0 : -1;
}

static void coalesce(dos *d, uint16_t m) {
    x86 *c = d->c;
    for (;;) {                                  /* with next */
        if (!mcb_valid(d, m)) return;
        uint16_t sz = mcb_size(d, m), n = mcb_next(d, m);
        if (n <= m || !mcb_valid(d, n) || mcb_owner(d, n) != 0) break;
        mcb_set(d, m, x86_read8(c, (uint32_t)n * 16), 0,
                (uint16_t)(sz + mcb_size(d, n) + 1));
    }
    {                                           /* with previous */
        uint16_t p = ARENA_SYS0;
        int guard = 0;
        while (guard++ < 512 && mcb_valid(d, p)) {
            uint16_t n = mcb_next(d, p);
            if (n == m) {
                if (mcb_owner(d, p) == 0)
                    mcb_set(d, p, x86_read8(c, (uint32_t)m * 16), 0,
                            (uint16_t)(mcb_size(d, p) + mcb_size(d, m) + 1));
                return;
            }
            if (n <= p) return;
            p = n;
        }
    }
}

static int arena_free(dos *d, uint16_t seg) {
    uint16_t m;
    if (mcb_of_block(d, seg, &m) != 0) return -1;
    if (mcb_owner(d, m) != d->cur_psp && mcb_owner(d, m) != seg)
        return -1;
    mcb_set(d, m, x86_read8(d->c, (uint32_t)m * 16), 0, mcb_size(d, m));
    coalesce(d, m);
    return 0;
}

/* Return a DOS error; on insufficient memory report this block's largest
 * contiguous size (not the largest unrelated free block). */
static int arena_resize(dos *d, uint16_t seg, uint16_t newsize, uint16_t *maximum) {
    x86 *c = d->c;
    uint16_t m, sz;
    uint16_t own;
    if (mcb_of_block(d, seg, &m) != 0) return ERR_BADBLK;
    if (mcb_owner(d, m) != d->cur_psp && mcb_owner(d, m) != seg)
        return ERR_BADBLK;                         /* DOS: caller's PSP */
    own = mcb_owner(d, m);
    sz = mcb_size(d, m);
    if (maximum) *maximum = sz;
    if (newsize == sz) return 0;
    if (newsize < sz) {
        uint16_t rest = (uint16_t)(sz - newsize);
        if (getenv("ROSETTA_I21DBG"))
            fprintf(stderr, "  resize shrink: m=%04x sz=%04x new=%04x rest=%04x\n",
                    m, sz, newsize, rest);
        if (rest >= 1) {
            uint8_t osig = x86_read8(c, (uint32_t)m * 16);
            mcb_set(d, m, 'M', own, newsize);
            /* remainder ends where the block ended: keep 'Z' if it was last */
            mcb_set(d, (uint16_t)(m + newsize + 1), osig, 0,
                    (uint16_t)(rest - 1));
            coalesce(d, (uint16_t)(m + newsize + 1));
            if (getenv("ROSETTA_I21DBG")) {
                uint16_t r = (uint16_t)(m + newsize + 1);
                fprintf(stderr, "  after shrink: rem@%04x sig=%02x owner=%04x sz=%04x next=%04x nsig=%02x\n",
                        r, x86_read8(c, (uint32_t)r * 16), mcb_owner(d, r),
                        mcb_size(d, r), mcb_next(d, r),
                        x86_read8(c, (uint32_t)mcb_next(d, r) * 16));
            }
        }
        return 0;
    }
    {
        /* MS-DOS coalesces following free blocks even when growth fails. */
        uint8_t sig = x86_read8(c, (uint32_t)m * 16);
        while (sig != 'Z') {
            uint16_t n = mcb_next(d, m);
            uint32_t total;
            if (n <= m || !mcb_valid(d, n)) return ERR_MCB;
            if (mcb_owner(d, n) != 0) break;
            total = (uint32_t)sz + 1u + mcb_size(d, n);
            if (total > 0xffffu) return ERR_MCB;
            sz = (uint16_t)total;
            sig = x86_read8(c, (uint32_t)n * 16);
            mcb_set(d, m, sig, own, sz);
        }
        if (maximum) *maximum = sz;
        if (sz < newsize) return ERR_NOMEM;
        if (sz != newsize) {
            mcb_set(d, m, 'M', own, newsize);
            mcb_set(d, (uint16_t)(m + newsize + 1), sig, 0,
                    (uint16_t)(sz - newsize - 1));
        }
    }
    return 0;
}

/* -------------------------------------------------------------- PSP ---- */

static void build_psp(dos *d, x86 *c, uint16_t psp, uint16_t parent,
                      const char *cmdtail, uint16_t envseg, uint16_t endseg) {
    uint8_t z[256];
    int i, v;
    memset(z, 0, sizeof z);
    z[0] = 0xCD; z[1] = 0x20;                       /* INT 20h */
    z[2] = (uint8_t)endseg; z[3] = (uint8_t)(endseg >> 8);
    z[5] = 0xCD; z[6] = 0x21; z[7] = 0xCB;          /* CP/M-style dispatcher */
    pw(c, psp, 0, z, 256);
    for (v = 0; v < 3; v++) {                       /* INT 22/23/24 copies */
        uint8_t tmp[4];
        uint16_t vec = (uint16_t)(0x22 + v);
        for (i = 0; i < 4; i++) tmp[i] = x86_read8(c, (uint32_t)vec * 4 + i);
        pw(c, psp, (uint16_t)(0x0A + v * 4), tmp, 4);
    }
    z[0] = (uint8_t)parent; z[1] = (uint8_t)(parent >> 8);
    pw(c, psp, 0x16, z, 2);   /* parent PID */
    for (i = 0; i < 20; i++) z[i] = 0xFF;
    z[0] = 0; z[1] = 1; z[2] = 2; z[3] = 3; z[4] = 4;
    pw(c, psp, 0x18, z, 20);  /* JFN table */
    z[0] = (uint8_t)envseg; z[1] = (uint8_t)(envseg >> 8);
    pw(c, psp, 0x2C, z, 2);
    for (i = 0; i < 4; i++) z[i] = 0;
    pw(c, psp, 0x2E, z, 4);   /* user stack dd */
    z[0] = 20; z[1] = 0;
    pw(c, psp, 0x32, z, 2);   /* JFN length */
    z[0] = 0x18; z[1] = 0; z[2] = (uint8_t)psp; z[3] = (uint8_t)(psp >> 8);
    pw(c, psp, 0x34, z, 4);   /* JFN pointer */
    for (i = 0; i < 4; i++) z[i] = 0;
    pw(c, psp, 0x38, z, 4);   /* next PDB */
    z[0] = 0xCD; z[1] = 0x21; z[2] = 0xCB;
    pw(c, psp, 0x50, z, 3);   /* PDB_Call_system */
    /* FCBs parsed from the command tail (DOS behavior) */
    {
        const char *p = cmdtail;
        int f;
        for (f = 0; f < 2; f++) {
            uint8_t fcb[36];
            int ni, ei;
            memset(fcb, 0, sizeof fcb);
            memset(fcb + 1, ' ', 11);
            while (*p == ' ') p++;
            if (*p) {
                if (p[0] && p[1] == ':') { fcb[0] = (uint8_t)(p[0] & 0x1F); p += 2; }
                for (ni = 0; ni < 8 && *p && *p != ' ' && *p != '.'; ni++)
                    fcb[1 + ni] = (uint8_t)toupper((unsigned char)*p++);
                if (*p == '.') {
                    p++;
                    for (ei = 0; ei < 3 && *p && *p != ' '; ei++)
                        fcb[9 + ei] = (uint8_t)toupper((unsigned char)*p++);
                }
                while (*p && *p != ' ') p++;
            }
            fcb[0x0E] = 0x80;                        /* record size 128 */
            pw(c, psp, (uint16_t)(f ? 0x6C : 0x5C), fcb, 36);
        }
    }
    {                                               /* command tail at 80h */
        uint8_t t[130];
        size_t n = strlen(cmdtail);
        if (n > 127) n = 127;
        t[0] = (uint8_t)n;
        memcpy(t + 1, cmdtail, n);
        t[1 + n] = 0x0D;
        pw(c, psp, 0x80, t, (uint32_t)(2 + n));
    }
}

/* ------------------------------------------------------ SFT / handles -- */

static void sft_sync(dos *d) {
    uint8_t buf[DOS_SFT_SIZE];
    int i, k;
    for (i = 0; i < DOS_SFT_ENTRIES; i++) {
        struct sft *s = &d->sft[i];
        memset(buf, 0, sizeof buf);
        buf[0] = (uint8_t)s->ref; buf[1] = (uint8_t)(s->ref >> 8);
        buf[2] = s->kind;
        buf[3] = s->mode;
        buf[4] = (uint8_t)s->host; buf[5] = (uint8_t)(s->host >> 8);
        buf[6] = (uint8_t)s->pos;  buf[7] = (uint8_t)(s->pos >> 8);
        buf[8] = (uint8_t)(s->pos >> 16); buf[9] = (uint8_t)(s->pos >> 24);
        buf[10] = (uint8_t)s->size; buf[11] = (uint8_t)(s->size >> 8);
        buf[12] = (uint8_t)(s->size >> 16); buf[13] = (uint8_t)(s->size >> 24);
        buf[14] = (uint8_t)s->cluster; buf[15] = (uint8_t)(s->cluster >> 8);
        buf[16] = (uint8_t)s->dir_cluster; buf[17] = (uint8_t)(s->dir_cluster >> 8);
        buf[18] = (uint8_t)s->dir_index; buf[19] = (uint8_t)(s->dir_index >> 8);
        for (k = 0; k < 11; k++) buf[20 + k] = (uint8_t)s->name11[k];
        memcpy(buf + 31, s->path, 37);
        /* absolute DOSDATA write: segment VALUE in pw(), not the S_DS index */
        pw(d->c, (uint16_t)ROSETTA_DOS_SEG,
           (uint16_t)(DOSD_SFT + i * DOS_SFT_SIZE), buf, DOS_SFT_SIZE);
    }
}

static int sft_alloc(dos *d) {
    int i;
    for (i = 5; i < DOS_SFT_ENTRIES; i++)
        if (d->sft[i].kind == SFT_FREE) return i;
    return -1;
}

static void sft_release(dos *d, int i) {
    struct sft *s = &d->sft[i];
    if (s->kind == SFT_FREE) return;
    if (s->ref > 0) s->ref--;
    if (s->ref == 0) {
        if (s->kind == SFT_HOST && s->host) d->h->fs_close(d->h->ctx, s->host);
        memset(s, 0, sizeof *s);
    }
}

/* JFT byte -> SFT index (-1 invalid). */
static int jft_index(dos *d, uint16_t jfn) {
    uint8_t idx;
    if (jfn >= 20) return -1;
    idx = pr8(d->c, d->cur_psp, (uint16_t)(0x18 + jfn));
    if (idx == 0xFF || idx >= DOS_SFT_ENTRIES) return -1;
    if (d->sft[idx].kind == SFT_FREE) return -1;
    return idx;
}

/* ------------------------------------------------------------- FAT12 --- */

static int fat_load_bpb(dos *d) {
    uint8_t sec[512];
    uint32_t root_sec, root_secs, data_sec, clusters;
    if (d->bpb_ok) return 0;
    if (d->h->storage_read(d->h->ctx, 0, 1, sec) != 0) return -1;
    if (sec[510] != 0x55 || sec[511] != 0xAA) return -1;
    d->bytes_sec = (uint16_t)(sec[11] | (sec[12] << 8));
    d->spc = sec[13];
    d->reserved = (uint16_t)(sec[14] | (sec[15] << 8));
    d->fats = sec[16];
    d->root_ents = (uint16_t)(sec[17] | (sec[18] << 8));
    d->totsec = (uint16_t)(sec[19] | (sec[20] << 8));
    d->media = sec[21];
    d->fatsz = (uint16_t)(sec[22] | (sec[23] << 8));
    if (d->bytes_sec != 512 || d->spc == 0 || (d->spc & (d->spc - 1)) ||
        d->spc > 128 || !d->reserved || d->fats < 1 || d->fats > 2 ||
        !d->root_ents || !d->fatsz || !d->totsec) return -1;
    /* This engine implements FAT12, not FAT16. Compute geometry without
     * 16-bit overflow before accepting it, and verify the FAT can hold every
     * cluster. Never silently treat a FAT16 image as writable FAT12. */
    root_sec = (uint32_t)d->reserved + (uint32_t)d->fatsz * d->fats;
    root_secs = ((uint32_t)d->root_ents * 32u + 511u) / 512u;
    data_sec = root_sec + root_secs;
    if (data_sec >= d->totsec) return -1;
    clusters = (d->totsec - data_sec) / d->spc;
    if (!clusters || clusters >= 4085 ||
        ((clusters + 2u) * 3u + 1u) / 2u > (uint32_t)d->fatsz * 512u) return -1;
    d->fat_sec[0] = d->reserved;
    d->fat_sec[1] = (uint16_t)(d->reserved + d->fatsz);
    d->root_sec = (uint16_t)root_sec;
    d->root_secs = (uint16_t)root_secs;
    d->data_sec = (uint16_t)data_sec;
    d->nclusters = (uint16_t)clusters;
    d->cache[0].valid = d->cache[1].valid = 0;
    d->bpb_ok = 1;
    {
        /* DPB per inc/dpb.inc (33 bytes) */
        uint8_t dpb[33];
        int sh = 0;
        memset(dpb, 0, sizeof dpb);
        dpb[0] = 0;                                    /* drive A=0 */
        dpb[1] = 0;                                    /* unit */
        dpb[2] = 0x00; dpb[3] = 0x02;                  /* sector size 512 */
        dpb[4] = (uint8_t)(d->spc - 1);                /* cluster mask */
        while ((1u << sh) < d->spc) sh++;
        dpb[5] = (uint8_t)sh;                          /* cluster shift */
        dpb[6] = (uint8_t)d->fat_sec[0]; dpb[7] = (uint8_t)(d->fat_sec[0] >> 8);
        dpb[8] = d->fats;
        dpb[9] = (uint8_t)d->root_ents; dpb[10] = (uint8_t)(d->root_ents >> 8);
        dpb[11] = (uint8_t)d->data_sec; dpb[12] = (uint8_t)(d->data_sec >> 8);
        dpb[13] = (uint8_t)(d->nclusters + 1);
        dpb[14] = (uint8_t)((d->nclusters + 1) >> 8);
        dpb[15] = (uint8_t)d->fatsz; dpb[16] = (uint8_t)(d->fatsz >> 8);
        dpb[17] = (uint8_t)d->root_sec; dpb[18] = (uint8_t)(d->root_sec >> 8);
        dpb[19] = 0x32; dpb[20] = 0xE0;                /* driver F000:E032 */
        dpb[21] = 0x00; dpb[22] = 0xF0;
        dpb[23] = d->media;
        dpb[24] = 0xFF;                                /* force media check */
        dpb[25] = 0x40; dpb[26] = 0x01;                /* next DPB F000:0140 */
        dpb[27] = 0x00; dpb[28] = 0xF0;
        dpb[29] = 0x00; dpb[30] = 0x00;                /* next free cluster */
        dpb[31] = 0xFF; dpb[32] = 0xFF;                /* free count: -1 */
        pw(d->c, ROSETTA_DOS_SEG, DOSD_DPB_A, dpb, 33);
    }
    return 0;
}

static int cache_get(dos *d, int w, uint32_t lba, uint8_t **out) {
    if (!d->cache[w].valid || d->cache[w].lba != lba) {
        if (d->h->storage_read(d->h->ctx, lba, 1, d->cache[w].data) != 0)
            return -1;
        d->cache[w].lba = lba;
        d->cache[w].valid = 1;
    }
    *out = d->cache[w].data;
    return 0;
}
static int cache_flush(dos *d, int w) {
    if (!d->cache[w].valid) return 0;
    return d->h->storage_write(d->h->ctx, d->cache[w].lba, 1, d->cache[w].data);
}

static uint16_t fat_get(dos *d, uint16_t idx) {
    uint32_t off = (uint32_t)idx * 3 / 2;
    uint32_t lba = d->fat_sec[0] + off / 512;
    uint32_t in = off % 512;
    uint8_t *sec;
    uint16_t v;
    if (cache_get(d, 0, lba, &sec) != 0) return 0xFFF;
    if (in + 1 < 512) {
        v = (uint16_t)(sec[in] | (sec[in + 1] << 8));
    } else {
        uint8_t b0 = sec[511];
        uint8_t *s2;
        if (cache_get(d, 0, lba + 1, &s2) != 0) return 0xFFF;
        v = (uint16_t)(b0 | (s2[0] << 8));
    }
    return (idx & 1) ? (uint16_t)(v >> 4) : (uint16_t)(v & 0x0FFF);
}

static void fat_set(dos *d, uint16_t idx, uint16_t val) {
    uint32_t off = (uint32_t)idx * 3 / 2;
    uint32_t lba = d->fat_sec[0] + off / 512;
    uint32_t in = off % 512;
    uint8_t *sec;
    if (cache_get(d, 0, lba, &sec) != 0) return;
    if (idx & 1) {
        sec[in] = (uint8_t)((sec[in] & 0x0F) | ((val & 0x0FFF) << 4));
        if (in + 1 < 512) sec[in + 1] = (uint8_t)(val >> 4);
        else {
            uint8_t *s2;
            if (cache_get(d, 0, lba + 1, &s2) == 0) s2[0] = (uint8_t)(val >> 4);
        }
    } else {
        sec[in] = (uint8_t)(val & 0xFF);
        if (in + 1 < 512) sec[in + 1] = (uint8_t)((sec[in + 1] & 0xF0) | ((val >> 8) & 0x0F));
        else {
            uint8_t *s2;
            if (cache_get(d, 0, lba + 1, &s2) == 0) s2[0] = (uint8_t)((s2[0] & 0xF0) | ((val >> 8) & 0x0F));
        }
    }
}

static int fat_alloc_cluster(dos *d, uint16_t *out) {
    uint16_t i;
    for (i = 2; i < (uint16_t)(d->nclusters + 2); i++)
        if (fat_get(d, i) == 0) { fat_set(d, i, 0xFFF); *out = i; return 0; }
    return -1;
}

static void fat_free_chain(dos *d, uint16_t cl) {
    int guard = 0;
    while (cl >= 2 && cl < 0xFF0 && guard++ < 65535) {
        uint16_t n = fat_get(d, cl);
        fat_set(d, cl, 0);
        cl = n;
    }
}

static uint16_t fat_seek_cluster(dos *d, uint16_t start, uint32_t *off_in) {
    uint32_t clb = (uint32_t)d->spc * 512;
    uint16_t cl = start;
    int guard = 0;
    while (*off_in >= clb && guard++ < 65535) {
        uint16_t n = fat_get(d, cl);
        if (n >= 0xFF8 || n < 2) return 0;
        cl = n;
        *off_in -= clb;
    }
    return cl;
}

static int fat_read(dos *d, uint16_t start, uint32_t off, uint8_t *buf, uint32_t n) {
    uint32_t done = 0;
    if (fat_load_bpb(d) != 0) return -1;
    if (start < 2) return 0;
    while (done < n) {
        uint32_t o = off + done;
        uint16_t cl = fat_seek_cluster(d, start, &o);
        uint32_t lba, in, chunk;
        if (cl < 2) break;
        lba = d->data_sec + (uint32_t)(cl - 2) * d->spc + (o / 512);
        in = o % 512;
        chunk = 512 - in;
        if (chunk > n - done) chunk = n - done;
        if (d->h->storage_read(d->h->ctx, lba, 1, d->cache[1].data) != 0)
            return -1;
        memcpy(buf + done, d->cache[1].data + in, chunk);
        d->cache[1].valid = 0;
        done += chunk;
    }
    return (int)done;
}

/* Writes data, growing the chain as needed. *start is updated when the
 * first cluster had to be allocated.  *new_size receives the high-water
 * mark. */
static int fat_write(dos *d, uint16_t *start, uint32_t off,
                    const uint8_t *buf, uint32_t n, uint32_t *new_size) {
    uint32_t done = 0;
    if (fat_load_bpb(d) != 0) return -1;
    while (done < n) {
        uint32_t o = off + done;
        uint32_t clb = (uint32_t)d->spc * 512;
        uint16_t cl;
        int guard = 0;
        if (*start < 2) {
            if (fat_alloc_cluster(d, start) != 0) return -1;
        }
        cl = *start;
        while (o >= clb && guard++ < 65535) {
            uint16_t nx = fat_get(d, cl);
            if (nx >= 0xFF8 || nx < 2) {
                uint16_t nc;
                if (fat_alloc_cluster(d, &nc) != 0) return -1;
                fat_set(d, cl, nc);
                nx = nc;
            }
            cl = nx;
            o -= clb;
        }
        {
            uint32_t lba = d->data_sec + (uint32_t)(cl - 2) * d->spc + (o / 512);
            uint32_t in = o % 512;
            uint32_t chunk = 512 - in;
            if (chunk > n - done) chunk = n - done;
            if (d->h->storage_read(d->h->ctx, lba, 1, d->cache[1].data) != 0)
                return -1;
            memcpy(d->cache[1].data + in, buf + done, chunk);
            if (d->h->storage_write(d->h->ctx, lba, 1, d->cache[1].data) != 0)
                return -1;
            d->cache[1].valid = 0;
            done += chunk;
        }
    }
    if (new_size && off + done > *new_size) *new_size = off + done;
    return (int)done;
}

/* -------------------------------------------------- directory entries --- */

typedef struct {
    uint8_t name[11];
    uint8_t attr;
    uint16_t time, date;
    uint16_t cluster;
    uint32_t size;
    uint16_t index;
} dent;

static int dir_read(dos *d, uint16_t dir_cl, uint16_t idx, dent *e) {
    uint8_t raw[32];
    uint32_t off = (uint32_t)idx * 32;
    if (fat_load_bpb(d) != 0) return -1;
    if (dir_cl == 0) {
        uint8_t *sec;
        if (idx >= d->root_ents) return -1;
        if (cache_get(d, 1, d->root_sec + off / 512, &sec) != 0) return -1;
        memcpy(raw, sec + (off % 512), 32);
    } else {
        if (fat_read(d, dir_cl, off, raw, 32) != 32) return -1;
    }
    memcpy(e->name, raw, 11);
    e->attr = raw[11];
    e->time = (uint16_t)(raw[22] | (raw[23] << 8));
    e->date = (uint16_t)(raw[24] | (raw[25] << 8));
    e->cluster = (uint16_t)(raw[26] | (raw[27] << 8));
    e->size = (uint32_t)raw[28] | ((uint32_t)raw[29] << 8) |
              ((uint32_t)raw[30] << 16) | ((uint32_t)raw[31] << 24);
    e->index = idx;
    return 0;
}

static int dir_write(dos *d, uint16_t dir_cl, uint16_t idx, const dent *e) {
    uint8_t raw[32];
    uint32_t off = (uint32_t)idx * 32;
    if (fat_load_bpb(d) != 0) return -1;
    memset(raw, 0, 32);
    memcpy(raw, e->name, 11);
    raw[11] = e->attr;
    raw[22] = (uint8_t)e->time;  raw[23] = (uint8_t)(e->time >> 8);
    raw[24] = (uint8_t)e->date;  raw[25] = (uint8_t)(e->date >> 8);
    raw[26] = (uint8_t)e->cluster; raw[27] = (uint8_t)(e->cluster >> 8);
    raw[28] = (uint8_t)e->size; raw[29] = (uint8_t)(e->size >> 8);
    raw[30] = (uint8_t)(e->size >> 16); raw[31] = (uint8_t)(e->size >> 24);
    if (dir_cl == 0) {
        uint8_t *sec;
        if (idx >= d->root_ents) return -1;
        if (cache_get(d, 1, d->root_sec + off / 512, &sec) != 0) return -1;
        memcpy(sec + (off % 512), raw, 32);
        return cache_flush(d, 1);
    }
    return fat_write(d, &dir_cl, off, raw, 32, NULL) == 32 ? 0 : -1;
}

static int dir_max(dos *d, uint16_t dir_cl) {
    uint16_t cl;
    int n = 0, guard = 0;
    if (dir_cl == 0) return d->root_ents;
    cl = dir_cl;
    while (cl >= 2 && cl < 0xFF8 && guard++ < 4096) {
        n += (int)((uint32_t)d->spc * 512 / 32);
        cl = fat_get(d, cl);
    }
    return n;
}

/* ---------------------------------------------------- name helpers ----- */

static void name_to_11(const char *n, char out[11]) {
    int i;
    memset(out, ' ', 11);
    for (i = 0; i < 8 && n[i] && n[i] != '.' && n[i] != '\\'; i++) {
        if (n[i] == '*') {            /* DOS: '*' fills the field with '?' */
            while (i < 8) out[i++] = '?';
            break;
        }
        out[i] = (char)toupper((unsigned char)n[i]);
    }
    {
        const char *dot = strchr(n, '.');
        if (dot)
            for (i = 0; i < 3 && dot[1 + i] && dot[1 + i] != '\\'; i++) {
                if (dot[1 + i] == '*') {
                    while (i < 3) out[8 + i++] = '?';
                    break;
                }
                out[8 + i] = (char)toupper((unsigned char)dot[1 + i]);
            }
    }
}

static int match11(const char pat[11], const uint8_t ent[11]) {
    int i;
    for (i = 0; i < 11; i++) {
        if (pat[i] == '?') continue;
        if (toupper((unsigned char)ent[i]) != toupper((unsigned char)pat[i]))
            return 0;
    }
    return 1;
}

/* Exact match (no '?' wildcards) — used by open/create. */
static int match11_exact(const char pat[11], const uint8_t ent[11]) {
    int i;
    for (i = 0; i < 11; i++)
        if (toupper((unsigned char)ent[i]) != toupper((unsigned char)pat[i]))
            return 0;
    return 1;
}

static void ent_to_str(const uint8_t name[11], char *out) {
    int i, n = 0;
    for (i = 0; i < 8 && name[i] != ' '; i++) out[n++] = (char)name[i];
    if (name[8] != ' ') {
        out[n++] = '.';
        for (i = 8; i < 11 && name[i] != ' '; i++) out[n++] = (char)name[i];
    }
    out[n] = 0;
}

/* ------------------------------------------------- path resolution ----- */

typedef struct {
    uint8_t drive;            /* 0=A 1=C */
    char host[128];           /* C: path with '/' */
    char comps[8][13];
    int ncomp;
    char fname[13];
} rpath;

static int path_parse(dos *d, const char *in, int def_drive, rpath *out) {
    const char *p = in;
    int abs = 0;
    char work[160];
    char *s, *comp[16];
    int nc = 0, i;
    size_t n;

    memset(out, 0, sizeof *out);
    out->drive = (uint8_t)def_drive;
    if (p[0] && p[1] == ':') {
        char dr = (char)toupper((unsigned char)p[0]);
        if (dr == 'A') out->drive = 0;
        else if (dr == 'C') out->drive = 1;
        else return -1;
        p += 2;
    }
    if (*p == '\\' || *p == '/') { abs = 1; p++; }
    n = strlen(p);
    if (n >= sizeof work) return -1;
    memcpy(work, p, n + 1);

    s = work;
    while (*s && nc < 16) {
        while (*s == '\\' || *s == '/') s++;
        if (!*s) break;
        comp[nc++] = s;
        while (*s && *s != '\\' && *s != '/') s++;
        if (*s) *s++ = 0;
    }
    if (*s) return -1;                 /* too many path components */
    if (nc > 0) {
        if (strlen(comp[nc - 1]) >= sizeof out->fname) return -1;
        snprintf(out->fname, sizeof out->fname, "%s", comp[nc - 1]);
        nc--;
    }
    {
        char stack[8][13];
        int sp = 0;
        const char *base = out->drive == 0 ? d->cwd[0] : d->cwd[1];
        if (!abs && base[0]) {
            char tmp[80], *t, *c2;
            snprintf(tmp, sizeof tmp, "%s", base);
            t = tmp;
            while (*t) {
                while (*t == '\\') t++;
                if (!*t) break;
                c2 = t;
                while (*t && *t != '\\') t++;
                if (*t) *t++ = 0;
                if (sp >= 8 || strlen(c2) >= sizeof stack[0]) return -1;
                snprintf(stack[sp++], sizeof stack[0], "%s", c2);
            }
        }
        for (i = 0; i < nc; i++) {
            if (!strcmp(comp[i], ".")) continue;
            if (!strcmp(comp[i], "..")) { if (sp > 0) sp--; continue; }
            if (sp >= 8 || strlen(comp[i]) >= sizeof stack[0]) return -1;
            snprintf(stack[sp++], sizeof stack[0], "%s", comp[i]);
        }
        out->ncomp = sp;
        for (i = 0; i < sp; i++) {
            size_t n = strlen(stack[i]);
            if (n > 12) n = 12;
            memcpy(out->comps[i], stack[i], n);
            out->comps[i][n] = 0;
        }
    }
    {
        char *h = out->host;
        *h = 0;
        for (i = 0; i < out->ncomp; i++) {
            if (i) *h++ = '/';
            snprintf(h, sizeof out->host - (size_t)(h - out->host), "%s",
                     out->comps[i]);
            h += strlen(h);
        }
        if (out->fname[0]) {
            if (out->ncomp) *h++ = '/';
            snprintf(h, sizeof out->host - (size_t)(h - out->host), "%s",
                     out->fname);
        }
    }
    return 0;
}

/* CHDIR treats the final component as a directory too, including . and ...
 * Normalize before validation so the FAT walker never searches for a
 * synthetic parent entry and the stored cwd has no dot components. */
static int path_as_directory(rpath *p) {
    size_t used = 0;
    int i;
    if (!strcmp(p->fname, "..")) {
        if (p->ncomp > 0) p->ncomp--;
    } else if (p->fname[0] && strcmp(p->fname, ".")) {
        if (p->ncomp >= 8) return -1;
        snprintf(p->comps[p->ncomp++], sizeof p->comps[0], "%s", p->fname);
    }
    p->fname[0] = 0;
    p->host[0] = 0;
    for (i = 0; i < p->ncomp; i++) {
        size_t n = strlen(p->comps[i]);
        /* cwd[] is 80 bytes including its terminator. */
        if (used + (i != 0) + n >= 80) return -1;
        if (i) p->host[used++] = '/';
        memcpy(p->host + used, p->comps[i], n);
        used += n;
        p->host[used] = 0;
    }
    return 0;
}

static int fat_walk_dir(dos *d, const rpath *p, uint16_t *dir_out) {
    uint16_t dir = 0;
    int i;
    for (i = 0; i < p->ncomp; i++) {
        char pat[11];
        int n, k, found = 0;
        name_to_11(p->comps[i], pat);
        n = dir_max(d, dir);
        for (k = 0; k < n; k++) {
            dent e;
            if (dir_read(d, dir, (uint16_t)k, &e) != 0) break;
            if (e.name[0] == 0x00 || e.name[0] == 0xE5) continue;
            if (e.attr & 0x08) continue;
            if (!match11(pat, e.name)) continue;
            if (!(e.attr & 0x10)) return -1;
            dir = e.cluster;
            found = 1;
            break;
        }
        if (!found) return -1;
    }
    *dir_out = dir;
    return 0;
}

static int fat_find(dos *d, const rpath *p, dent *e, uint16_t *dir_out) {
    uint16_t dir;
    char pat[11];
    int n, k;
    if (fat_load_bpb(d) != 0) return -1;
    if (fat_walk_dir(d, p, &dir) != 0) return -1;
    name_to_11(p->fname, pat);
    n = dir_max(d, dir);
    for (k = 0; k < n; k++) {
        if (dir_read(d, dir, (uint16_t)k, e) != 0) break;
        if (e->name[0] == 0x00 || e->name[0] == 0xE5) continue;
        if (e->attr & 0x08) continue;
        if (!match11(pat, e->name)) continue;
        if (e->attr & 0x10) continue;
        *dir_out = dir;
        return 0;
    }
    return -1;
}

static int fat_create(dos *d, const rpath *p, dent *e, uint16_t *dir_out) {
    uint16_t dir;
    char pat[11];
    int n, k, free_slot = -1;
    if (fat_load_bpb(d) != 0) return -1;
    if (fat_walk_dir(d, p, &dir) != 0) return -1;
    name_to_11(p->fname, pat);
    n = dir_max(d, dir);
    for (k = 0; k < n; k++) {
        if (dir_read(d, dir, (uint16_t)k, e) != 0) break;
        if (e->name[0] == 0x00) { if (free_slot < 0) free_slot = k; break; }
        if (e->name[0] == 0xE5) { if (free_slot < 0) free_slot = k; continue; }
        if (e->attr & 0x08) continue;
        if (match11(pat, e->name) && !(e->attr & 0x10)) return -1;
    }
    if (free_slot < 0) return -1;
    memset(e, 0, sizeof *e);
    memcpy(e->name, pat, 11);
    e->attr = 0x20;
    e->date = dos_date(d->b);
    e->time = dos_time(d->b);
    e->index = (uint16_t)free_slot;
    if (dir_write(d, dir, e->index, e) != 0) return -1;
    *dir_out = dir;
    return 0;
}

/* -------------------------------------------------- file open bridge --- */

typedef struct {
    int kind;
    uint16_t cluster, dir_cluster, dir_index, host;
    uint32_t size;
    char name11[11];
    char hostpath[136];
    int ro;
} openres;

static int hal_mode(int dosmode, int create, int trunc) {
    int m = ((dosmode & 3) == 0) ? 0 : 1;
    if (create) m |= 2;
    if (trunc) m |= 4;
    return m;
}

/* rc: 0 ok, -1 not found/path, -2 access */
static int file_open(dos *d, const char *path, int dosmode, int create,
                     int trunc, openres *out) {
    rpath p;
    int di = d->cur_drive == 2 ? 1 : 0;
    if (path_parse(d, path, di, &p) != 0) return -1;
    memset(out, 0, sizeof *out);
    if (p.drive == 0) {
        dent e;
        uint16_t dir = 0;
        if (fat_find(d, &p, &e, &dir) != 0) {
            if (!create) return -1;
            if (fat_create(d, &p, &e, &dir) != 0) return -1;
        } else {
            if (create && !trunc) return -1;          /* AH=5Bh: exists */
            if ((e.attr & 0x01) && dosmode != 0) return -2;
            if (trunc) {
                if (e.cluster) fat_free_chain(d, e.cluster);
                e.cluster = 0;
                e.size = 0;
                e.date = dos_date(d->b);
                e.time = dos_time(d->b);
                if (dir_write(d, dir, e.index, &e) != 0) return -1;
            }
        }
        out->kind = SFT_FAT;
        out->cluster = e.cluster;
        out->size = e.size;
        out->dir_cluster = dir;
        out->dir_index = e.index;
        memcpy(out->name11, e.name, 11);
        out->ro = (e.attr & 0x01) != 0;
        return 0;
    }
    {
        int h = d->h->fs_open(d->h->ctx, p.host, hal_mode(dosmode, create, trunc));
        if (h < 0) return -1;
        out->kind = SFT_HOST;
        out->host = (uint16_t)h;
        out->size = (uint32_t)d->h->fs_size(d->h->ctx, h);
        snprintf(out->hostpath, sizeof out->hostpath, "%s", p.host);
        return 0;
    }
}

/* Persist FAT dir entry after a size/date change. */
static void fat_sync_entry(dos *d, struct sft *s) {
    dent e;
    if (dir_read(d, s->dir_cluster, s->dir_index, &e) != 0) return;
    e.size = s->size;
    e.date = dos_date(d->b);
    e.time = dos_time(d->b);
    if (s->cluster) e.cluster = s->cluster;
    dir_write(d, s->dir_cluster, s->dir_index, &e);
}

/* ------------------------------------------------------- DTA / find ---- */

static void put_dta(dos *d, const char *name, uint32_t size, uint8_t attr,
                    uint16_t date, uint16_t time, int fcb_style) {
    uint8_t raw[50];
    size_t nl;
    memset(raw, 0, sizeof raw);
    if (fcb_style) {
        unsigned base = fcb_style == 2 ? 7 : 0;
        uint8_t name11[11];
        if (base) { raw[0] = 0xff; raw[6] = d->find.attr; }
        raw[base] = (uint8_t)(d->find.drive ? 3 : 1);
        name_to_11(name, (char *)name11);
        memcpy(raw + base + 1, name11, 11);
        raw[base + 12] = attr;
        raw[base + 23] = (uint8_t)time; raw[base + 24] = (uint8_t)(time >> 8);
        raw[base + 25] = (uint8_t)date; raw[base + 26] = (uint8_t)(date >> 8);
        raw[base + 29] = (uint8_t)size; raw[base + 30] = (uint8_t)(size >> 8);
        raw[base + 31] = (uint8_t)(size >> 16); raw[base + 32] = (uint8_t)(size >> 24);
        pw(d->c, d->dta_seg, d->dta_off, raw, base + 33);
        return;
    }
    raw[0x15] = attr;
    raw[0x16] = (uint8_t)time; raw[0x17] = (uint8_t)(time >> 8);
    raw[0x18] = (uint8_t)date; raw[0x19] = (uint8_t)(date >> 8);
    raw[0x1A] = (uint8_t)size; raw[0x1B] = (uint8_t)(size >> 8);
    raw[0x1C] = (uint8_t)(size >> 16); raw[0x1D] = (uint8_t)(size >> 24);
    nl = strlen(name); if (nl > 12) nl = 12;
    memcpy(raw + 0x1E, name, nl);
    pw(d->c, d->dta_seg, d->dta_off, raw, 43);
}

/* host dirent "NAME.EXT" -> raw 11-byte field for match11 */
static void name_str_to_11(const char *s, uint8_t out[11]) {
    const char *dot = strchr(s, '.');
    size_t nl, el;
    int i;
    memset(out, ' ', 11);
    nl = dot ? (size_t)(dot - s) : strlen(s);
    if (nl > 8) nl = 8;
    for (i = 0; i < (int)nl; i++)
        out[i] = (uint8_t)toupper((unsigned char)s[i]);
    if (dot) {
        el = strlen(dot + 1);
        if (el > 3) el = 3;
        for (i = 0; i < (int)el; i++)
            out[8 + i] = (uint8_t)toupper((unsigned char)dot[1 + i]);
    }
}

/* Without directory enumeration, a narrow find-first fallback can probe a
 * literal file name or NAME.??? against only COM, EXE and BAT. This permits
 * COMMAND.COM's external-command lookup, but is not a directory listing or
 * a complete wildcard search. Names, archive bit and zero timestamps are
 * synthesized; other metadata and directories are not discoverable here. */
static int probe_search(dos *d, uint8_t attr, char *name, uint32_t *size,
                        uint8_t *eattr, uint16_t *date, uint16_t *time) {
    static const char *const extensions[] = {"COM", "EXE", "BAT"};
    const char *pattern = d->find.hostpat;
    const char *base = strrchr(pattern, '/');
    const char *dot, *p;
    size_t stem, len;
    int wildcard;
    char path[sizeof d->find.hostpat];
    if (!base) base = pattern; else base++;
    dot = strchr(base, '.');
    len = strlen(pattern);
    if (!*base || !dot || dot == base || (size_t)(dot-base) > 8 ||
        strchr(dot+1, '.') || ((attr & 0x08) && !(attr & 0x10)) || !d->h->fs_open ||
        !d->h->fs_size || !d->h->fs_close) return -1;
    wildcard = strcmp(dot, ".???") == 0;
    if (!wildcard && (!dot[1] || strlen(dot+1) > 3)) return -1;
    stem = (size_t)(dot - pattern);
    for (p = pattern; p < dot; p++)
        if (*p == '*' || *p == '?') return -1;
    if (!wildcard && (strchr(dot, '*') || strchr(dot, '?'))) return -1;
    if (len >= sizeof path || stem + 5 > sizeof path) return -1;
    while (d->find.index < (wildcard ? 3u : 1u)) {
        unsigned which = d->find.index++;
        int handle, close_rc;
        int64_t bytes;
        if (wildcard) {
            memcpy(path, pattern, stem);
            path[stem] = '.';
            memcpy(path + stem + 1, extensions[which], 4);
        } else memcpy(path, pattern, len + 1);
        handle = d->h->fs_open(d->h->ctx, path, 0);
        if (handle < 0) continue;
        bytes = d->h->fs_size(d->h->ctx, handle);
        close_rc = d->h->fs_close(d->h->ctx, handle);
        if (bytes < 0 || (uint64_t)bytes > UINT32_MAX || close_rc != 0) continue;
        base = strrchr(path, '/');
        base = base ? base + 1 : path;
        snprintf(name, 13, "%.12s", base);
        *size = (uint32_t)bytes; *eattr = 0x20; *date = *time = 0;
        return 0;
    }
    return -1;
}

static int find_fetch(dos *d, uint8_t attr, char *name, uint32_t *size,
                      uint8_t *eattr, uint16_t *date, uint16_t *time) {
    if (!d->find.active) return -1;
    if (d->find.kind == 3)
        return probe_search(d, attr, name, size, eattr, date, time);
    if (d->find.kind == 2) {
        for (;;) {
        hal_dirent de;
        int rc = (d->find.index == 0)
                     ? d->h->fs_find_first(d->h->ctx, d->find.hostpat, &de)
                     : d->h->fs_find_next(d->h->ctx, &de);
        d->find.index++;
        if (rc != 0) {
            if (d->find.index != 1) return -1;
            d->find.kind = 3; d->find.index = 0;
            return probe_search(d, attr, name, size, eattr, date, time);
        }
        /* same attribute rules as the FAT branch, then pattern filter */
        if ((de.attr & 0x08) && !(attr & 0x08)) continue;
        if ((de.attr & 0x10) && !(attr & 0x10)) continue;
        if ((attr & 0x08) && !(attr & 0x10) && !(de.attr & 0x08)) continue;
        {
            uint8_t n11[11];
            name_str_to_11(de.name, n11);
            if (!match11(d->find.pat, n11)) continue;
        }
        {
            size_t n = 0;
            while (de.name[n] && de.name[n] != '.' && de.name[n] != ' ') n++;
            if (n > 8) n = 8;
            memcpy(name, de.name, n);
            name[n] = 0;
            if (strchr(de.name, '.')) {
                const char *dot = strchr(de.name, '.');
                size_t el = 0;
                while (dot[1 + el] && dot[1 + el] != ' ') el++;
                if (el > 3) el = 3;
                name[n] = '.';
                memcpy(name + n + 1, dot + 1, el);
                name[n + 1 + el] = 0;
            }
        }
        *size = de.size;
        *eattr = de.attr;                       /* bit4 = dir, bit0 = ro */
        *date = de.date;
        *time = de.time;
        return 0;
        }
    }
    {
        int n = dir_max(d, d->find.dir_cluster);
        while (d->find.index < (uint16_t)n) {
            dent e;
            uint16_t idx = d->find.index++;
            int is_lbl, is_dir;
            if (dir_read(d, d->find.dir_cluster, idx, &e) != 0) return -1;
            if (e.name[0] == 0x00 || e.name[0] == 0xE5) continue;
            is_lbl = (e.attr & 0x08) != 0;
            is_dir = (e.attr & 0x10) != 0;
            if (is_lbl) {
                if (!(attr & 0x08) || (attr & 0x10)) continue;
            } else {
                if (is_dir && !(attr & 0x10)) continue;
                if ((attr & 0x08) && !(attr & 0x10)) continue; /* labels only */
            }
            if (!match11(d->find.pat, e.name)) continue;
            ent_to_str(e.name, name);
            *size = e.size;
            *eattr = e.attr;
            *date = e.date;
            *time = e.time;
            return 0;
        }
        return -1;
    }
}

/* Set up a handle-style search (path with wildcards in the last component).
 * Returns 0 with an entry ready, or -1 (no match). */
static int find_start(dos *d, const char *path, uint8_t attr, int fcb_style) {
    rpath p;
    int di = d->cur_drive == 2 ? 1 : 0;
    if (path_parse(d, path, di, &p) != 0) return -1;
    memset(&d->find, 0, sizeof d->find);
    if (p.drive == 0) {
        if (fat_load_bpb(d) != 0) return -1;
        if (fat_walk_dir(d, &p, &d->find.dir_cluster) != 0) return -1;
        name_to_11(p.fname, d->find.pat);
        d->find.kind = 1;
    } else {
        d->find.kind = 2;
        name_to_11(p.fname, d->find.pat);
        d->find.pat[11] = 0;
        snprintf(d->find.hostpat, sizeof d->find.hostpat, "%s", p.host);
    }
    d->find.drive = (uint8_t)p.drive;
    d->find.active = 1;
    d->find.index = 0;
    {
        char name[13];
        uint32_t size;
        uint8_t ea;
        uint16_t dt, tm;
        if (find_fetch(d, attr, name, &size, &ea, &dt, &tm) != 0) {
            d->find.active = 0;
            return -1;
        }
        put_dta(d, name, size, ea, dt, tm, fcb_style);
        return 0;
    }
}

/* FCB-style search: pattern from the FCB, directory = that drive's cwd. */
static int find_start_fcb(dos *d, const uint8_t *fcb, uint8_t attr, int extended) {
    rpath p;
    int dr = fcb[0];
    int di;
    char cwdpath[84];
    if (dr == 0) di = d->cur_drive == 2 ? 1 : 0;
    else if (dr == 1) di = 0;
    else if (dr == 3) di = 1;
    else return -1;
    snprintf(cwdpath, sizeof cwdpath, "%s", d->cwd[di][0] ? d->cwd[di] : "");
    if (path_parse(d, cwdpath, di, &p) != 0) return -1;
    p.fname[0] = 0;
    memset(&d->find, 0, sizeof d->find);
    if (p.drive == 0) {
        if (fat_load_bpb(d) != 0) return -1;
        if (fat_walk_dir(d, &p, &d->find.dir_cluster) != 0) return -1;
        memcpy(d->find.pat, fcb + 1, 11);
        d->find.pat[11] = 0;
        d->find.kind = 1;
    } else {
        char nm[13];
        d->find.kind = 2;
        memcpy(d->find.pat, fcb + 1, 11);
        d->find.pat[11] = 0;
        ent_to_str(fcb + 1, nm);
        snprintf(d->find.hostpat, sizeof d->find.hostpat, "%s%s%s",
                 p.host, p.host[0] ? "/" : "", nm);
    }
    d->find.drive = (uint8_t)di;
    d->find.fcb_style = (uint8_t)(extended ? 2 : 1);
    d->find.attr = attr;
    d->find.active = 1;
    d->find.index = 0;
    {
        char name[13];
        uint32_t size;
        uint8_t ea;
        uint16_t dt, tm;
        if (find_fetch(d, attr, name, &size, &ea, &dt, &tm) != 0) {
            d->find.active = 0;
            return -1;
        }
        put_dta(d, name, size, ea, dt, tm, d->find.fcb_style);
        return 0;
    }
}

static int find_more(dos *d, uint8_t attr, int fcb_style) {
    char name[13];
    uint32_t size;
    uint8_t ea;
    uint16_t dt, tm;
    if (find_fetch(d, attr, name, &size, &ea, &dt, &tm) != 0) {
        d->find.active = 0;
        return -1;
    }
    put_dta(d, name, size, ea, dt, tm, fcb_style);
    return 0;
}

/* ---------------------------------------------------------- console ---- */

static int con_has(dos *d) { return d->con_extended_pending || bios_key_ready(d->b); }

/* DOS character input returns an extended BIOS key as two bytes: zero then
 * the scan code. Keep the second byte even after the BDA key was popped. */
static int con_pop(dos *d, uint16_t *key) {
    if (d->con_extended_pending) {
        *key = d->con_extended_scan;
        d->con_extended_pending = 0;
        return 0;
    }
    if (bios_key_poll(d->b, key) != 0) return -1;
    if ((*key & 0xff) == 0 && (*key >> 8) != 0) {
        d->con_extended_scan = (uint8_t)(*key >> 8);
        d->con_extended_pending = 1;
    }
    return 0;
}

static void con_echo(dos *d, uint8_t ch) {
    if (ch == '\r') { bios_putc(d->b, '\r'); bios_putc(d->b, '\n'); }
    else bios_putc(d->b, ch);
}

/* -------------------------------------------------------- handles ------- */

/* FAT cluster allocation may include padding beyond a file's logical EOF. */
static uint32_t file_read_count(uint32_t pos, uint32_t size, uint32_t want) {
    if (pos >= size) return 0;
    return want < size - pos ? want : size - pos;
}

static int open_to_handle(dos *d, x86 *c, const openres *r, const char *path,
                          int mode) {
    int i = sft_alloc(d), slot, k;
    if (i < 0) return -2;
    memset(&d->sft[i], 0, sizeof d->sft[i]);
    d->sft[i].ref = 1;
    d->sft[i].kind = (uint8_t)r->kind;
    d->sft[i].mode = (uint8_t)(r->ro ? 0 : mode);
    d->sft[i].host = r->host;
    d->sft[i].size = r->size;
    d->sft[i].cluster = r->cluster;
    d->sft[i].dir_cluster = r->dir_cluster;
    d->sft[i].dir_index = r->dir_index;
    memcpy(d->sft[i].name11, r->name11, 11);
    snprintf(d->sft[i].path, sizeof d->sft[i].path, "%s", path);
    d->sft[i].owner = d->cur_psp;
    /* find a free JFT slot in the current PSP */
    slot = -1;
    for (k = 0; k < 20; k++)
        if (pr8(c, d->cur_psp, (uint16_t)(0x18 + k)) == 0xFF) { slot = k; break; }
    if (slot < 0) {
        sft_release(d, i);
        return -3;
    }
    pw(c, d->cur_psp, (uint16_t)(0x18 + slot), &i, 1);
    sft_sync(d);
    c->r[R_AX] = (uint16_t)slot;
    return 0;
}

/* 0 ok (AX=count), 1 = would block (already recorded), -1 = error set */
static int handle_read(dos *d, x86 *c, int jfn, uint16_t dst_seg,
                      uint16_t dst_off, uint16_t want) {
    int i = jft_index(d, (uint16_t)jfn);
    struct sft *s;
    if (i < 0) { set_err(d, c, ERR_BADHND); return -1; }
    s = &d->sft[i];
    switch (s->kind) {
    case SFT_AUX:
        c->r[R_AX] = 0;
        return 0;
    case SFT_CON:
        if (!d->line_active) {
            d->line_active = 2;
            d->line_pos = 0;
            d->line_want = want;
            d->line_seg = dst_seg;
            d->line_off = dst_off;
        }
        for (;;) {
            uint16_t key;
            uint8_t ch;
            if (!con_has(d)) return block_here(c);
            if (con_pop(d, &key) != 0) continue;
            ch = (uint8_t)key;
            if (ch == 0) { d->con_extended_pending = 0; continue; } /* extended key */
            if (ch == '\r') {
                pw(c, d->line_seg, d->line_off, d->line_buf, d->line_pos);
                c->r[R_AX] = d->line_pos;
                con_echo(d, '\r');
                d->line_active = 0;
                return 0;
            }
            if (d->line_pos < d->line_want) {
                d->line_buf[d->line_pos++] = ch;
                con_echo(d, ch);
                if (d->line_pos == d->line_want) {
                    pw(c, d->line_seg, d->line_off, d->line_buf, d->line_pos);
                    c->r[R_AX] = d->line_pos;
                    d->line_active = 0;
                    return 0;
                }
            }
        }
    case SFT_HOST: {
        int32_t n;
        d->h->fs_seek(d->h->ctx, s->host, (int64_t)s->pos, 0);
        n = d->h->fs_read(d->h->ctx, s->host,
                          &c->mem[((uint32_t)dst_seg << 4) + dst_off], want);
        if (n < 0) { set_err(d, c, ERR_BADHND); return -1; }
        s->pos += (uint32_t)n;
        sft_sync(d);
        c->r[R_AX] = (uint16_t)n;
        return 0;
    }
    case SFT_FAT: {
        uint32_t count = file_read_count(s->pos, s->size, want);
        int n = fat_read(d, s->cluster, s->pos,
                         &c->mem[((uint32_t)dst_seg << 4) + dst_off], count);
        if (n < 0) { set_err(d, c, ERR_ACCESS); return -1; }
        s->pos += (uint32_t)n;
        sft_sync(d);
        c->r[R_AX] = (uint16_t)n;
        return 0;
    }
    default:
        set_err(d, c, ERR_BADHND);
        return -1;
    }
}

static int handle_write(dos *d, x86 *c, int jfn, uint16_t src_seg,
                       uint16_t src_off, uint16_t n) {
    int i = jft_index(d, (uint16_t)jfn);
    struct sft *s;
    const uint8_t *src;
    if (i < 0) { set_err(d, c, ERR_BADHND); return -1; }
    s = &d->sft[i];
    src = &c->mem[((uint32_t)src_seg << 4) + src_off];
    switch (s->kind) {
    case SFT_AUX:
    case SFT_PRN:
        c->r[R_AX] = n;
        return 0;
    case SFT_CON: {
        uint16_t k;
        for (k = 0; k < n; k++) bios_putc(d->b, src[k]);
        c->r[R_AX] = n;
        return 0;
    }
    case SFT_HOST: {
        int32_t w;
        if (s->mode == 0) { set_err(d, c, ERR_ACCESS); return -1; }
        d->h->fs_seek(d->h->ctx, s->host, (int64_t)s->pos, 0);
        w = d->h->fs_write(d->h->ctx, s->host, src, n);
        if (w < 0) { set_err(d, c, ERR_ACCESS); return -1; }
        s->pos += (uint32_t)w;
        if (s->pos > s->size) s->size = s->pos;
        sft_sync(d);
        if (w != n) { c->r[R_AX] = (uint16_t)w; ret_flags(c, (uint16_t)(c->flags | F_CF)); return -1; }
        c->r[R_AX] = n;
        return 0;
    }
    case SFT_FAT: {
        int w;
        uint32_t newsz = s->size;
        if (s->mode == 0) { set_err(d, c, ERR_ACCESS); return -1; }
        w = fat_write(d, &s->cluster, s->pos, src, n, &newsz);
        if (w < 0) { set_err(d, c, ERR_ACCESS); return -1; }
        s->pos += (uint32_t)w;
        if (newsz > s->size) s->size = newsz;
        fat_sync_entry(d, s);
        sft_sync(d);
        if (w != n) { c->r[R_AX] = (uint16_t)w; ret_flags(c, (uint16_t)(c->flags | F_CF)); return -1; }
        c->r[R_AX] = n;
        return 0;
    }
    default:
        set_err(d, c, ERR_BADHND);
        return -1;
    }
}

/* ------------------------------------------------------------ FCB ------ */

static struct fcbopen *fcb_slot(dos *d, uint16_t seg, uint16_t off, int alloc) {
    int i;
    for (i = 0; i < 8; i++)
        if (d->fcb[i].used && d->fcb[i].fcb_seg == seg && d->fcb[i].fcb_off == off)
            return &d->fcb[i];
    if (!alloc) return NULL;
    for (i = 0; i < 8; i++)
        if (!d->fcb[i].used) { memset(&d->fcb[i], 0, sizeof d->fcb[i]); return &d->fcb[i]; }
    return NULL;
}

static void fcb_clear(dos *d, struct fcbopen *f) { memset(f, 0, sizeof *f); }

/* rpath for an FCB (cwd of its drive + exact/wild name). */
static int fcb_rpath(dos *d, const uint8_t *fcb, rpath *p) {
    int dr = fcb[0];
    int di;
    char cwdpath[84];
    if (dr == 0) di = d->cur_drive == 2 ? 1 : 0;
    else if (dr == 1) di = 0;
    else if (dr == 3) di = 1;
    else return -1;
    snprintf(cwdpath, sizeof cwdpath, "%s", d->cwd[di]);
    if (path_parse(d, cwdpath, di, p) != 0) return -1;
    p->fname[0] = 0;
    ent_to_str(fcb + 1, p->fname);      /* may contain '?' */
    return 0;
}

static uint32_t fcb_pos(x86 *c, uint16_t seg, uint16_t off) {
    uint16_t recsize = pr16(c, seg, (uint16_t)(off + 0x0E));
    uint16_t block = pr16(c, seg, (uint16_t)(off + 0x0C));
    uint8_t rec = pr8(c, seg, (uint16_t)(off + 0x20));
    if (recsize == 0) recsize = 128;
    return (uint32_t)(((block << 7) | rec) * recsize);
}

static void fcb_set_record(x86 *c, uint16_t seg, uint16_t off, uint32_t record) {
    pw16(c, seg, (uint16_t)(off + 0x0C), (uint16_t)(record >> 7));
    pw(c, seg, (uint16_t)(off + 0x20), &(uint8_t){ (uint8_t)(record & 0x7F) }, 1);
}

static uint32_t fcb_random(x86 *c, uint16_t seg, uint16_t off) {
    uint32_t r = pr16(c, seg, (uint16_t)(off + 0x21));
    r |= (uint32_t)pr16(c, seg, (uint16_t)(off + 0x23)) << 16;
    return r;
}
static void fcb_set_random(x86 *c, uint16_t seg, uint16_t off, uint32_t v) {
    pw16(c, seg, (uint16_t)(off + 0x21), (uint16_t)v);
    pw16(c, seg, (uint16_t)(off + 0x23), (uint16_t)(v >> 16));
}

static void fcb_fill_file_fields(dos *d, x86 *c, uint16_t seg, uint16_t off,
                                 uint32_t size, uint16_t date, uint16_t time) {
    pw(c, seg, (uint16_t)(off + 0x10), &size, 4);
    pw16(c, seg, (uint16_t)(off + 0x14), date);
    pw16(c, seg, (uint16_t)(off + 0x16), time);
}

/* FCB read/write record helper (uses the DTA as the buffer). */
static int fcb_rw(dos *d, x86 *c, struct fcbopen *f, int write, uint32_t pos,
                  uint16_t recsize, uint8_t *al_out) {
    uint32_t dst = ((uint32_t)d->dta_seg << 4) + d->dta_off;
    if (f->kind == SFT_HOST) {
        if (write) {
            int32_t w;
            if (f->mode == 0) { *al_out = 2; return -1; }
            d->h->fs_seek(d->h->ctx, f->host, (int64_t)pos, 0);
            w = d->h->fs_write(d->h->ctx, f->host, &c->mem[dst], recsize);
            if (w < 0) { *al_out = 2; return -1; }
            if ((uint32_t)w > f->size) f->size = (uint32_t)w;
            *al_out = (uint8_t)(w == recsize ? 0 : 2);
            return w;
        } else {
            int32_t n;
            d->h->fs_seek(d->h->ctx, f->host, (int64_t)pos, 0);
            n = d->h->fs_read(d->h->ctx, f->host, &c->mem[dst], recsize);
            if (n < 0) { *al_out = 2; return -1; }
            *al_out = (n == 0) ? 1 : (n == recsize ? 0 : 1);
            return (int)n;
        }
    }
    if (write) {
        uint32_t newsz = f->size;
        int w;
        if (f->mode == 0) { *al_out = 2; return -1; }
        w = fat_write(d, &f->cluster, pos, &c->mem[dst], recsize, &newsz);
        if (w < 0) { *al_out = 2; return -1; }
        if (newsz > f->size) f->size = newsz;
        *al_out = (w == recsize) ? 0 : 2;
        return w;
    } else {
        uint32_t count = file_read_count(pos, f->size, recsize);
        int n = fat_read(d, f->cluster, pos, &c->mem[dst], count);
        if (n < 0) { *al_out = 2; return -1; }
        *al_out = (n == 0) ? 1 : (n == recsize ? 0 : 1);
        return n;
    }
}

static void fcb_sync(dos *d, struct fcbopen *f) {
    if (f->kind != SFT_FAT) return;
    {
        dent e;
        if (dir_read(d, f->dir_cluster, f->dir_index, &e) != 0) return;
        e.size = f->size;
        e.cluster = f->cluster;
        e.date = dos_date(d->b);
        e.time = dos_time(d->b);
        dir_write(d, f->dir_cluster, f->dir_index, &e);
    }
}

/* ------------------------------------------------------ file images ---- */

typedef struct {
    int kind;              /* SFT_HOST / SFT_FAT */
    uint16_t host, cluster;
    uint32_t pos, size;
} xfile;

static int xf_open(dos *d, const char *path, xfile *f) {
    openres r;
    int rc = file_open(d, path, 0, 0, 0, &r);
    if (rc != 0) return -1;
    f->kind = r.kind;
    f->host = r.host;
    f->cluster = r.cluster;
    f->pos = 0;
    f->size = r.size;
    return 0;
}
static void xf_close(dos *d, xfile *f) {
    if (f->kind == SFT_HOST && f->host) d->h->fs_close(d->h->ctx, f->host);
}
static int xf_read(dos *d, xfile *f, void *dst, uint32_t n) {
    if (f->kind == SFT_HOST) {
        int32_t r;
        d->h->fs_seek(d->h->ctx, f->host, (int64_t)f->pos, 0);
        r = d->h->fs_read(d->h->ctx, f->host, dst, (int32_t)n);
        if (r < 0) return -1;
        f->pos += (uint32_t)r;
        return (int)r;
    }
    {
        uint32_t count = file_read_count(f->pos, f->size, n);
        int r = fat_read(d, f->cluster, f->pos, (uint8_t *)dst, count);
        if (r < 0) return -1;
        f->pos += (uint32_t)r;
        return r;
    }
}
static int xf_seek(dos *d, xfile *f, uint32_t off) {
    (void)d;
    f->pos = off;
    return 0;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

/* ------------------------------------------------------------- EXEC ---- */

static void mcb_set_name(dos *d, uint16_t mcb, const char *path) {
    const char *base = strrchr(path, '\\');
    uint32_t p = (uint32_t)mcb * 16 + 8;
    int i;
    base = base ? base + 1 : path;
    for (i = 0; i < 8 && base[i] && base[i] != '.'; i++)
        x86_write8(d->c, p + i, (uint8_t)toupper((unsigned char)base[i]));
    if (i < 8) x86_write8(d->c, p + i, 0);
}

/* Use a path-aware COMMAND.COM prompt even without AUTOEXEC.BAT. */
static const char default_env_bytes[] =
    "PATH=A:\\;C:\\\0COMSPEC=C:\\COMMAND.COM\0PROMPT=$P$G\0";

/* Returns env segment (0 on failure). */
static uint16_t make_env(dos *d, x86 *c, uint16_t child_psp, uint16_t parent_psp,
                         const char *path) {
    uint8_t buf[440];
    rpath parsed;
    uint32_t n = 0;
    uint16_t eseg = 0;
    uint16_t envparas;
    /* inherit only from a real parent PSP; the initial load (parent 0)
     * and a program re-execing itself get the default environment */
    uint16_t envpsp = (parent_psp == 0 || parent_psp == child_psp)
                          ? 0
                          : pr16(c, parent_psp, 0x2C);
    if (envpsp) {                              /* inherit parent environment */
        uint32_t i;
        int term = 0;
        for (i = 0; i < 296; i++) {
            uint8_t b = pr8(c, (uint16_t)(envpsp + (i >> 4)), (uint16_t)(i & 15));
            buf[n++] = b;
            if (b == 0 && n >= 2 && buf[n - 2] == 0) { term = 1; break; }
        }
        if (!term) { n = 0; envpsp = 0; }       /* malformed -> default below */
    }
    if (!n) {
        n = (uint32_t)sizeof default_env_bytes;
        memcpy(buf, default_env_bytes, n);
    }
    /* DOS 3+ follows the double NUL with a word count and the full path
     * of this executable. Runtimes and loaders use it to find companions. */
    if (path_parse(d, path, d->cur_drive == 2 ? 1 : 0, &parsed) != 0)
        return 0;
    if (n + 2 + 3 + strlen(parsed.host) + 1 > sizeof buf) return 0;
    buf[n++] = 1; buf[n++] = 0;
    buf[n++] = parsed.drive == 0 ? 'A' : 'C';
    buf[n++] = ':'; buf[n++] = '\\';
    {
        const char *p = parsed.host;
        while (*p) {
            unsigned char ch = (unsigned char)*p++;
            buf[n++] = ch == '/' ? '\\' : (uint8_t)toupper(ch);
        }
    }
    buf[n++] = 0;
    envparas = (uint16_t)((n + 15) / 16);
    if (envparas == 0) envparas = 1;
    if (arena_alloc(d, envparas, &eseg) != 0) return 0;
    /* env MCB is owned by the child PSP (dos/exec.asm behavior) */
    {
        uint16_t m;
        if (mcb_of_block(d, eseg, &m) == 0)
            mcb_set(d, m, x86_read8(d->c, (uint32_t)m * 16), child_psp,
                    mcb_size(d, m));
    }
    {
        uint32_t i;
        for (i = 0; i < n; i++)
            pw(c, (uint16_t)(eseg + (i >> 4)), (uint16_t)(i & 15), &buf[i], 1);
    }
    return eseg;
}

static void free_env(dos *d, x86 *c, uint16_t child_psp) {
    uint16_t e = pr16(c, child_psp, 0x2C);
    uint16_t m;
    if (!e || e == child_psp) return;
    if (mcb_of_block(d, e, &m) != 0) return;
    if (mcb_owner(d, m) != child_psp) return;
    mcb_set(d, m, x86_read8(c, (uint32_t)m * 16), 0, mcb_size(d, m));
    coalesce(d, m);
}

/* Room for up to 296 bytes of inherited variables, a canonical executable
 * path, the DOS trailer and the environment MCB. */
#define ENV_RESERVE 32

/* Set an allocated block's owner to its program (EXEC semantics). */
static void reown(dos *d, uint16_t psp) {
    uint16_t m;
    if (mcb_of_block(d, psp, &m) == 0)
        mcb_set(d, m, x86_read8(d->c, (uint32_t)m * 16), psp,
                mcb_size(d, m));
}

/* Build the parent frame values + consume both frames on success.
 * Returns 0 and fills *ff; -1 = allocation/format error (frames intact). */
static int exec_alloc_and_load(dos *d, x86 *c, const char *path,
                              const char *cmdtail, uint16_t parent_psp,
                              uint16_t *out_psp, uint16_t *out_ip,
                              uint16_t *out_cs, uint16_t *out_ss,
                              uint16_t *out_sp) {
    xfile f;
    uint8_t hdr[32];
    int is_exe = 0;
    uint32_t file_size;
    uint16_t psp = 0, env = 0;
    uint16_t image_paras = 0, req;
    uint16_t image_seg = 0;
    uint16_t ent_ip = 0x100, ent_cs = 0, ent_ss = 0, ent_sp = 0xFFFE;

    if (xf_open(d, path, &f) != 0) return ERR_NOFILE;
    file_size = f.size;
    if (xf_read(d, &f, hdr, 2) != 2) { xf_close(d, &f); return 11; }
    if (hdr[0] == 'M' && hdr[1] == 'Z') is_exe = 1;
    else if (hdr[0] == 'Z' && hdr[1] == 'M') is_exe = 1;

    if (!is_exe) {                              /* .COM: largest block */
        uint16_t largest, sp;
        uint32_t need = file_size + 0x100;
        uint32_t blkbytes;
        if (arena_largest(d, &largest) != 0) { xf_close(d, &f); return 8; }
        if (largest <= ENV_RESERVE) { xf_close(d, &f); return 8; }
        largest = (uint16_t)(largest - ENV_RESERVE); /* room for env + MCB */
        blkbytes = (uint32_t)largest * 16;
        if (blkbytes < need || need > 0x10000) { xf_close(d, &f); return 8; }
        if (arena_alloc(d, largest, &psp) != 0) { xf_close(d, &f); return 8; }
        reown(d, psp);
        image_seg = psp;
        {
            uint32_t rb = blkbytes >= 0x10000 ? 0x10000 : blkbytes;
            sp = (uint16_t)(rb - 0x100 + 0xFE);  /* = rb-2 (see dos/exec.asm) */
        }
        xf_seek(d, &f, 0);
        {
            uint8_t *dst = &c->mem[((uint32_t)psp << 4) + 0x100];
            int r = xf_read(d, &f, dst, file_size);
            if (r < 0 || (uint32_t)r != file_size) {
                xf_close(d, &f);
                arena_free(d, psp);
                return 11;
            }
        }
        ent_ip = 0x100;
        ent_cs = psp;
        ent_ss = psp;
        ent_sp = sp;
        /* word at SS:SP = 0 so RET lands on PSP:0000 (INT 20h) */
        pw16(c, psp, sp, 0);
    } else {                                    /* MZ executable */
        uint16_t pages, rle_count, par_dir, minb, maxb;
        uint16_t hdr_ss, hdr_sp, hdr_ip, hdr_cs, rle_off;
        uint32_t disk_bytes, load_bytes;
        uint16_t largest;
        int load_high_flag;

        xf_seek(d, &f, 0);                    /* re-read header from 0 */
        if (xf_read(d, &f, hdr, 32) != 32) { xf_close(d, &f); return 11; }
        pages = rd16(hdr + 4);
        rle_count = rd16(hdr + 6);
        par_dir = rd16(hdr + 8);
        minb = rd16(hdr + 0x0A);
        maxb = rd16(hdr + 0x0C);
        hdr_ss = rd16(hdr + 0x0E);
        hdr_sp = rd16(hdr + 0x10);
        hdr_ip = rd16(hdr + 0x14);
        hdr_cs = rd16(hdr + 0x16);
        rle_off = rd16(hdr + 0x18);
        if (pages == 0 || par_dir == 0 || (uint32_t)par_dir * 16 >= file_size) {
            xf_close(d, &f);
            return 11;
        }
        image_paras = (uint16_t)(pages * 32 - par_dir);
        disk_bytes = file_size - (uint32_t)par_dir * 16;
        load_bytes = disk_bytes;
        if (load_bytes > (uint32_t)image_paras * 16)
            load_bytes = (uint32_t)image_paras * 16;

        if (arena_largest(d, &largest) != 0) { xf_close(d, &f); return 8; }
        load_high_flag = (maxb == 0);
        if (load_high_flag) {
            req = (uint16_t)(image_paras + 0x10);
        } else {
            /* 32-bit: maxb=0xFFFF ("as much as possible") must not wrap */
            uint32_t need_min = (uint32_t)image_paras + 0x10 + minb;
            uint32_t need_max = (uint32_t)image_paras + 0x10 + maxb;
            if (largest < need_min) { xf_close(d, &f); return 8; }
            req = (largest >= need_max) ? (uint16_t)need_max : largest;
        }
        if (largest > ENV_RESERVE)
            req = (uint16_t)(req > largest - ENV_RESERVE
                                 ? largest - ENV_RESERVE
                                 : req);
        if (arena_alloc(d, req, &psp) != 0) { xf_close(d, &f); return 8; }
        reown(d, psp);
        {
            uint16_t m;
            uint16_t sz;
            if (mcb_of_block(d, psp, &m) != 0) { xf_close(d, &f); return 8; }
            sz = mcb_size(d, m);
            image_seg = load_high_flag ? (uint16_t)(psp + sz - image_paras)
                                       : (uint16_t)(psp + 0x10);
        }
        /* zero the image (BSS included), then load the resident part */
        {
            uint32_t i, n = (uint32_t)image_paras * 16;
            uint32_t base = (uint32_t)image_seg << 4;
            for (i = 0; i < n && base + i < X86_MEM_SIZE; i++)
                c->mem[base + i] = 0;
        }
        xf_seek(d, &f, (uint32_t)par_dir * 16);
        if (load_bytes) {
            uint8_t *dst = &c->mem[(uint32_t)image_seg << 4];
            int r = xf_read(d, &f, dst, load_bytes);
            if (r < 0 || (uint32_t)r != load_bytes) {
                xf_close(d, &f);
                arena_free(d, psp);
                return 11;
            }
        }
        /* relocations */
        if (rle_count) {
            uint16_t k;
            xf_seek(d, &f, rle_off);
            for (k = 0; k < rle_count; k++) {
                uint8_t re[4];
                uint16_t roff, rseg;
                uint32_t addr;
                if (xf_read(d, &f, re, 4) != 4) break;
                roff = rd16(re);
                rseg = rd16(re + 2);
                addr = (((uint32_t)image_seg + rseg) << 4) + roff;
                if (addr + 1 < X86_MEM_SIZE) {
                    uint16_t v = x86_read16(c, addr);
                    x86_write16(c, addr, (uint16_t)(v + image_seg));
                }
            }
        }
        ent_ip = hdr_ip;
        ent_cs = (uint16_t)(image_seg + hdr_cs);
        ent_ss = (uint16_t)(image_seg + hdr_ss);
        ent_sp = hdr_sp;
        (void)ent_sp;
    }
    xf_close(d, &f);

    /* environment (owned by child PSP) */
    if (!parent_psp) parent_psp = psp;          /* initial load: self */
    env = make_env(d, c, psp, parent_psp, path);
    if (!env) { if (psp) arena_free(d, psp); return 8; }

    /* PSP */
    {
        uint16_t m;
        uint16_t endseg = psp;
        if (mcb_of_block(d, psp, &m) == 0)
            endseg = (uint16_t)(psp + mcb_size(d, m));
        mcb_set_name(d, (uint16_t)(psp - 1), path);
        build_psp(d, c, psp, parent_psp, cmdtail, env, endseg);
        /* inherit parent's JFT handles with refcounts */
        if (parent_psp != psp) {
            int k;
            for (k = 0; k < 20; k++) {
                uint8_t idx = pr8(c, parent_psp, (uint16_t)(0x18 + k));
                pw(c, psp, (uint16_t)(0x18 + k), &idx, 1);
                if (idx != 0xFF && idx < DOS_SFT_ENTRIES &&
                    d->sft[idx].kind != SFT_FREE)
                    d->sft[idx].ref++;
            }
        }
    }
    sft_sync(d);
    *out_psp = psp;
    *out_ip = ent_ip;
    *out_cs = ent_cs;
    *out_ss = ent_ss;
    *out_sp = ent_sp;
    (void)image_seg;
    return 0;
}

/* EXEC 4Bh (AL=0). On success the parent frames are consumed and the child
 * context is installed; the stub's IRET then starts the child. */
static int do_exec(dos *d, x86 *c, const char *path, const char *cmdtail) {
    uint16_t psp, ip, cs, ss, sp;
    int rc = exec_alloc_and_load(d, c, path, cmdtail, d->cur_psp,
                                 &psp, &ip, &cs, &ss, &sp);
    struct execframe *f;
    uint16_t pip, pcs, pflags;
    int k;

    if (rc != 0) return rc;                    /* frames untouched */

    /* The hook intercepts E4 without pushing, so the only frame is the
     * caller's INT 21h: [SP]=IP, [SP+2]=CS, [SP+4]=flags.  The stub's
     * IRET (CF at E00E) delivers whatever frame we leave on the stack. */
    pip  = x86_read16_seg(c, S_SS, c->r[R_SP]);
    pcs  = x86_read16_seg(c, S_SS, (uint16_t)(c->r[R_SP] + 2));
    pflags = x86_read16_seg(c, S_SS, (uint16_t)(c->r[R_SP] + 4));
    c->r[R_SP] = (uint16_t)(c->r[R_SP] + 6);  /* consume it */

    if (d->depth >= 16) { /* should not happen (alloc would have failed) */ }
    f = &d->frame[d->depth];
    f->ip = pip;
    f->cs = pcs;
    f->flags = (uint16_t)((pflags & ~F_CF) | F_IF);  /* exec succeeded */
    f->ss = c->seg[S_SS];
    f->sp = c->r[R_SP];
    f->ax = c->r[R_AX]; f->bx = c->r[R_BX]; f->cx = c->r[R_CX];
    f->dx = c->r[R_DX]; f->si = c->r[R_SI]; f->di = c->r[R_DI];
    f->bp = c->r[R_BP]; f->ds = c->seg[S_DS]; f->es = c->seg[S_ES];
    f->psp = d->cur_psp;
    f->used = 1;
    d->depth++;

    /* child registers */
    for (k = 0; k < 8; k++) c->r[k] = 0;
    c->seg[S_DS] = psp;
    c->seg[S_ES] = psp;
    d->cur_psp = psp;
    d->resident = 0;
    d->line_active = 0;
    d->find.active = 0;
    d->dta_seg = psp;
    d->dta_off = 0x80;

    /* child entry frame so the stub's IRET starts the program */
    {
        uint16_t fsp = (uint16_t)(sp - 6);
        c->seg[S_SS] = ss;
        x86_write16_seg(c, S_SS, fsp, ip);
        x86_write16_seg(c, S_SS, (uint16_t)(fsp + 2), cs);
        x86_write16_seg(c, S_SS, (uint16_t)(fsp + 4),
                        (uint16_t)((pflags & (uint16_t)~(F_CF | F_TF)) | F_IF));
        c->r[R_SP] = fsp;
    }
    return 0;
}

/* EXEC 4B03h: ES:BX points to load segment and relocation factor. */
static int do_overlay(dos *d, x86 *c, const char *path) {
    xfile f;
    uint8_t hdr[32];
    uint16_t load_seg = x86_read16_seg(c, S_ES, c->r[R_BX]);
    uint16_t reloc = x86_read16_seg(c, S_ES, (uint16_t)(c->r[R_BX] + 2));
    uint32_t file_size;
    if (xf_open(d, path, &f) != 0) return ERR_NOFILE;
    file_size = f.size;
    if (xf_read(d, &f, hdr, 2) != 2) { xf_close(d, &f); return 11; }
    if ((hdr[0] == 'M' && hdr[1] == 'Z') || (hdr[0] == 'Z' && hdr[1] == 'M')) {
        uint16_t pages, rle_count, par_dir, rle_off;
        uint32_t load_bytes;
        xf_seek(d, &f, 0);                    /* re-read header from 0 */
        if (xf_read(d, &f, hdr, 32) != 32) { xf_close(d, &f); return 11; }
        pages = rd16(hdr + 4);
        rle_count = rd16(hdr + 6);
        par_dir = rd16(hdr + 8);
        rle_off = rd16(hdr + 0x18);
        (void)pages;
        if ((uint32_t)par_dir * 16 >= file_size) { xf_close(d, &f); return 11; }
        load_bytes = file_size - (uint32_t)par_dir * 16;
        xf_seek(d, &f, (uint32_t)par_dir * 16);
        {
            uint8_t *dst = &c->mem[(uint32_t)load_seg << 4];
            uint32_t room = X86_MEM_SIZE - ((uint32_t)load_seg << 4);
            if (load_bytes > room) load_bytes = room;
            if (xf_read(d, &f, dst, load_bytes) < 0) { xf_close(d, &f); return 11; }
        }
        if (rle_count) {
            uint16_t k;
            xf_seek(d, &f, rle_off);
            for (k = 0; k < rle_count; k++) {
                uint8_t re[4];
                uint32_t addr;
                if (xf_read(d, &f, re, 4) != 4) break;
                addr = (((uint32_t)load_seg + rd16(re + 2)) << 4) + rd16(re);
                if (addr + 1 < X86_MEM_SIZE) {
                    uint16_t v = x86_read16(c, addr);
                    x86_write16(c, addr, (uint16_t)(v + reloc));
                }
            }
        }
    } else {
        xf_seek(d, &f, 0);
        {
            uint8_t *dst = &c->mem[(uint32_t)load_seg << 4];
            uint32_t room = X86_MEM_SIZE - ((uint32_t)load_seg << 4);
            uint32_t n = file_size < room ? file_size : room;
            if (xf_read(d, &f, dst, n) < 0) { xf_close(d, &f); return 11; }
        }
    }
    xf_close(d, &f);
    return 0;
}

/* ---------------------------------------------------------- terminate -- */

static void do_exit(dos *d, x86 *c, uint8_t code) {
    int k;
    d->last_exit = code;
    d->line_active = 0;
    d->find.active = 0;

    /* close the exiting program's handles */
    for (k = 0; k < 20; k++) {
        uint8_t idx = pr8(c, d->cur_psp, (uint16_t)(0x18 + k));
        uint8_t ff = 0xFF;
        if (idx != 0xFF && idx < DOS_SFT_ENTRIES) sft_release(d, idx);
        pw(c, d->cur_psp, (uint16_t)(0x18 + k), &ff, 1);
    }
    /* close its FCBs */
    for (k = 0; k < 8; k++)
        if (d->fcb[k].used && d->fcb[k].owner == d->cur_psp) {
            if (d->fcb[k].kind == SFT_HOST && d->fcb[k].host)
                d->h->fs_close(d->h->ctx, d->fcb[k].host);
            fcb_clear(d, &d->fcb[k]);
        }
    sft_sync(d);

    if (d->resident) {
        d->resident = 0;                        /* TSR: keep block + env */
    } else {
        free_env(d, c, d->cur_psp);
        arena_free(d, d->cur_psp);
    }

    if (d->depth == 0) {
        d->exited = 1;
        c->halted = 1;
        c->stop_reason = X86_STOP_EXIT;
        return;
    }
    {
        struct execframe *f = &d->frame[--d->depth];
        c->r[R_SP] = (uint16_t)(c->r[R_SP] + 6);  /* consume child's frame */
        c->r[R_AX] = f->ax; c->r[R_BX] = f->bx; c->r[R_CX] = f->cx;
        c->r[R_DX] = f->dx; c->r[R_SI] = f->si; c->r[R_DI] = f->di;
        c->r[R_BP] = f->bp;
        c->seg[S_DS] = f->ds;
        c->seg[S_ES] = f->es;
        c->seg[S_SS] = f->ss;
        /* IP/CS/flags stay untouched: control returns to the E4 stub and
         * its IRET pops the rebuilt parent frame (f->ip/cs/flags). */
        /* rebuild the return frame for the stub's IRET */
        {
            uint16_t fsp = (uint16_t)(f->sp - 6);
            x86_write16_seg(c, S_SS, fsp, f->ip);
            x86_write16_seg(c, S_SS, (uint16_t)(fsp + 2), f->cs);
            x86_write16_seg(c, S_SS, (uint16_t)(fsp + 4), f->flags);
            c->r[R_SP] = fsp;
        }
        d->cur_psp = f->psp;
        d->dta_seg = f->psp;
        d->dta_off = 0x80;
    }
}

/* ------------------------------------------------------------ helpers -- */

static void fat_info(dos *d, x86 *c, int drive_idx) {
    uint8_t *dst = &c->mem[((uint32_t)ROSETTA_DOS_SEG << 4) + DOSD_FATCACHE];
    if (drive_idx == 0) {
        int i;
        if (fat_load_bpb(d) != 0) { set_err(d, c, ERR_BADDRV); return; }
        if (d->h->storage_read(d->h->ctx, d->fat_sec[0], 1, dst) != 0) {
            set_err(d, c, ERR_BADDRV);
            return;
        }
        c->r[R_AX] = (uint16_t)(d->spc | ((uint16_t)d->media << 8));
        c->r[R_CX] = 512;
        c->r[R_DX] = d->nclusters;
        c->seg[S_DS] = ROSETTA_DOS_SEG;
        c->r[R_BX] = DOSD_FATCACHE;   /* DS:BX -> FAT; FAT[0] = media (BL) */
        (void)i;
        return;
    }
    {
        int i;
        for (i = 0; i < 512; i++) dst[i] = 0;
        c->r[R_AX] = 0x01F8;          /* 1 sector/cluster, media F8 */
        c->r[R_CX] = 512;
        c->r[R_DX] = 32767;           /* synthetic: host namespace */
        c->seg[S_DS] = ROSETTA_DOS_SEG;
        c->r[R_BX] = DOSD_FATCACHE;
    }
}


/* ---------------------------------------------------------- INT 21h ---- */

/* seg is a segment VALUE (like pw/pr8), not a register index. */
static void read_gstr(x86 *c, int seg, uint16_t off, char *out, uint32_t max) {
    uint32_t p = ((uint32_t)(uint16_t)seg << 4) + off, n = 0;
    while (n + 1 < max && x86_read8(c, p + n) != 0) n++;
    memcpy(out, &c->mem[p], n);          /* phys window is contiguous */
    out[n] = 0;
}

static int int21(dos *d, x86 *c) {
    uint8_t ah = (uint8_t)(c->r[R_AX] >> 8);
    uint8_t al = (uint8_t)c->r[R_AX];
    uint16_t dx = c->r[R_DX], bx = c->r[R_BX];

    if (getenv("ROSETTA_I21DBG") && ah != 0x0a) {
        static int n;
        if (n < 4000) {
            n++;
            fprintf(stderr, "i21 AH=%02x AX=%04x BX=%04x CX=%04x DX=%04x DS=%04x ES=%04x SI=%04x SP=%04x at %04x:%04x\n",
                    (unsigned)(c->r[R_AX] >> 8), (unsigned)c->r[R_AX],
                    (unsigned)c->r[R_BX], (unsigned)c->r[R_CX],
                    (unsigned)c->r[R_DX], (unsigned)c->seg[S_DS],
                    (unsigned)c->seg[S_ES], (unsigned)c->r[R_SI],
                    (unsigned)c->r[R_SP],
                    (unsigned)c->seg[S_CS], (unsigned)c->ip);
            fprintf(stderr, "   caller %04x:%04x\n",
                    x86_read16_seg(c, S_SS, (uint16_t)(c->r[R_SP] + 2)),
                    x86_read16_seg(c, S_SS, c->r[R_SP]));
        }
    }

redo:
    switch (ah) {
    /* --- console --- */
    case 0x00: do_exit(d, c, 0); return DOS_OK;
    case 0x01: {
        uint16_t key;
        if (!con_has(d)) return block_here(c);
        if (con_pop(d, &key) != 0) goto redo;
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (uint8_t)key);
        if ((uint8_t)key >= 0x20 || (uint8_t)key == '\r' || (uint8_t)key == 0x08)
            con_echo(d, (uint8_t)key);
        return DOS_OK;
    }
    case 0x02:
        bios_putc(d->b, (uint8_t)dx);
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (dx & 0xFF));
        return DOS_OK;
    case 0x06:
        if ((dx & 0xFF) == 0xFF) {
            uint16_t key;
            if (con_pop(d, &key) != 0) {
                key = 0;
                ret_flags(c, (uint16_t)(c->flags | F_ZF));
            } else {
                ret_flags(c, (uint16_t)(c->flags & ~F_ZF));
            }
            c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (uint8_t)key);
        } else {
            bios_putc(d->b, (uint8_t)dx);
            c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (dx & 0xFF));
        }
        return DOS_OK;
    case 0x07: case 0x08: {
        uint16_t key;
        if (!con_has(d)) return block_here(c);
        if (con_pop(d, &key) != 0) goto redo;
        /* DOS character input returns AL, preserving AH. Some programs issue
         * INT 21h again without reloading AH to fetch an extended scan byte. */
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (uint8_t)key);
        return DOS_OK;
    }
    case 0x09: {
        uint16_t off = dx;
        uint32_t n = 0;
        for (;;) {
            uint8_t ch = pr8(c, c->seg[S_DS], off++);
            /* bounded: native loops consume no instruction budget */
            if (ch == '$' || ++n > 0x10000u) break;
            bios_putc(d->b, ch);
        }
        return DOS_OK;
    }
    case 0x0A: {
        uint16_t off = dx;
        if (!d->line_active) {
            uint8_t maxb = pr8(c, c->seg[S_DS], off);
            d->line_active = 1;
            d->line_seg = c->seg[S_DS];
            d->line_off = off;
            d->line_want = maxb > 0 ? (uint16_t)(maxb - 1) : 1;
            if (d->line_want > 250) d->line_want = 250;
            d->line_pos = 0;
        }
        for (;;) {
            uint16_t key;
            uint8_t ch;
            if (!con_has(d)) return block_here(c);
            if (con_pop(d, &key) != 0) continue;
            ch = (uint8_t)key;
            if (ch == 0) { d->con_extended_pending = 0; continue; }
            if (ch == '\r') {
                pw(c, d->line_seg, (uint16_t)(d->line_off + 1), &d->line_pos, 1);
                pw(c, d->line_seg, (uint16_t)(d->line_off + 2), d->line_buf,
                   d->line_pos);
                {
                    uint8_t cr = 0x0D;
                    pw(c, d->line_seg, (uint16_t)(d->line_off + 2 + d->line_pos),
                       &cr, 1);
                }
                con_echo(d, '\r');
                d->line_active = 0;
                return DOS_OK;
            }
            if (ch == 0x08) {
                if (d->line_pos > 0) {
                    d->line_pos--;
                    bios_putc(d->b, '\b');
                    bios_putc(d->b, ' ');
                    bios_putc(d->b, '\b');
                }
                continue;
            }
            if (d->line_pos < d->line_want) {
                d->line_buf[d->line_pos++] = ch;
                con_echo(d, ch);
            }
        }
    }
    case 0x0B:
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (con_has(d) ? 0xFF : 0x00));
        return DOS_OK;
    case 0x0C: {
        uint8_t fn = al;
        /* flush pending input, then perform the requested function */
        while (con_pop(d, &(uint16_t){0}) == 0) {}
        if (fn == 0x00) { c->r[R_AX] = (uint16_t)(c->r[R_AX] & 0xFF00); return DOS_OK; }
        if (fn == 0x01 || fn == 0x06 || fn == 0x07 || fn == 0x08 || fn == 0x0A) {
            ah = fn;
            al = fn;
            c->r[R_AX] = (uint16_t)((ah << 8) | al);
            goto redo;
        }
        c->r[R_AX] = (uint16_t)(c->r[R_AX] & 0xFF00);
        return DOS_OK;
    }

    /* --- disk / drives --- */
    case 0x0D: cache_flush(d, 0); cache_flush(d, 1); return DOS_OK;
    case 0x0E:
        if ((dx & 0xFF) == 0) d->cur_drive = 0;
        else if ((dx & 0xFF) == 2) d->cur_drive = 2;
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | 2);  /* A: and C: */
        return DOS_OK;
    case 0x19:
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | d->cur_drive);
        return DOS_OK;
    case 0x1B: fat_info(d, c, d->cur_drive == 2 ? 1 : 0); return DOS_OK;
    case 0x1C: {
        int di = (dx & 0xFF) == 2 ? 1 : ((dx & 0xFF) == 0 ? 0 : -1);
        if (di < 0) { set_err(d, c, ERR_BADDRV); return DOS_OK; }
        fat_info(d, c, di);
        return DOS_OK;
    }
    case 0x1F: {
        uint16_t dpb = (uint16_t)(d->cur_drive == 2 ? DOSD_DPB_C : DOSD_DPB_A);
        c->seg[S_DS] = ROSETTA_DOS_SEG;
        c->r[R_BX] = dpb;
        set_ok(c);
        return DOS_OK;
    }
    case 0x32: {
        int di = (dx & 0xFF) == 2 ? 1 : ((dx & 0xFF) == 0 ? 0 : -1);
        if (di < 0) { set_err(d, c, 0x00FF); return DOS_OK; }
        if (di == 0 && fat_load_bpb(d) != 0) { set_err(d, c, ERR_BADDRV); return DOS_OK; }
        c->seg[S_DS] = ROSETTA_DOS_SEG;
        c->r[R_BX] = (uint16_t)(di ? DOSD_DPB_C : DOSD_DPB_A);
        set_ok(c);
        return DOS_OK;
    }
    case 0x36: {
        int di = (dx & 0xFF) == 2 ? 1 : ((dx & 0xFF) == 0 ? 0 : -1);
        if (di < 0) { c->r[R_AX] = 0xFFFF; set_err(d, c, 0xFFFF); return DOS_OK; }
        if (di == 0) {
            uint16_t i, free_n = 0;
            if (fat_load_bpb(d) != 0) { set_err(d, c, ERR_BADDRV); return DOS_OK; }
            for (i = 2; i < (uint16_t)(d->nclusters + 2); i++)
                if (fat_get(d, i) == 0) free_n++;
            c->r[R_AX] = (uint16_t)(d->spc | ((uint16_t)d->media << 8));
            c->r[R_BX] = free_n;
            c->r[R_CX] = 512;
            c->r[R_DX] = d->nclusters;
        } else {
            c->r[R_AX] = 0x01F8;
            c->r[R_BX] = 32000;
            c->r[R_CX] = 512;
            c->r[R_DX] = 32767;
        }
        set_ok(c);
        return DOS_OK;
    }
    case 0x53: { /* SetDPB: fill ES:BX from our BPB */
        uint8_t dpb[33];
        if (fat_load_bpb(d) != 0) { set_err(d, c, ERR_BADDRV); return DOS_OK; }
        {
            uint32_t p = ((uint32_t)ROSETTA_DOS_SEG << 4) + DOSD_DPB_A;
            int i;
            for (i = 0; i < 33; i++) dpb[i] = x86_read8(c, p + i);
        }
        gwrite(c, S_ES, bx, dpb, 33);
        set_ok(c);
        return DOS_OK;
    }

    /* --- FCB services --- */
    case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: case 0x14:
    case 0x15: case 0x16: case 0x17: case 0x21: case 0x22: case 0x23:
    case 0x24: case 0x27: case 0x28: case 0x29: {
        uint16_t fseg = c->seg[S_DS], foff = dx;
        uint8_t *fcb = &c->mem[gphys(c, S_DS, foff)];
        switch (ah) {
        case 0x0F: { /* FCB open */
            rpath p;
            openres r;
            int rc;
            struct fcbopen *fo;
            int i;
            for (i = 1; i < 12; i++)
                if (fcb[i] == '?' || fcb[i] == '*') { c->r[R_AX] = 0xFF; return DOS_OK; }
            if (fcb_rpath(d, fcb, &p) != 0) { c->r[R_AX] = 0xFF; return DOS_OK; }
            {
                char path[160];
                if (p.drive == 0) snprintf(path, sizeof path, "A:%s%s%s",
                    d->cwd[0][0] ? d->cwd[0] : "", d->cwd[0][0] ? "\\" : "", p.fname);
                else snprintf(path, sizeof path, "C:%s%s%s",
                    d->cwd[1][0] ? d->cwd[1] : "", d->cwd[1][0] ? "\\" : "", p.fname);
                rc = file_open(d, path, 2, 0, 0, &r);
            }
            if (rc != 0) { c->r[R_AX] = 0xFF; return DOS_OK; }
            fo = fcb_slot(d, fseg, foff, 1);
            if (!fo) {
                if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
                c->r[R_AX] = 0xFF;
                return DOS_OK;
            }
            fo->used = 1;
            fo->owner = d->cur_psp;
            fo->fcb_seg = fseg;
            fo->fcb_off = foff;
            fo->kind = (uint8_t)r.kind;
            fo->mode = (uint8_t)(r.ro ? 0 : 2);
            fo->host = r.host;
            fo->cluster = r.cluster;
            fo->dir_cluster = r.dir_cluster;
            fo->dir_index = r.dir_index;
            fo->size = r.size;
            memcpy(fo->name11, r.name11, 11);
            if (pr16(c, fseg, (uint16_t)(foff + 0x0E)) == 0)  /* rec size default */
                pw16(c, fseg, (uint16_t)(foff + 0x0E), 128);
            pw16(c, fseg, (uint16_t)(foff + 0x0C), 0);
            pw(c, fseg, (uint16_t)(foff + 0x20), &(uint8_t){0}, 1);
            fcb_set_random(c, fseg, foff, 0);
            fcb_fill_file_fields(d, c, fseg, foff, r.size, dos_date(d->b),
                                 dos_time(d->b));
            c->r[R_AX] = 0;
            return DOS_OK;
        }
        case 0x10: { /* FCB close */
            struct fcbopen *fo = fcb_slot(d, fseg, foff, 0);
            if (!fo) { c->r[R_AX] = 0xFF; return DOS_OK; }
            if (fo->kind == SFT_FAT) fcb_sync(d, fo);
            if (fo->kind == SFT_HOST && fo->host)
                d->h->fs_close(d->h->ctx, fo->host);
            fcb_clear(d, fo);
            c->r[R_AX] = 0;
            return DOS_OK;
        }
        case 0x11: case 0x12: { /* FCB find first/next */
            int extended = fcb[0] == 0xff;
            uint8_t attr = extended ? fcb[6] : 0;
            int rc;
            if (ah == 0x11) {
                rc = find_start_fcb(d, fcb + (extended ? 7 : 0), attr, extended);
                d->find.fcb_style = (uint8_t)(extended ? 2 : 1);
                d->find.attr = attr;
            } else rc = find_more(d, d->find.attr, d->find.fcb_style);
            c->r[R_AX] = rc == 0 ? 0 : 0xFF;
            if (rc != 0) { d->ext_ax = ERR_NOFILES; d->ext_class = 2; d->ext_action = 3; d->ext_loc = 1; }
            return DOS_OK;
        }
        case 0x13: { /* FCB delete (wildcards allowed) */
            rpath p;
            uint16_t dir;
            int n, k, deleted = 0;
            if (fcb_rpath(d, fcb, &p) != 0 || fat_load_bpb(d) != 0) {
                c->r[R_AX] = 0xFF;
                return DOS_OK;
            }
            if (fat_walk_dir(d, &p, &dir) != 0) { c->r[R_AX] = 0xFF; return DOS_OK; }
            n = dir_max(d, dir);
            for (k = 0; k < n; k++) {
                dent e;
                if (dir_read(d, dir, (uint16_t)k, &e) != 0) break;
                if (e.name[0] == 0x00) break;
                if (e.name[0] == 0xE5 || (e.attr & 0x18)) continue;
                if (!match11((const char *)fcb + 1, e.name)) continue;
                if (e.cluster) fat_free_chain(d, e.cluster);
                e.name[0] = 0xE5;
                dir_write(d, dir, (uint16_t)k, &e);
                deleted++;
            }
            cache_flush(d, 0);
            c->r[R_AX] = deleted ? 0 : 0xFF;
            return DOS_OK;
        }
        case 0x14: case 0x15: { /* FCB sequential read/write */
            struct fcbopen *fo = fcb_slot(d, fseg, foff, 0);
            uint16_t recsize;
            uint32_t pos;
            uint8_t al = 0;
            if (!fo) { c->r[R_AX] = 0xFF; return DOS_OK; }
            recsize = pr16(c, fseg, (uint16_t)(foff + 0x0E));
            if (recsize == 0) recsize = 128;
            pos = fcb_pos(c, fseg, foff);
            fcb_rw(d, c, fo, ah == 0x15, pos, recsize, &al);
            if (al == 0) {
                uint32_t rec = pos / recsize + 1;
                fcb_set_record(c, fseg, foff, rec);
                if (ah == 0x15) {
                    fcb_sync(d, fo);
                    fcb_fill_file_fields(d, c, fseg, foff, fo->size,
                                         dos_date(d->b), dos_time(d->b));
                }
            }
            c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | al);
            return DOS_OK;
        }
        case 0x16: { /* FCB create */
            rpath p;
            openres r;
            struct fcbopen *fo;
            if (fcb_rpath(d, fcb, &p) != 0) { c->r[R_AX] = 0xFF; return DOS_OK; }
            {
                char path[160];
                int i;
                for (i = 1; i < 12; i++)
                    if (fcb[i] == '?' || fcb[i] == '*') {
                        c->r[R_AX] = 0xFF;
                        return DOS_OK;
                    }
                if (p.drive == 0) snprintf(path, sizeof path, "A:%s%s%s",
                    d->cwd[0][0] ? d->cwd[0] : "", d->cwd[0][0] ? "\\" : "", p.fname);
                else snprintf(path, sizeof path, "C:%s%s%s",
                    d->cwd[1][0] ? d->cwd[1] : "", d->cwd[1][0] ? "\\" : "", p.fname);
                if (file_open(d, path, 2, 1, 1, &r) != 0) {
                    c->r[R_AX] = 0xFF;
                    return DOS_OK;
                }
            }
            fo = fcb_slot(d, fseg, foff, 1);
            if (!fo) {
                if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
                c->r[R_AX] = 0xFF;
                return DOS_OK;
            }
            fo->used = 1;
            fo->owner = d->cur_psp;
            fo->fcb_seg = fseg;
            fo->fcb_off = foff;
            fo->kind = (uint8_t)r.kind;
            fo->mode = 2;
            fo->host = r.host;
            fo->cluster = r.cluster;
            fo->dir_cluster = r.dir_cluster;
            fo->dir_index = r.dir_index;
            fo->size = 0;
            memcpy(fo->name11, r.name11, 11);
            if (pr16(c, fseg, (uint16_t)(foff + 0x0E)) == 0)
                pw16(c, fseg, (uint16_t)(foff + 0x0E), 128);
            pw16(c, fseg, (uint16_t)(foff + 0x0C), 0);
            fcb_set_random(c, fseg, foff, 0);
            fcb_fill_file_fields(d, c, fseg, foff, 0, dos_date(d->b),
                                 dos_time(d->b));
            c->r[R_AX] = 0;
            return DOS_OK;
        }
        case 0x17: { /* FCB rename: old at DS:DX, new at ES:DI */
            uint8_t *nfc = &c->mem[gphys(c, S_ES, c->r[R_DI])];
            rpath po, pn;
            uint16_t dir;
            dent e;
            int i, k, n;
            for (i = 1; i < 12; i++)
                if (fcb[i] == '?' || fcb[i] == '*' || nfc[i] == '?' || nfc[i] == '*') {
                    c->r[R_AX] = 0xFF;
                    return DOS_OK;
                }
            if (fcb_rpath(d, fcb, &po) != 0 || fcb_rpath(d, nfc, &pn) != 0 ||
                po.drive != pn.drive) {
                c->r[R_AX] = 0xFF;
                return DOS_OK;
            }
            if (fat_load_bpb(d) != 0 || fat_walk_dir(d, &po, &dir) != 0) {
                c->r[R_AX] = 0xFF;
                return DOS_OK;
            }
            n = dir_max(d, dir);
            for (k = 0; k < n; k++) {
                if (dir_read(d, dir, (uint16_t)k, &e) != 0) break;
                if (e.name[0] == 0x00) break;
                if (e.name[0] == 0xE5 || (e.attr & 0x18)) continue;
                if (!match11_exact((const char *)fcb + 1, e.name)) continue;
                /* target must be free */
                {
                    int j, clash = 0;
                    for (j = 0; j < n; j++) {
                        dent t;
                        if (j == k) continue;
                        if (dir_read(d, dir, (uint16_t)j, &t) != 0) break;
                        if (t.name[0] == 0x00) break;
                        if (t.name[0] == 0xE5) continue;
                        if (match11_exact((const char *)nfc + 1, t.name)) {
                            clash = 1;
                            break;
                        }
                    }
                    if (clash) { c->r[R_AX] = 0xFF; return DOS_OK; }
                }
                memcpy(e.name, nfc + 1, 11);
                dir_write(d, dir, (uint16_t)k, &e);
                cache_flush(d, 1);
                c->r[R_AX] = 0;
                return DOS_OK;
            }
            c->r[R_AX] = 0xFF;
            return DOS_OK;
        }
        case 0x21: case 0x22: { /* FCB random read/write */
            struct fcbopen *fo = fcb_slot(d, fseg, foff, 0);
            uint16_t recsize;
            uint32_t record, pos;
            uint8_t al = 0;
            if (!fo) { c->r[R_AX] = 0xFF; return DOS_OK; }
            recsize = pr16(c, fseg, (uint16_t)(foff + 0x0E));
            if (recsize == 0) recsize = 128;
            record = fcb_random(c, fseg, foff);
            pos = record * recsize;
            fcb_rw(d, c, fo, ah == 0x22, pos, recsize, &al);
            fcb_set_record(c, fseg, foff, record);
            if (ah == 0x22 && al == 0) {
                fcb_sync(d, fo);
                fcb_fill_file_fields(d, c, fseg, foff, fo->size,
                                     dos_date(d->b), dos_time(d->b));
            }
            c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | al);
            return DOS_OK;
        }
        case 0x23: { /* FCB file size (in records) */
            rpath p;
            openres r;
            int i;
            uint32_t recsize;
            for (i = 1; i < 12; i++)
                if (fcb[i] == '?' || fcb[i] == '*') { c->r[R_AX] = 0xFF; return DOS_OK; }
            if (fcb_rpath(d, fcb, &p) != 0) { c->r[R_AX] = 0xFF; return DOS_OK; }
            {
                char path[160];
                if (p.drive == 0) snprintf(path, sizeof path, "A:%s%s%s",
                    d->cwd[0][0] ? d->cwd[0] : "", d->cwd[0][0] ? "\\" : "", p.fname);
                else snprintf(path, sizeof path, "C:%s%s%s",
                    d->cwd[1][0] ? d->cwd[1] : "", d->cwd[1][0] ? "\\" : "", p.fname);
                if (file_open(d, path, 0, 0, 0, &r) != 0) {
                    c->r[R_AX] = 0xFF;
                    return DOS_OK;
                }
                if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
                recsize = pr16(c, fseg, (uint16_t)(foff + 0x0E));
                if (recsize == 0) recsize = 128;
                pw(c, fseg, (uint16_t)(foff + 0x10), &r.size, 4);
                fcb_set_random(c, fseg, foff, r.size / recsize);
                c->r[R_AX] = 0;
            }
            return DOS_OK;
        }
        case 0x24: { /* set current record from random */
            uint32_t record = fcb_random(c, fseg, foff);
            fcb_set_record(c, fseg, foff, record);
            return DOS_OK;
        }
        case 0x27: case 0x28: { /* FCB block read/write, CX records */
            struct fcbopen *fo = fcb_slot(d, fseg, foff, 0);
            uint16_t recsize;
            uint32_t start, i, done = 0;
            int write = (ah == 0x28);
            if (!fo) { c->r[R_AX] = 0xFF00 | 0xC0; return DOS_OK; }
            recsize = pr16(c, fseg, (uint16_t)(foff + 0x0E));
            if (recsize == 0) recsize = 128;
            start = fcb_random(c, fseg, foff);
            for (i = 0; i < c->r[R_CX]; i++) {
                uint8_t al = 0;
                fcb_rw(d, c, fo, write, (start + i) * recsize, recsize, &al);
                if (al == 2) {
                    if (i == 0) { c->r[R_AX] = 0x00C0; return DOS_OK; }
                    break;
                }
                if (al == 1) break;             /* EOF: stop, partial not counted */
                done++;
            }
            if (write && done) {
                fcb_sync(d, fo);
                fcb_fill_file_fields(d, c, fseg, foff, fo->size,
                                     dos_date(d->b), dos_time(d->b));
            }
            fcb_set_random(c, fseg, foff, start + done);
            fcb_set_record(c, fseg, foff, start + done);
            c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (done & 0xFF));
            return DOS_OK;
        }
        case 0x29: { /* parse filename into an FCB (dos/parse.asm) */
            uint16_t soff = c->r[R_SI], doff = c->r[R_DI];
            uint8_t opt = al, drive = 0, name[8], ext[3], ch;
            int wild = 0, have_drive = 0, have_name = 0, have_ext = 0, i;
            const char separators[] = " \t,;=+";
            memset(name, ' ', sizeof name); memset(ext, ' ', sizeof ext);
            ch = pr8(c, c->seg[S_DS], soff);
            if ((opt & 1) && ch && strchr(separators, ch)) soff++;
            ch = pr8(c, c->seg[S_DS], soff);
            if (ch && pr8(c, c->seg[S_DS], (uint16_t)(soff + 1)) == ':') {
                int letter = toupper(ch);
                if (letter < 'A' || letter > 'Z') {
                    c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xff00) | 0xff);
                    return DOS_OK;
                }
                drive = (uint8_t)(letter - 'A' + 1); have_drive = 1;
                soff = (uint16_t)(soff + 2);
            }
            for (i = 0; i < 8; i++) {
                ch = pr8(c, c->seg[S_DS], soff);
                if (ch <= 0x20 || ch == '.' || strchr(separators, ch)) break;
                have_name = 1; soff++;
                if (ch == '*') { wild = 1; while (i < 8) name[i++] = '?'; break; }
                if (ch == '?') wild = 1;
                name[i] = (uint8_t)toupper(ch);
            }
            if (pr8(c, c->seg[S_DS], soff) == '.') {
                soff++;
                for (i = 0; i < 3; i++) {
                    ch = pr8(c, c->seg[S_DS], soff);
                    if (ch <= 0x20 || strchr(separators, ch)) break;
                    have_ext = 1; soff++;
                    if (ch == '*') { wild = 1; while (i < 3) ext[i++] = '?'; break; }
                    if (ch == '?') wild = 1;
                    ext[i] = (uint8_t)toupper(ch);
                }
            }
            if (have_drive || !(opt & 2)) pw(c, c->seg[S_ES], doff, &drive, 1);
            if (have_name || !(opt & 4)) pw(c, c->seg[S_ES], (uint16_t)(doff + 1), name, 8);
            if (have_ext || !(opt & 8)) pw(c, c->seg[S_ES], (uint16_t)(doff + 9), ext, 3);
            c->r[R_SI] = soff;
            c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (wild ? 1 : 0));
            return DOS_OK;
        }
        default: set_err(d, c, ERR_INVALID); break;
        }
        return DOS_OK;
    }

    /* --- misc / system --- */
    case 0x1A: d->dta_seg = c->seg[S_DS]; d->dta_off = dx; return DOS_OK;
    case 0x25: x86_write16(c, (uint32_t)al * 4, dx);
                x86_write16(c, (uint32_t)al * 4 + 2, c->seg[S_DS]);
                return DOS_OK;
    case 0x26: {
        uint16_t seg = c->r[R_CX];
        uint16_t env = pr16(c, d->cur_psp, 0x2C);
        uint16_t m, end = d->cur_psp;
        if (mcb_of_block(d, d->cur_psp, &m) == 0)
            end = (uint16_t)(d->cur_psp + mcb_size(d, m));
        build_psp(d, c, seg, d->cur_psp, "", env, end);
        {
            int k;
            for (k = 0; k < 20; k++) {
                uint8_t idx = pr8(c, d->cur_psp, (uint16_t)(0x18 + k));
                pw(c, seg, (uint16_t)(0x18 + k), &idx, 1);
                if (idx != 0xFF && idx < DOS_SFT_ENTRIES &&
                    d->sft[idx].kind != SFT_FREE)
                    d->sft[idx].ref++;
            }
        }
        return DOS_OK;
    }
    case 0x55: { /* Dup_PDB: copy current PSP to DX (see dos/exec.asm) */
        uint8_t tmp[256];
        {
            uint32_t i;
            for (i = 0; i < 256; i++)
                tmp[i] = pr8(c, d->cur_psp, (uint16_t)i);
            pw(c, dx, 0, tmp, 256);
        }
        return DOS_OK;
    }
    case 0x2A: {
        uint16_t date;
        bios_datetime(d->b, &date, NULL);
        c->r[R_CX] = (uint16_t)(1980 + (date >> 9));
        c->r[R_DX] = (uint16_t)(((date >> 5) & 0x0F) | ((date & 0x1F) << 8));
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | 4); /* 2026-12-17 = Thu */
        return DOS_OK;
    }
    case 0x2B: set_ok(c); return DOS_OK;
    case 0x2C: {
        uint16_t time;
        bios_datetime(d->b, NULL, &time);
        c->r[R_CX] = (uint16_t)((((time >> 11) & 0x1F) << 8) | ((time >> 5) & 0x3F));
        c->r[R_DX] = (uint16_t)((((time & 0x1F) * 2) << 8) | 0);  /* DH=sec, DL=0 */
        return DOS_OK;
    }
    case 0x2D: set_ok(c); return DOS_OK;
    case 0x2E:
        if (al == 0) c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | d->verify);
        else if (al == 1) d->verify = (uint8_t)(dx & 0xFF);
        else { set_err(d, c, ERR_INVALID); return DOS_OK; }
        return DOS_OK;
    case 0x2F: c->seg[S_ES] = d->dta_seg; c->r[R_BX] = d->dta_off; return DOS_OK;
    case 0x30:
        c->r[R_AX] = 0x0004;                    /* DOS 4.00 */
        c->r[R_BX] = 0x0000;                    /* no OEM claim */
        c->r[R_CX] = 0x0000;
        return DOS_OK;
    case 0x31: { /* TSR */
        uint16_t keep = dx;
        if (keep < 6) keep = 6;
        (void)arena_resize(d, d->cur_psp, keep, NULL);
        {
            uint16_t m;
            if (mcb_of_block(d, d->cur_psp, &m) == 0)
                pw16(c, d->cur_psp, 2,
                     (uint16_t)(d->cur_psp + mcb_size(d, m)));
        }
        d->resident = 1;
        do_exit(d, c, al);
        return DOS_OK;
    }
    case 0x33:
        switch (al) {
        case 0x00: c->r[R_DX] = (uint16_t)((c->r[R_DX] & 0xFF00) | 0); return DOS_OK;
        case 0x01: return DOS_OK;               /* set: accepted, flag ignored */
        case 0x02: c->r[R_DX] = (uint16_t)((c->r[R_DX] & 0xFF00) | 0); return DOS_OK;
        case 0x05: c->r[R_DX] = (uint16_t)((c->r[R_DX] & 0xFF00) | 1); return DOS_OK;
        default: set_err(d, c, ERR_INVALID); return DOS_OK;
        }
    case 0x34: c->seg[S_ES] = ROSETTA_DOS_SEG; c->r[R_BX] = DOSD_SCRATCH;
                return DOS_OK;
    case 0x35: c->seg[S_ES] = 0;
                c->r[R_BX] = x86_read16(c, (uint32_t)al * 4);
                c->seg[S_ES] = x86_read16(c, (uint32_t)al * 4 + 2);
                return DOS_OK;
    case 0x37: /* switch char */
        if (al == 0 || al == 2) { c->r[R_DX] = (uint16_t)((c->r[R_DX] & 0xFF00) | '/'); return DOS_OK; }
        if (al == 1) { set_ok(c); return DOS_OK; }
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    case 0x38: { /* country info (minimal, US/CP437) */
        if (al == 0) {
            uint8_t info[40];
            memset(info, 0, sizeof info);
            info[0] = 1; info[1] = 0;            /* US country id */
            info[2] = 0x1B; info[3] = 0x01;      /* 437 */
            info[4] = '$';
            gwrite(c, S_DS, dx, info, sizeof info);
            c->r[R_BX] = 437;
            set_ok(c);
            return DOS_OK;
        }
        if (al == 1) { set_ok(c); return DOS_OK; }  /* set: accepted */
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    }
    case 0x39: case 0x3A: case 0x3B: { /* mkdir / rmdir / chdir */
        char path[140];
        rpath p;
        read_gstr(c, c->seg[S_DS], dx, path, sizeof path);
        if (path_parse(d, path, d->cur_drive == 2 ? 1 : 0, &p) != 0 ||
            (ah == 0x3B && path_as_directory(&p) != 0)) {
            set_err(d, c, ERR_NOPATH);
            return DOS_OK;
        }
        if (p.drive == 0) {
            uint16_t dir;
            if (fat_load_bpb(d) != 0) { set_err(d, c, ERR_BADDRV); return DOS_OK; }
            if (ah == 0x3B) {
                rpath q = p;
                if (q.fname[0] && q.ncomp < 8)
                    snprintf(q.comps[q.ncomp++], 13, "%s", q.fname);
                q.fname[0] = 0;
                if (fat_walk_dir(d, &q, &dir) != 0) { set_err(d, c, ERR_NOPATH); return DOS_OK; }
                {
                    char nw[80];
                    int i;
                    nw[0] = 0;
                    for (i = 0; i < q.ncomp; i++) {
                        if (i) strcat(nw, "\\");
                        strcat(nw, q.comps[i]);
                    }
                    snprintf(d->cwd[0], sizeof d->cwd[0], "%s", nw);
                }
                set_ok(c);
                return DOS_OK;
            }
            /* find parent dir of the new entry */
            {
                rpath q = p;
                char leaf[13];
                snprintf(leaf, sizeof leaf, "%s", q.fname);
                if (q.fname[0] && q.ncomp < 8)
                    snprintf(q.comps[q.ncomp++], 13, "%s", q.fname);
                q.fname[0] = 0;
                if (fat_walk_dir(d, &q, &dir) != 0) { set_err(d, c, ERR_NOPATH); return DOS_OK; }
                snprintf(q.fname, sizeof q.fname, "%s", leaf);
            }
            if (ah == 0x39) {                    /* mkdir */
                dent e;
                char pat[11];
                int n, k, slot = -1, exists = 0;
                uint16_t newcl = 0;
                name_to_11(p.fname, pat);
                n = dir_max(d, dir);
                for (k = 0; k < n; k++) {
                    if (dir_read(d, dir, (uint16_t)k, &e) != 0) break;
                    if (e.name[0] == 0x00) { if (slot < 0) slot = k; break; }
                    if (e.name[0] == 0xE5) { if (slot < 0) slot = k; continue; }
                    if (e.attr & 0x08) continue;
                    if (match11_exact(pat, e.name)) { exists = 1; break; }
                }
                if (exists || slot < 0) { set_err(d, c, exists ? ERR_ACCESS : ERR_NOPATH); return DOS_OK; }
                if (fat_alloc_cluster(d, &newcl) != 0) { set_err(d, c, ERR_NOMEM); return DOS_OK; }
                {
                    uint8_t z[512];
                    uint16_t cl = newcl;
                    memset(z, 0, sizeof z);
                    fat_write(d, &cl, 0, z, 512, NULL);
                }
                memset(&e, 0, sizeof e);
                memcpy(e.name, pat, 11);
                e.attr = 0x10;
                e.cluster = newcl;
                e.date = dos_date(d->b);
                e.time = dos_time(d->b);
                e.index = (uint16_t)slot;
                dir_write(d, dir, (uint16_t)slot, &e);
                /* "." and ".." */
                {
                    dent dd;
                    memset(&dd, 0, sizeof dd);
                    memcpy(dd.name, ".          ", 11);
                    dd.attr = 0x10;
                    dd.cluster = newcl;
                    dd.date = e.date; dd.time = e.time;
                    dir_write(d, newcl, 0, &dd);
                    memcpy(dd.name, "..         ", 11);
                    dd.cluster = dir;
                    dir_write(d, newcl, 1, &dd);
                }
                cache_flush(d, 0);
                cache_flush(d, 1);
                set_ok(c);
                return DOS_OK;
            }
            /* rmdir */
            {
                char pat[11];
                int n, k;
                dent e;
                uint16_t victim = 0;
                int found = 0;
                name_to_11(p.fname, pat);
                if (!strcmp(p.fname, ".") || !strcmp(p.fname, "..")) {
                    set_err(d, c, ERR_ACCESS);
                    return DOS_OK;
                }
                n = dir_max(d, dir);
                for (k = 0; k < n; k++) {
                    if (dir_read(d, dir, (uint16_t)k, &e) != 0) break;
                    if (e.name[0] == 0x00) break;
                    if (e.name[0] == 0xE5 || !(e.attr & 0x10)) continue;
                    if (match11_exact(pat, e.name)) { found = 1; victim = e.cluster; break; }
                }
                if (!found || victim == 0) { set_err(d, c, ERR_ACCESS); return DOS_OK; }
                /* must contain only . and .. */
                n = dir_max(d, victim);
                for (k = 0; k < n; k++) {
                    if (dir_read(d, victim, (uint16_t)k, &e) != 0) break;
                    if (e.name[0] == 0x00) break;
                    if (e.name[0] == 0xE5) continue;
                    if (e.name[0] == '.' && (e.name[1] == ' ' || e.name[1] == '.')) continue;
                    set_err(d, c, ERR_ACCESS);      /* not empty */
                    return DOS_OK;
                }
                fat_free_chain(d, victim);
                if (dir_read(d, dir, (uint16_t)k, &e) == 0) { /* k from loop? re-find */ }
                /* mark entry deleted */
                for (k = 0; k < dir_max(d, dir); k++) {
                    if (dir_read(d, dir, (uint16_t)k, &e) != 0) break;
                    if (e.name[0] == 0x00) break;
                    if (e.name[0] == 0xE5 || !(e.attr & 0x10)) continue;
                    if (match11_exact(pat, e.name)) { e.name[0] = 0xE5; dir_write(d, dir, (uint16_t)k, &e); break; }
                }
                cache_flush(d, 0);
                cache_flush(d, 1);
                set_ok(c);
                return DOS_OK;
            }
        } else {                                 /* C: host namespace */
            if (ah == 0x39) {
                if (d->h->fs_mkdir(d->h->ctx, p.host) != 0) { set_err(d, c, ERR_ACCESS); return DOS_OK; }
            } else if (ah == 0x3A) {
                if (d->h->fs_rmdir(d->h->ctx, p.host) != 0) { set_err(d, c, ERR_ACCESS); return DOS_OK; }
            } else {
                /* chdir: validate + normalize */
                char probe[160];
                hal_dirent de;
                if (p.host[0]) {
                    snprintf(probe, sizeof probe, "%s/.", p.host);
                    if (d->h->fs_find_first(d->h->ctx, probe, &de) != 0) {
                        set_err(d, c, ERR_NOPATH);
                        return DOS_OK;
                    }
                }
                {
                    char nw[80];
                    int i;
                    nw[0] = 0;
                    for (i = 0; i < p.ncomp; i++) {
                        if (i) strcat(nw, "\\");
                        strcat(nw, p.comps[i]);
                    }
                    if (p.fname[0]) {
                        if (p.ncomp) strcat(nw, "\\");
                        strcat(nw, p.fname);
                    }
                    snprintf(d->cwd[1], sizeof d->cwd[1], "%s", nw);
                }
            }
            set_ok(c);
            return DOS_OK;
        }
    }

    /* --- handle file services --- */
    case 0x3C: case 0x3D: {
        char path[140];
        openres r;
        int rc;
        int mode = (ah == 0x3D) ? (al & 3) : 2;
        read_gstr(c, c->seg[S_DS], dx, path, sizeof path);
        if (ah == 0x3C) rc = file_open(d, path, 2, 1, 1, &r);
        else rc = file_open(d, path, mode, 0, 0, &r);
        if (rc == -2) { set_err(d, c, ERR_ACCESS); return DOS_OK; }
        if (rc != 0) { set_err(d, c, ERR_NOFILE); return DOS_OK; }
        rc = open_to_handle(d, c, &r, path, mode);
        if (rc == -2) {
            if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
            set_err(d, c, ERR_TOOMANY);
            return DOS_OK;
        }
        if (rc == -3) {
            if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
            set_err(d, c, ERR_TOOMANY);
            return DOS_OK;
        }
        set_ok(c);
        return DOS_OK;
    }
    case 0x3E: {
        int i = jft_index(d, bx);
        uint8_t ff = 0xFF;
        if (i < 0) { set_err(d, c, ERR_BADHND); return DOS_OK; }
        sft_release(d, i);
        pw(c, d->cur_psp, (uint16_t)(0x18 + bx), &ff, 1);
        sft_sync(d);
        set_ok(c);
        return DOS_OK;
    }
    case 0x3F:
        if (handle_read(d, c, (int)bx, c->seg[S_DS], dx, c->r[R_CX]) == 0)
            set_ok(c);
        return DOS_OK;
    case 0x40:
        if (handle_write(d, c, (int)bx, c->seg[S_DS], dx, c->r[R_CX]) == 0)
            set_ok(c);
        return DOS_OK;
    case 0x41: {
        char path[140];
        rpath p;
        read_gstr(c, c->seg[S_DS], dx, path, sizeof path);
        if (path_parse(d, path, d->cur_drive == 2 ? 1 : 0, &p) != 0) {
            set_err(d, c, ERR_NOPATH);
            return DOS_OK;
        }
        if (p.drive == 0) {
            dent e;
            uint16_t dir;
            if (fat_load_bpb(d) != 0 || fat_find(d, &p, &e, &dir) != 0) {
                set_err(d, c, ERR_NOFILE);
                return DOS_OK;
            }
            if (e.cluster) fat_free_chain(d, e.cluster);
            e.name[0] = 0xE5;
            dir_write(d, dir, e.index, &e);
            cache_flush(d, 0);
            cache_flush(d, 1);
            set_ok(c);
            return DOS_OK;
        }
        if (d->h->fs_unlink(d->h->ctx, p.host) != 0) { set_err(d, c, ERR_NOFILE); return DOS_OK; }
        set_ok(c);
        return DOS_OK;
    }
    case 0x42: {
        int i = jft_index(d, bx);
        struct sft *s;
        int32_t np;
        if (i < 0) { set_err(d, c, ERR_BADHND); return DOS_OK; }
        if (al > 2) { set_err(d, c, ERR_INVALID); return DOS_OK; }
        s = &d->sft[i];
        np = (al == 0) ? (int32_t)(((uint32_t)c->r[R_CX] << 16) | c->r[R_DX])
            : (al == 1) ? (int32_t)s->pos + (int32_t)(((uint32_t)c->r[R_CX] << 16) | c->r[R_DX])
                        : (int32_t)s->size + (int32_t)(((uint32_t)c->r[R_CX] << 16) | c->r[R_DX]);
        if (np < 0) { set_err(d, c, ERR_INVALID); return DOS_OK; }
        s->pos = (uint32_t)np;
        sft_sync(d);
        c->r[R_DX] = (uint16_t)((uint32_t)np >> 16);
        c->r[R_AX] = (uint16_t)np;
        set_ok(c);
        return DOS_OK;
    }
    case 0x43: {
        char path[140];
        rpath p;
        if (al > 1) { set_err(d, c, ERR_INVALID); return DOS_OK; }
        read_gstr(c, c->seg[S_DS], dx, path, sizeof path);
        if (path_parse(d, path, d->cur_drive == 2 ? 1 : 0, &p) != 0) {
            set_err(d, c, ERR_NOPATH);
            return DOS_OK;
        }
        if (p.drive == 0) {
            dent e;
            uint16_t dir;
            if (fat_load_bpb(d) != 0 || fat_find(d, &p, &e, &dir) != 0) {
                set_err(d, c, ERR_NOFILE);
                return DOS_OK;
            }
            if (al == 0) {
                c->r[R_CX] = (uint16_t)(e.attr & 0x01);
                set_ok(c);
                return DOS_OK;
            }
            e.attr = (uint8_t)((e.attr & ~0x01) | (c->r[R_CX] & 1));
            dir_write(d, dir, e.index, &e);
            cache_flush(d, 1);
            set_ok(c);
            return DOS_OK;
        }
        if (al == 0) { c->r[R_CX] = 0; set_ok(c); return DOS_OK; }
        set_err(d, c, ERR_INVALID);                 /* host chmod unsupported */
        return DOS_OK;
    }
    case 0x44: {
        int i = jft_index(d, bx);
        struct sft *s;
        if (i < 0) { set_err(d, c, ERR_BADHND); return DOS_OK; }
        s = &d->sft[i];
        if (al == 0x00) {
            if (s->kind == SFT_CON || s->kind == SFT_AUX)
                c->r[R_DX] = 0x8003;
            else if (s->kind == SFT_PRN)
                c->r[R_DX] = 0x8002;
            else
                c->r[R_DX] = (uint16_t)(s->mode == 0 ? 1 : 0);
            set_ok(c);
            return DOS_OK;
        }
        if (al == 0x01) { set_ok(c); return DOS_OK; }
        if (al == 0x07) {
            if (s->kind >= SFT_HOST) { set_err(d, c, ERR_INVALID); return DOS_OK; }
            c->r[R_AX] = (uint16_t)(c->r[R_AX] & 0xFF00);   /* AL=0 ready */
            set_ok(c);
            return DOS_OK;
        }
        if (al == 0x08) {
            if (s->kind >= SFT_HOST) { set_err(d, c, ERR_INVALID); return DOS_OK; }
            c->r[R_CX] = (uint16_t)(con_has(d) ? 1 : 0);
            set_ok(c);
            return DOS_OK;
        }
        if (al == 0x0A) {
            if (s->kind >= SFT_HOST) { set_err(d, c, ERR_INVALID); return DOS_OK; }
            c->r[R_CX] = 0;
            set_ok(c);
            return DOS_OK;
        }
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    }
    case 0x45: { /* dup */
        int i = jft_index(d, bx);
        int slot = -1, k;
        uint8_t idx;
        if (i < 0) { set_err(d, c, ERR_BADHND); return DOS_OK; }
        for (k = 0; k < 20; k++)
            if (pr8(c, d->cur_psp, (uint16_t)(0x18 + k)) == 0xFF) { slot = k; break; }
        if (slot < 0) { set_err(d, c, ERR_TOOMANY); return DOS_OK; }
        idx = (uint8_t)i;
        pw(c, d->cur_psp, (uint16_t)(0x18 + slot), &idx, 1);
        d->sft[i].ref++;
        sft_sync(d);
        c->r[R_AX] = (uint16_t)slot;
        set_ok(c);
        return DOS_OK;
    }
    case 0x46: { /* dup2 */
        int src = jft_index(d, bx);
        uint8_t idx;
        if (src < 0) { set_err(d, c, ERR_BADHND); return DOS_OK; }
        if (c->r[R_CX] >= 20) { set_err(d, c, ERR_BADHND); return DOS_OK; }
        {
            uint8_t old = pr8(c, d->cur_psp, (uint16_t)(0x18 + c->r[R_CX]));
            if (old != 0xFF && old < DOS_SFT_ENTRIES && old != (uint8_t)src)
                sft_release(d, old);
        }
        idx = (uint8_t)src;
        pw(c, d->cur_psp, (uint16_t)(0x18 + c->r[R_CX]), &idx, 1);
        d->sft[src].ref++;
        sft_sync(d);
        set_ok(c);
        return DOS_OK;
    }
    case 0x47: {
        int di = -1;
        uint8_t dr = (uint8_t)(dx & 0xFF);
        if (dr == 0) di = d->cur_drive == 2 ? 1 : 0;
        else if (dr == 1) di = 0;
        else if (dr == 3) di = 1;
        if (di < 0) { set_err(d, c, ERR_BADDRV); return DOS_OK; }
        {
            const char *s = d->cwd[di];
            uint32_t i = 0;
            for (; s[i]; i++)
                x86_write8(c, gphys(c, S_DS, (uint16_t)(c->r[R_SI] + i)),
                           (uint8_t)s[i]);
            x86_write8(c, gphys(c, S_DS, (uint16_t)(c->r[R_SI] + i)), 0);
        }
        set_ok(c);
        return DOS_OK;
    }
    case 0x48: {
        uint16_t seg = 0;
        if (arena_alloc(d, c->r[R_BX], &seg) != 0) {
            uint16_t best = 0;
            arena_largest(d, &best);
            c->r[R_BX] = best;
            set_err(d, c, ERR_NOMEM);
            return DOS_OK;
        }
        c->r[R_AX] = seg;
        set_ok(c);
        return DOS_OK;
    }
    case 0x49:
        if (arena_free(d, c->seg[S_ES]) != 0) { set_err(d, c, ERR_BADBLK); return DOS_OK; }
        set_ok(c);
        return DOS_OK;
    case 0x4A: {
        uint16_t maximum = 0;
        int err = arena_resize(d, c->seg[S_ES], c->r[R_BX], &maximum);
        if (err) {
            if (err == ERR_NOMEM) c->r[R_BX] = maximum;
            if (getenv("ROSETTA_I21DBG"))
                fprintf(stderr, "  SETBLOCK FAIL es=%04x err=%04x bx=%04x\n",
                        (unsigned)c->seg[S_ES], err, (unsigned)c->r[R_BX]);
            set_err(d, c, (uint16_t)err);
            return DOS_OK;
        }
        if (getenv("ROSETTA_I21DBG"))
            fprintf(stderr, "  SETBLOCK ok es=%04x bx=%04x\n",
                    (unsigned)c->seg[S_ES], (unsigned)c->r[R_BX]);
        set_ok(c);
        return DOS_OK;
    }

    /* --- exec / exit --- */
    case 0x4B: {
        char path[140];
        char tail[130];
        tail[0] = 0;
        read_gstr(c, c->seg[S_DS], dx, path, sizeof path);
        if (al == 3) {
            int rc = do_overlay(d, c, path);
            if (rc != 0) set_err(d, c, (uint16_t)rc);
            else set_ok(c);
            return DOS_OK;
        }
        /* AL=01 load-without-execute is not yet implemented. */
        if (al != 0) { set_err(d, c, ERR_INVALID); return DOS_OK; }
        /* EXEC parameter block, MS-DOS layout:
         *   +0  environment segment (0 = inherit; we always inherit)
         *   +2  command-tail offset, +4 command-tail segment (0:0 = none)
         *   +6/+10 default FCBs (we build child FCBs from the tail instead,
         *        matching exec.asm's PSP construction) */
        {
            uint32_t blk = gphys(c, S_ES, bx);
            uint16_t toff = x86_read16(c, blk + 2);
            uint16_t tseg = x86_read16(c, blk + 4);
            if (tseg || toff) {
                uint8_t n = x86_read8(c, ((uint32_t)tseg << 4) + toff);
                uint32_t i;
                if (n > 127) n = 127;
                for (i = 0; i < n; i++)
                    tail[i] = (char)x86_read8(c, ((uint32_t)tseg << 4) + toff + 1 + i);
                tail[n] = 0;
            }
        }
        if (al == 0) {
            int rc = do_exec(d, c, path, tail);
            if (rc != 0) { set_err(d, c, (uint16_t)rc); return DOS_OK; }
            /* child entry frame carries the flags; no ret_flags here */
            return DOS_OK;
        }
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    }
    case 0x4C: do_exit(d, c, al); return DOS_OK;
    case 0x4D:
        c->r[R_AX] = d->last_exit;              /* AL=code, AH=0 normal */
        return DOS_OK;
    case 0x4E: {
        char path[140];
        read_gstr(c, c->seg[S_DS], dx, path, sizeof path);
        if (find_start(d, path, (uint8_t)c->r[R_CX], 0) != 0) { set_err(d, c, ERR_NOFILE); return DOS_OK; }
        set_ok(c);
        return DOS_OK;
    }
    case 0x4F:
        if (find_more(d, (uint8_t)c->r[R_CX], 0) != 0) { set_err(d, c, ERR_NOFILES); return DOS_OK; }
        set_ok(c);
        return DOS_OK;

    /* --- PSP / LoL / misc DOS3+ --- */
    case 0x50: d->cur_psp = bx; return DOS_OK;
    case 0x51: c->r[R_BX] = d->cur_psp; return DOS_OK;
    case 0x52: c->seg[S_ES] = ROSETTA_DOS_SEG; c->r[R_BX] = DOSD_SYVINITS;
                return DOS_OK;
    case 0x54: c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | d->verify);
                return DOS_OK;
    case 0x56: {
        char oldp[140], newp[140];
        rpath po, pn;
        read_gstr(c, c->seg[S_DS], dx, oldp, sizeof oldp);
        read_gstr(c, c->seg[S_ES], c->r[R_DI], newp, sizeof newp);
        if (path_parse(d, oldp, d->cur_drive == 2 ? 1 : 0, &po) != 0 ||
            path_parse(d, newp, d->cur_drive == 2 ? 1 : 0, &pn) != 0 ||
            po.drive != pn.drive) {
            set_err(d, c, ERR_NOFILE);
            return DOS_OK;
        }
        if (po.drive == 0) {
            dent e;
            uint16_t dir;
            char npat[11];
            if (strchr(po.fname, '?') || strchr(po.fname, '*') ||
                strchr(pn.fname, '?') || strchr(pn.fname, '*')) {
                set_err(d, c, ERR_INVALID);
                return DOS_OK;
            }
            if (fat_load_bpb(d) != 0 || fat_find(d, &po, &e, &dir) != 0) {
                set_err(d, c, ERR_NOFILE);
                return DOS_OK;
            }
            name_to_11(pn.fname, npat);
            {
                dent t;
                int n = dir_max(d, dir), k;
                for (k = 0; k < n; k++) {
                    if (dir_read(d, dir, (uint16_t)k, &t) != 0) break;
                    if (t.name[0] == 0x00) break;
                    if (t.name[0] == 0xE5) continue;
                    if (match11_exact(npat, t.name) && k != e.index) {
                        set_err(d, c, ERR_ACCESS);
                        return DOS_OK;
                    }
                }
            }
            memcpy(e.name, npat, 11);
            dir_write(d, dir, e.index, &e);
            cache_flush(d, 1);
            set_ok(c);
            return DOS_OK;
        }
        if (d->h->fs_rename(d->h->ctx, po.host, pn.host) != 0) {
            set_err(d, c, ERR_NOFILE);
            return DOS_OK;
        }
        set_ok(c);
        return DOS_OK;
    }
    case 0x57: {
        int i = jft_index(d, bx);
        struct sft *s;
        if (i < 0) { set_err(d, c, ERR_BADHND); return DOS_OK; }
        s = &d->sft[i];
        /* DOS 4.00's local GetSet_XA backend returns an empty EA list
         * (dos/extattr.asm); sets are accepted without storing attributes. */
        if (al == 2 || al == 3) {
            if (c->r[R_CX] == 1) { set_err(d, c, ERR_NOMEM); return DOS_OK; }
            if (c->r[R_CX]) pw16(c, c->seg[S_ES], c->r[R_DI], 0);
            c->r[R_CX] = 2;
            set_ok(c); return DOS_OK;
        }
        if (al == 4) { set_ok(c); return DOS_OK; }
        if (al == 0) {
            if (s->kind == SFT_FAT) {
                dent e;
                if (dir_read(d, s->dir_cluster, s->dir_index, &e) == 0) {
                    c->r[R_CX] = e.time;
                    c->r[R_DX] = e.date;
                } else { c->r[R_CX] = 0; c->r[R_DX] = 0; }
            } else { c->r[R_CX] = 0; c->r[R_DX] = 0; }  /* host times untracked */
            set_ok(c);
            return DOS_OK;
        }
        if (al == 1) {
            if (s->kind == SFT_FAT) {
                dent e;
                if (dir_read(d, s->dir_cluster, s->dir_index, &e) == 0) {
                    e.time = c->r[R_CX];
                    e.date = c->r[R_DX];
                    dir_write(d, s->dir_cluster, s->dir_index, &e);
                }
            }
            set_ok(c);                              /* host set: accepted no-op */
            return DOS_OK;
        }
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    }
    case 0x58:
        if (al == 0) { c->r[R_AX] = 0; set_ok(c); return DOS_OK; }
        if (al == 1) { set_ok(c); return DOS_OK; }  /* strategy set: accepted */
        set_err(d, c, ERR_INVALID);                    /* no UMBs */
        return DOS_OK;
    case 0x59:
        c->r[R_AX] = d->ext_ax;
        c->r[R_BX] = (uint16_t)((d->ext_class << 8) | d->ext_action);
        c->r[R_CX] = (uint16_t)(d->ext_loc << 8);
        return DOS_OK;
    case 0x5A: { /* create temp file */
        char path[160];
        char base[140];
        read_gstr(c, c->seg[S_DS], dx, base, sizeof base);
        {
            int tries;
            for (tries = 0; tries < 65536; tries++) {
                openres r;
                char nm[16];
                snprintf(nm, sizeof nm, "%04X.$$$", (d->temp_counter + tries) & 0xFFFF);
                snprintf(path, sizeof path, "%s%s", base, nm);
                if (file_open(d, path, 2, 1, 0, &r) == 0) {
                    int rc;
                    d->temp_counter = (d->temp_counter + tries + 1) & 0xFFFF;
                    rc = open_to_handle(d, c, &r, path, 2);
                    if (rc != 0) {
                        if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
                        set_err(d, c, ERR_TOOMANY);
                        return DOS_OK;
                    }
                    /* write the generated name back into the caller's buffer */
                    {
                        uint32_t i;
                        for (i = 0; path[i]; i++)
                            x86_write8(c, gphys(c, S_DS, (uint16_t)(dx + i)),
                                       (uint8_t)path[i]);
                        x86_write8(c, gphys(c, S_DS, (uint16_t)(dx + i)), 0);
                    }
                    set_ok(c);
                    return DOS_OK;
                }
            }
            set_err(d, c, ERR_ACCESS);
            return DOS_OK;
        }
    }
    case 0x5B: { /* create new (fail if exists) */
        char path[140];
        openres r;
        read_gstr(c, c->seg[S_DS], dx, path, sizeof path);
        if (file_open(d, path, 2, 1, 0, &r) != 0) { set_err(d, c, ERR_ACCESS); return DOS_OK; }
        {
            int rc = open_to_handle(d, c, &r, path, 2);
            if (rc != 0) {
                if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
                set_err(d, c, ERR_TOOMANY);
                return DOS_OK;
            }
        }
        set_ok(c);
        return DOS_OK;
    }
    case 0x5C: set_ok(c); return DOS_OK;          /* lock: advisory no-op */
    case 0x5E:
        if (al == 0) {
            char name16[16];
            memset(name16, ' ', sizeof name16);
            memcpy(name16, "ROSETTA", 7);
            gwrite(c, S_ES, c->r[R_DI], name16, 16);
            c->r[R_BX] = 0;
            c->r[R_CX] = 0;
            set_ok(c);
            return DOS_OK;
        }
        if (al == 1) { set_ok(c); return DOS_OK; }
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    case 0x62: c->r[R_BX] = d->cur_psp; return DOS_OK;
    case 0x63:
        if (al == 0) {
            c->seg[S_DS] = ROSETTA_DOS_SEG;
            c->r[R_SI] = (uint16_t)(DOSD_SCRATCH + 0x100);
            c->r[R_CX] = (uint16_t)(c->r[R_CX] & 0xFF00);
            return DOS_OK;
        }
        if (al == 1 || al == 2) { set_ok(c); return DOS_OK; }
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    case 0x64: set_ok(c); return DOS_OK;          /* undocumented no-op */
    case 0x65: set_err(d, c, ERR_INVALID); return DOS_OK;  /* ext country: gap */
    case 0x66:
        if (al == 0) { c->r[R_BX] = 437; c->r[R_CX] = 437; set_ok(c); return DOS_OK; }
        if (al == 1) { set_ok(c); return DOS_OK; }
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    case 0x67:
        if (c->r[R_BX] > 20) { set_err(d, c, ERR_NOMEM); return DOS_OK; }
        set_ok(c);                                  /* fixed JFT of 20 */
        return DOS_OK;
    case 0x6C: { /* extended open/create (DS:SI, BX mode, DX action) */
        char path[140];
        openres r;
        int mode = bx & 3, exists_action = dx & 0x0f;
        int create_action = (dx >> 8) & 0x0f;
        int rc, action = 1;
        if (al != 0 || mode > 2 || exists_action > 2 || create_action > 1 ||
            (exists_action == 2 && mode == 0)) {
            set_err(d, c, ERR_INVALID); return DOS_OK;
        }
        read_gstr(c, c->seg[S_DS], c->r[R_SI], path, sizeof path);
        rc = file_open(d, path, mode, 0, exists_action == 2, &r);
        if (rc == 0 && exists_action == 0) {
            if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
            set_err(d, c, ERR_ACCESS); return DOS_OK;
        }
        if (rc == 0 && exists_action == 2) action = 3;
        if (rc == -1 && create_action == 1) {
            rc = file_open(d, path, mode, 1, 0, &r);
            action = 2;
        }
        if (rc != 0) { set_err(d, c, rc == -2 ? ERR_ACCESS : ERR_NOFILE); return DOS_OK; }
        rc = open_to_handle(d, c, &r, path, mode);
        if (rc != 0) {
            if (r.kind == SFT_HOST) d->h->fs_close(d->h->ctx, r.host);
            set_err(d, c, ERR_TOOMANY); return DOS_OK;
        }
        c->r[R_CX] = (uint16_t)action;
        set_ok(c);
        return DOS_OK;
    }
    case 0x68: set_ok(c); return DOS_OK;           /* flush */
    default:
        set_err(d, c, ERR_INVALID);
        return DOS_OK;
    }
}

int dos_int(dos *d, x86 *c, uint8_t vector) {
    if (vector == 0xE5) {
        do_exit(d, c, 0);
        return DOS_OK;
    }
    if (vector == 0xE6) {
        uint8_t dl = (uint8_t)c->r[R_DX];
        if (getenv("ROSETTA_I2FDBG"))
            fprintf(stderr, "i2f AX=%04x BX=%04x DX=%04x ES:DI=%04x:%04x\n", c->r[R_AX], c->r[R_BX], c->r[R_DX], c->seg[S_ES], c->r[R_DI]);
        if (c->r[R_AX] == 0x122e && dl <= 9) {
            unsigned n = dl >> 1;
            if (dl & 1) { d->msg_seg[n] = c->seg[S_ES]; d->msg_off[n] = c->r[R_DI]; }
            else { c->seg[S_ES] = d->msg_seg[n]; c->r[R_DI] = d->msg_off[n]; }
        } else if ((c->r[R_AX] & 0xff) == 0) {
            /* Uninstalled multiplex service installation check. */
            c->r[R_AX] &= 0xff00;
        }
        return DOS_OK;
    }
    if (vector != 0xE4) return DOS_OK;
    return int21(d, c);
}

/* ------------------------------------------------------- initial load -- */

int dos_load_program(dos *d, x86 *c, const char *path, const char *cmdtail) {
    uint16_t psp, ip, cs, ss, sp;
    int rc = exec_alloc_and_load(d, c, path, cmdtail, 0,
                                 &psp, &ip, &cs, &ss, &sp);
    int k;
    if (rc != 0) { fprintf(stderr, "exec rc=%d path=%s\n", rc, path); return -1; }
    for (k = 0; k < 8; k++) c->r[k] = 0;
    c->seg[S_DS] = psp;
    c->seg[S_ES] = psp;
    c->seg[S_CS] = cs;
    c->seg[S_SS] = ss;
    c->ip = ip;
    c->r[R_SP] = sp;
    d->cur_psp = psp;
    d->resident = 0;
    d->depth = 0;
    d->exited = 0;
    d->last_exit = 0;
    d->line_active = 0;
    d->find.active = 0;
    d->dta_seg = psp;
    d->dta_off = 0x80;
    d->ext_ax = 0;
    if (getenv("ROSETTA_FSDBG")) {
        uint16_t ev = pr16(c, psp, 0x2C);
        uint8_t b[80];
        int i;
        for (i = 0; i < 80; i++) b[i] = pr8(c, (uint16_t)(ev + (i >> 4)), (uint16_t)(i & 15));
        fprintf(stderr, "load psp=%04x env=%04x ip=%04x cs=%04x ss=%04x sp=%04x\n",
                psp, ev, ip, cs, ss, sp);
        {
            uint16_t m = 0x50;
            int steps = 0;
            while (steps++ < 12 && mcb_valid(d, m)) {
                fprintf(stderr, "  mcb@%04x sig=%c owner=%04x size=%04x next=%04x\n",
                        m, x86_read8(d->c, (uint32_t)m * 16),
                        mcb_owner(d, m), mcb_size(d, m), mcb_next(d, m));
                m = mcb_next(d, m);
            }
        }
        fprintf(stderr, "env bytes:");
        for (i = 0; i < 40; i++) fprintf(stderr, " %02x", b[i]);
        fprintf(stderr, "\n");
    }
    return 0;
}

/* ------------------------------------------------------------ reset ----- */

static void write_stub(dos *d, uint16_t off, const uint8_t *b, int n) {
    pw(d->c, ROSETTA_ROM_SEG, off, b, n);
}

void dos_reset(dos *d) {
    x86 *c = d->c;
    int i;
    static const uint8_t i21[] = { 0xCD, 0xE4, 0xCF };
    static const uint8_t i20[] = { 0xCD, 0xE5, 0xCF };
    static const uint8_t i2f[] = { 0xCD, 0xE6, 0xCF };
    static const uint8_t hlt[] = { 0xF4 };
    static const uint8_t iret[] = { 0xCF };
    static const uint8_t crit[] = { 0xB0, 0x02, 0xCF };
    static const uint8_t retf[] = { 0xCB };

    write_stub(d, ROSETTA_ROM_INT21, i21, 3);
    write_stub(d, ROSETTA_ROM_INT20, i20, 3);
    write_stub(d, ROSETTA_ROM_INT2F, i2f, 3);
    memset(d->msg_seg, 0, sizeof d->msg_seg);
    memset(d->msg_off, 0, sizeof d->msg_off);
    write_stub(d, ROSETTA_ROM_TERM, hlt, 1);
    write_stub(d, ROSETTA_ROM_CTRLBRK, iret, 1);
    write_stub(d, ROSETTA_ROM_CRITERR, crit, 3);
    write_stub(d, (uint16_t)(ROSETTA_ROM_CRITERR + 4), retf, 1);

    x86_write16(c, 0x20 * 4, ROSETTA_ROM_INT20);
    x86_write16(c, 0x20 * 4 + 2, ROSETTA_ROM_SEG);
    x86_write16(c, 0x21 * 4, ROSETTA_ROM_INT21);
    x86_write16(c, 0x21 * 4 + 2, ROSETTA_ROM_SEG);
    x86_write16(c, 0x22 * 4, ROSETTA_ROM_TERM);
    x86_write16(c, 0x22 * 4 + 2, ROSETTA_ROM_SEG);
    x86_write16(c, 0x23 * 4, ROSETTA_ROM_CTRLBRK);
    x86_write16(c, 0x23 * 4 + 2, ROSETTA_ROM_SEG);
    x86_write16(c, 0x2f * 4, ROSETTA_ROM_INT2F);
    x86_write16(c, 0x2f * 4 + 2, ROSETTA_ROM_SEG);
    x86_write16(c, 0x24 * 4, ROSETTA_ROM_CRITERR);
    x86_write16(c, 0x24 * 4 + 2, ROSETTA_ROM_SEG);

    /* device headers: 18 bytes each, spaced 0x12 */
    {
        struct { uint16_t off; uint16_t next; uint16_t attr; const char nm[8]; } dv[] = {
            { DOSD_DEVNULL,             0,               0x8004, { 'N','U','L',' ',' ',' ',' ',' ' } },
            { (uint16_t)(DOSD_DEVNULL + 0x12), DOSD_DEVNULL,     0x8003, { 'A','U','X',' ',' ',' ',' ',' ' } },
            { (uint16_t)(DOSD_DEVNULL + 0x24), DOSD_DEVNULL + 0x12, 0x8002, { 'P','R','N',' ',' ',' ',' ',' ' } },
            { DOSD_DEVCON,              DOSD_DEVNULL + 0x24, 0x8013, { 'C','O','N',' ',' ',' ',' ',' ' } },
            { (uint16_t)(DOSD_DEVCON + 0x12), 0,            0x8008, { 'C','L','O','C','K','$',' ',' ' } },
        };
        for (i = 0; i < 5; i++) {
            uint8_t h[18];
            memset(h, 0, sizeof h);
            h[0] = (uint8_t)dv[i].next;
            h[1] = (uint8_t)(dv[i].next >> 8);
            h[2] = (uint8_t)(ROSETTA_ROM_SEG);
            h[3] = (uint8_t)(ROSETTA_ROM_SEG >> 8);
            h[4] = (uint8_t)dv[i].attr;
            h[5] = (uint8_t)(dv[i].attr >> 8);
            h[6] = (uint8_t)(ROSETTA_ROM_CRITERR + 4);   /* strategy = RETF stub */
            h[7] = (uint8_t)((ROSETTA_ROM_CRITERR + 4) >> 8);
            h[8] = h[6];
            h[9] = h[7];
            memcpy(h + 10, dv[i].nm, 8);
            pw(c, ROSETTA_DOS_SEG, dv[i].off, h, 18);
        }
    }

    /* SysInitVars (inc/sysvar.inc, 71 bytes) at F000:0000 */
    {
        uint8_t s[80];
        memset(s, 0, sizeof s);
        /* +0 DPB chain */
        s[0] = (uint8_t)DOSD_DPB_A; s[1] = (uint8_t)(DOSD_DPB_A >> 8);
        s[2] = (uint8_t)ROSETTA_ROM_SEG; s[3] = (uint8_t)(ROSETTA_ROM_SEG >> 8);
        /* +4 SFT chain */
        s[4] = (uint8_t)DOSD_SFT; s[5] = (uint8_t)(DOSD_SFT >> 8);
        s[6] = (uint8_t)ROSETTA_ROM_SEG; s[7] = (uint8_t)(ROSETTA_ROM_SEG >> 8);
        /* +8 CLOCK device */
        s[8] = (uint8_t)(DOSD_DEVCON + 0x12); s[9] = 0;
        s[10] = (uint8_t)ROSETTA_ROM_SEG; s[11] = 0xF0;
        /* +12 CON device */
        s[12] = DOSD_DEVCON; s[13] = 0;
        s[14] = (uint8_t)ROSETTA_ROM_SEG; s[15] = 0xF0;
        /* +16 max sector size */
        s[16] = 0x00; s[17] = 0x02;
        /* +18 buffer info */
        s[18] = (uint8_t)DOSD_SCRATCH; s[19] = (uint8_t)(DOSD_SCRATCH >> 8);
        s[20] = (uint8_t)ROSETTA_ROM_SEG; s[21] = (uint8_t)(ROSETTA_ROM_SEG >> 8);
        /* +22 CDS */
        s[22] = (uint8_t)DOSD_CDS; s[23] = (uint8_t)(DOSD_CDS >> 8);
        s[24] = (uint8_t)ROSETTA_ROM_SEG; s[25] = (uint8_t)(ROSETTA_ROM_SEG >> 8);
        /* +26 FCB chain: none */
        /* +30 keep = 0 */
        s[32] = 2;                                 /* NUMIO: A: and C: */
        s[33] = DOS_CDS_ENTRIES;                   /* NCDS */
        /* +34 device list */
        s[34] = DOSD_DEVCON; s[35] = 0; s[36] = (uint8_t)ROSETTA_ROM_SEG; s[37] = 0xF0;
        /* +38 null attr */
        s[38] = 0x04; s[39] = 0x80;
        /* +40/+42 strategy/interrupt */
        s[40] = (uint8_t)(ROSETTA_ROM_CRITERR + 4); s[41] = (uint8_t)((ROSETTA_ROM_CRITERR + 4) >> 8);
        s[42] = s[40]; s[43] = s[41];
        memcpy(s + 44, "NUL     ", 8);
        s[53] = 0x00; s[54] = 0x01;                /* IBMDOS_SIZE */
        s[55] = (uint8_t)(ROSETTA_ROM_CRITERR + 4); s[56] = (uint8_t)((ROSETTA_ROM_CRITERR + 4) >> 8);
        s[57] = (uint8_t)ROSETTA_ROM_SEG; s[58] = 0xF0;
        /* +59 IFS: none */
        /* +63 BUFFERS */
        s[67] = 1;                                 /* boot drive A: */
        pw(c, ROSETTA_DOS_SEG, DOSD_SYVINITS, s, 71);
    }
    /* Buffinfo at DOSD_SCRATCH: EMS_mode = -1 */
    {
        uint8_t bi[16];
        memset(bi, 0, sizeof bi);
        bi[12] = 0xFF;
        pw(c, ROSETTA_DOS_SEG, DOSD_SCRATCH, bi, 16);
        { uint8_t z[256]; memset(z, 0, sizeof z);
          pw(c, ROSETTA_DOS_SEG, (uint16_t)(DOSD_SCRATCH + 0x100), z, 256); }
    }
    /* DPB for C: (host namespace, synthetic) */
    {
        uint8_t dpb[33];
        memset(dpb, 0, sizeof dpb);
        dpb[0] = 1;                                /* drive C=1 */
        dpb[1] = 1;
        dpb[2] = 0x00; dpb[3] = 0x02;              /* 512 */
        dpb[19] = 0x32; dpb[20] = 0xE0;            /* driver F000:E032 */
        dpb[21] = 0x00; dpb[22] = 0xF0;
        dpb[23] = 0xF8;
        dpb[24] = 0xFF;
        dpb[31] = 0xFF; dpb[32] = 0xFF;
        pw(c, ROSETTA_DOS_SEG, DOSD_DPB_C, dpb, 33);
    }
    /* CDS: A: and C: */
    {
        uint8_t cds[DOS_CDS_SIZE];
        memset(cds, 0, sizeof cds);
        memcpy(cds, "A:\\", 3);
        cds[67] = 0x00; cds[68] = 0x80;            /* flags: in use */
        cds[69] = (uint8_t)DOSD_DPB_A; cds[70] = (uint8_t)(DOSD_DPB_A >> 8);
        cds[71] = (uint8_t)ROSETTA_ROM_SEG; cds[72] = 0xF0;
        cds[75] = 3;                               /* end of assignment */
        pw(c, ROSETTA_DOS_SEG, DOSD_CDS, cds, DOS_CDS_SIZE);
        memset(cds, 0, sizeof cds);
        memcpy(cds, "C:\\", 3);
        cds[67] = 0x00; cds[68] = 0x80;
        cds[69] = (uint8_t)DOSD_DPB_C; cds[70] = (uint8_t)(DOSD_DPB_C >> 8);
        cds[71] = (uint8_t)ROSETTA_ROM_SEG; cds[72] = 0xF0;
        cds[75] = 3;
        pw(c, ROSETTA_DOS_SEG, (uint16_t)(DOSD_CDS + 2 * DOS_CDS_SIZE), cds,
           DOS_CDS_SIZE);
    }

    /* memory arenas: one free block 0x50..0x9FFF (conventional only).
     * A single block keeps allocations contiguous: env+program carve the
     * front, the SETBLOCK remainder of a shrunk program is one big hole
     * (two blocks would strand a 0xAB-para gap the far heap can't grow). */
    mcb_set(d, ARENA_SYS0, 'Z', 0, (uint16_t)(0xA000 - ARENA_SYS0 - 1));

    /* default handles: CON/AUX/PRN */
    memset(d->sft, 0, sizeof d->sft);
    for (i = 0; i < 5; i++) {
        d->sft[i].ref = 1;
        d->sft[i].kind = (uint8_t)(i < 3 ? SFT_CON : (i == 3 ? SFT_AUX : SFT_PRN));
        d->sft[i].mode = 2;
        snprintf(d->sft[i].path, sizeof d->sft[i].path, "%s",
                 i < 3 ? "CON" : (i == 3 ? "AUX" : "PRN"));
    }
    sft_sync(d);

    memset(d->fcb, 0, sizeof d->fcb);
    memset(d->frame, 0, sizeof d->frame);
    d->depth = 0;
    d->cur_psp = 0;
    d->last_exit = 0;
    d->exited = 0;
    d->resident = 0;
    d->dta_seg = 0;
    d->dta_off = 0x80;
    d->find.active = 0;
    d->line_active = 0;
    d->con_extended_pending = d->con_extended_scan = 0;
    d->verify = 0;
    d->ext_ax = 0;
    d->ext_class = d->ext_action = d->ext_loc = 0;
    d->temp_counter = 0;
    d->cur_drive = 2;          /* boot drive = C: (like a hard-disk DOS) */
    d->cwd[0][0] = 0;
    d->cwd[1][0] = 0;
    d->bpb_ok = 0;
    d->cache[0].valid = d->cache[1].valid = 0;
}

/* --------------------------------------------------------- lifecycle ---- */

dos *dos_create(rosetta_hal *h, x86 *c, bios *b) {
    dos *d = (dos *)h->alloc(h->ctx, sizeof(dos));
    if (!d) return NULL;
    memset(d, 0, sizeof *d);
    d->h = h;
    d->c = c;
    d->b = b;
    dos_reset(d);
    return d;
}

void dos_destroy(dos *d) {
    if (d) d->h->free(d->h->ctx, d);
}

int dos_exited(const dos *d) { return d->exited; }
uint8_t dos_exit_code(const dos *d) { return d->last_exit; }
int dos_exec_depth(const dos *d) { return d->depth; }
const char *dos_cwd(const dos *d, int drive) {
    if (drive < 0 || drive > 1) return "";
    return d->cwd[drive];
}
