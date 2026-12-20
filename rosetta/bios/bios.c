/* SPDX-License-Identifier: MIT */
/*
 * BIOS layer — real ROM stubs + native dispatch (see bios.h).
 *
 * Text output uses font8x8 (public domain) into the HAL RGB565 surface.
 * Mode 13h renders the A000:0000 framebuffer through the (DAC) palette.
 */
#include "bios.h"

#include <string.h>

#include "../third_party/font8x8/font8x8_basic.h"
#include "../third_party/font8x8/cp437_extended.h"

static const uint8_t *dos_glyph(uint8_t ch) {
    return ch < 128 ? (const uint8_t *)font8x8_basic[ch] : font8x8_cp437_extended[ch - 128];
}

/* ------------------------------------------------------------- ROM ------ */
/* Physical F000:xxxx — private dispatch vectors E0h-E3h, DOS E4h-E5h.
 * Layout documented in docs/PHASE0.md; these are real code bytes, not
 * fake addresses: guest `int 10h` fetches them through the IVT. */
#define ROM_SEG      0xF000
#define ROM_INT10    0xE000   /* CD E0 CF */
#define ROM_INT13    0xE003   /* CD E1 CF */
#define ROM_INT16    0xE006   /* CD E2 CF */
#define ROM_INT1A    0xE009   /* CD E3 CF */
#define ROM_INT21    0xE00C   /* CD E4 CF  (owned by dos.c, written there) */
#define ROM_INT20    0xE00F   /* CD E5 CF  (owned by dos.c) */
#define ROM_INT11    0xE012   /* B8 21 00 CF */
#define ROM_INT12    0xE016   /* B8 80 02 CF */
#define ROM_DPT      0xE01A   /* floppy diskette parameter table, 11 bytes */

#define BDA          0x400

enum { E_VIDEO = 0xE0, E_DISK, E_KBD, E_TIME };

/* EGA default palette, 6-bit RGB (exact for indices 0-15). */
static const uint8_t ega_rgb[16][3] = {
    { 0, 0, 0 },    { 0, 0, 42 },   { 0, 42, 0 },   { 0, 42, 42 },
    { 42, 0, 0 },   { 42, 0, 42 },  { 42, 21, 0 },  { 42, 42, 42 },
    { 21, 21, 21 },{ 21, 21, 63 }, { 21, 63, 21 }, { 21, 63, 63 },
    { 63, 21, 21 },{ 63, 21, 63 }, { 63, 63, 21 }, { 63, 63, 63 }
};

struct bios {
    rosetta_hal *h;
    x86 *c;
    int mode;              /* 3 = text, 0x13 = MCGA */
    int cols, rows;
    uint8_t page;
    uint8_t dac[768];      /* 256 x RGB, 6-bit */
    int dac_widx, dac_wreg, dac_phase;
    int dac_ridx, dac_rreg, dac_rphase;
    uint64_t key_prev;     /* previous HAL key mask */
    int waiting;           /* blocked on key read */
    uint64_t boot_ms;
    uint32_t tick_base;    /* INT 1Ah set-offset */
    uint8_t rtc_base_sec;  /* AH=05 set */
    int rtc_date_set;
};

/* ------------------------------------------------------------ utils ---- */

static void ivt_set(x86 *c, uint8_t vec, uint16_t off, uint16_t seg) {
    x86_write16(c, (uint32_t)vec * 4, off);
    x86_write16(c, (uint32_t)vec * 4 + 2, seg);
}

static void rom_bytes(x86 *c, uint16_t off, const uint8_t *b, int n) {
    uint32_t phys = ((uint32_t)ROM_SEG << 4) + off;
    int i;
    for (i = 0; i < n; i++) x86_write8(c, phys + i, b[i]);
}

/* Write flags both live and into the stacked IRET frame (SS:SP+4) so the
 * stub's IRET delivers CF/ZF to the caller.  All native BIOS/DOS vectors
 * are reached through a real `int` (frame present). */
static void ret_flags(x86 *c, uint16_t f) {
    uint16_t offset = (uint16_t)(c->r[R_SP] + 4);
    uint16_t saved = x86_read16_seg(c, S_SS, offset);
    /* The INT instruction cleared live IF/TF on entry; preserve the caller's
     * saved values while reporting the service's CF/ZF and other results. */
    f = (uint16_t)((f & ~(F_IF | F_TF)) | (saved & (F_IF | F_TF)));
    c->flags = f;
    x86_write16_seg(c, S_SS, offset, f);
}

static int block_key(x86 *c) {
    c->ip = (uint16_t)(c->ip - 2);   /* re-execute the `int` later */
    return BIOS_BLOCKED;
}

/* ---------------------------------------------------------- palette ---- */

static void dac_defaults(bios *b) {
    int i;
    static const uint8_t lvl[6] = { 0, 12, 25, 38, 51, 63 };
    memcpy(b->dac, ega_rgb, 48);
    for (i = 16; i < 32; i++) {             /* gray ramp (approx.) */
        uint8_t v = (uint8_t)((i - 16) * 63 / 15);
        b->dac[i * 3] = b->dac[i * 3 + 1] = b->dac[i * 3 + 2] = v;
    }
    for (i = 32; i < 248; i++) {            /* 6x6x6 cube (approx.) */
        int k = i - 32;
        b->dac[i * 3] = lvl[k / 36];
        b->dac[i * 3 + 1] = lvl[(k / 6) % 6];
        b->dac[i * 3 + 2] = lvl[k % 6];
    }
    for (i = 248; i < 256; i++) {           /* top grays */
        uint8_t v = (uint8_t)((i - 248) * 63 / 7);
        b->dac[i * 3] = b->dac[i * 3 + 1] = b->dac[i * 3 + 2] = v;
    }
    b->dac_widx = b->dac_wreg = b->dac_phase = 0;
    b->dac_ridx = b->dac_rreg = b->dac_rphase = 0;
}

/* ---------------------------------------------------------- keymap ----- */

typedef struct { uint64_t mask; uint8_t scan; uint8_t ascii; } keymap_t;

static const keymap_t keymap[] = {
    { 1ull << RK_UP,    0x48, 0x00 }, { 1ull << RK_DOWN,  0x50, 0x00 },
    { 1ull << RK_LEFT,  0x4B, 0x00 }, { 1ull << RK_RIGHT, 0x4D, 0x00 },
    { 1ull << RK_SOFT1, 0x3B, 0x00 }, { 1ull << RK_SOFT2, 0x3C, 0x00 },
    { 1ull << RK_SELECT,0x1C, 0x0D }, { 1ull << RK_BACK,  0x01, 0x1B },
    { 1ull << RK_0, 0x0B, '0' }, { 1ull << RK_1, 0x02, '1' },
    { 1ull << RK_2, 0x03, '2' }, { 1ull << RK_3, 0x04, '3' },
    { 1ull << RK_4, 0x05, '4' }, { 1ull << RK_5, 0x06, '5' },
    { 1ull << RK_6, 0x07, '6' }, { 1ull << RK_7, 0x08, '7' },
    { 1ull << RK_8, 0x09, '8' }, { 1ull << RK_9, 0x0A, '9' },
    { 1ull << RK_STAR,  0x37, '*' }, { 1ull << RK_HASH, 0x35, '#' },
    { 1ull << RK_SPACE, 0x39, ' ' }, { 1ull << RK_ENTER, 0x1C, 0x0D },
    { 1ull << RK_A, 0x1E, 'a' }, { 1ull << RK_B, 0x30, 'b' },
    { 1ull << RK_C, 0x2E, 'c' }, { 1ull << RK_D, 0x20, 'd' },
    { 1ull << RK_E, 0x12, 'e' }, { 1ull << RK_F, 0x21, 'f' },
    { 1ull << RK_G, 0x22, 'g' }, { 1ull << RK_H, 0x23, 'h' },
    { 1ull << RK_I, 0x17, 'i' }, { 1ull << RK_J, 0x24, 'j' },
    { 1ull << RK_K, 0x25, 'k' }, { 1ull << RK_L, 0x26, 'l' },
    { 1ull << RK_M, 0x32, 'm' }, { 1ull << RK_N, 0x31, 'n' },
    { 1ull << RK_O, 0x18, 'o' }, { 1ull << RK_P, 0x19, 'p' },
    { 1ull << RK_Q, 0x10, 'q' }, { 1ull << RK_R, 0x13, 'r' },
    { 1ull << RK_S, 0x1F, 's' }, { 1ull << RK_T, 0x14, 't' },
    { 1ull << RK_U, 0x16, 'u' }, { 1ull << RK_V, 0x2F, 'v' },
    { 1ull << RK_W, 0x11, 'w' }, { 1ull << RK_X, 0x2D, 'x' },
    { 1ull << RK_Y, 0x15, 'y' }, { 1ull << RK_Z, 0x2C, 'z' },
};

static void kbd_push(bios *b, uint8_t scan, uint8_t ascii) {
    x86 *c = b->c;
    uint16_t head = x86_read16(c, BDA + 0x1A);
    uint16_t tail = x86_read16(c, BDA + 0x1C);
    uint16_t next = (uint16_t)(tail + 2);
    if (next >= BDA + 0x3E) next = BDA + 0x1E;   /* 16-word ring */
    if (next == head) return;                    /* full: drop */
    x86_write16(c, tail, (uint16_t)(scan << 8 | ascii));
    x86_write16(c, BDA + 0x1C, next);
}

void bios_poll(bios *b) {
    rosetta_hal *h = b->h;
    uint64_t now = h->input_poll ? h->input_poll(h->ctx) : 0;
    uint64_t pressed = now & ~b->key_prev;
    int i;
    if (pressed) {
        for (i = 0; i < (int)(sizeof keymap / sizeof keymap[0]); i++)
            if (pressed & keymap[i].mask)
                kbd_push(b, keymap[i].scan, keymap[i].ascii);
        if (b->waiting) b->waiting = 0;
    }
    b->key_prev = now;
    if (h->key_read) {
        uint16_t key;
        for (;;) {
            uint16_t head = x86_read16(b->c, BDA + 0x1A);
            uint16_t tail = x86_read16(b->c, BDA + 0x1C);
            uint16_t next = (uint16_t)(tail + 2);
            if (next >= BDA + 0x3E) next = BDA + 0x1E;
            if (next == head || !h->key_read(h->ctx, &key)) break;
            kbd_push(b, (uint8_t)(key >> 8), (uint8_t)key);
            b->waiting = 0;
        }
    }
}

int bios_waiting(const bios *b) { return b->waiting; }

/* ---------------------------------------------------------- text IO ---- */

static uint32_t text_phys(bios *b) {
    return 0xB8000u + (uint32_t)b->page * 0x1000u;
}

static void cursor_get(bios *b, int *row, int *col) {
    uint16_t v = x86_read16(b->c, BDA + 0x50 + b->page * 2);
    *row = (v >> 8) & 0xFF;
    *col = v & 0xFF;
}
static void cursor_set(bios *b, int row, int col) {
    if (row < 0) row = 0;
    if (col < 0) col = 0;
    x86_write16(b->c, BDA + 0x50 + b->page * 2,
                (uint16_t)((row << 8) | col));
}

static void scroll_up(bios *b, int t, int l, int d, int r, uint8_t attr) {
    x86 *c = b->c;
    uint32_t base = text_phys(b);
    int row, col;
    if (t < 0 || d >= b->rows || l < 0 || r >= b->cols || t > d || l > r)
        return;
    for (row = t; row < d; row++)
        for (col = l; col <= r; col++) {
            uint32_t src = base + (uint32_t)(((row + 1) * b->cols + col) * 2);
            uint32_t dst = base + (uint32_t)((row * b->cols + col) * 2);
            x86_write8(c, dst, x86_read8(c, src));
            x86_write8(c, dst + 1, x86_read8(c, src + 1));
        }
    for (col = l; col <= r; col++) {
        uint32_t dst = base + (uint32_t)((d * b->cols + col) * 2);
        x86_write8(c, dst, ' ');
        x86_write8(c, dst + 1, attr);
    }
}

static void scroll_down(bios *b, int t, int l, int d, int r, uint8_t attr) {
    x86 *c = b->c;
    uint32_t base = text_phys(b);
    int row, col;
    if (t < 0 || d >= b->rows || l < 0 || r >= b->cols || t > d || l > r)
        return;
    for (row = d; row > t; row--)
        for (col = l; col <= r; col++) {
            uint32_t src = base + (uint32_t)(((row - 1) * b->cols + col) * 2);
            uint32_t dst = base + (uint32_t)((row * b->cols + col) * 2);
            x86_write8(c, dst, x86_read8(c, src));
            x86_write8(c, dst + 1, x86_read8(c, src + 1));
        }
    for (col = l; col <= r; col++) {
        uint32_t dst = base + (uint32_t)((t * b->cols + col) * 2);
        x86_write8(c, dst, ' ');
        x86_write8(c, dst + 1, attr);
    }
}

static void gfx_draw_char(bios *b, int col, int row, uint8_t ch, uint8_t color) {
    /* Mode 13h teletype: draw an 8x8 glyph at pixel (col*8, row*8). */
    x86 *c = b->c;
    const uint8_t *glyph = dos_glyph(ch);
    int y, x;
    uint32_t origin = 0xA0000u + (uint32_t)row * 8u * 320u + (uint32_t)col * 8u;
    for (y = 0; y < 8; y++) {
        uint8_t bits = glyph[y];
        for (x = 0; x < 8; x++)
            if (bits & (uint8_t)(1u << x))
                x86_write8(c, origin + (uint32_t)y * 320u + (uint32_t)x, color);
    }
}

static void cursor_advance(bios *b, int gfx_color) {
    int row, col;
    cursor_get(b, &row, &col);
    col++;
    if (col >= b->cols) {
        col = 0;
        row++;
    }
    if (row >= b->rows) {
        if (b->mode == 0x13) {
            /* scroll the 320x200 framebuffer up one 8-pixel cell */
            x86 *c = b->c;
            int i;
            for (i = 8 * 320; i < 200 * 320; i++)
                x86_write8(c, 0xA0000u + (uint32_t)(i - 8 * 320),
                           x86_read8(c, 0xA0000u + (uint32_t)i));
            for (i = 192 * 320; i < 200 * 320; i++)
                x86_write8(c, 0xA0000u + (uint32_t)i, 0);
            row = b->rows - 1;
        } else {
            scroll_up(b, 0, 0, b->rows - 1, b->cols - 1, 0x07);
            row = b->rows - 1;
        }
    }
    cursor_set(b, row, col);
    (void)gfx_color;
}

void bios_putc(bios *b, uint8_t ch) {
    int row, col;
    switch (ch) {
    case '\r':
        cursor_get(b, &row, &col);
        cursor_set(b, row, 0);
        return;
    case '\n':
        cursor_get(b, &row, &col);
        row++;
        if (row >= b->rows) {
            if (b->mode == 0x13) {
                scroll_up(b, 0, 0, 0, 0, 0); /* handled below via advance */
                row = b->rows - 1;
            } else {
                scroll_up(b, 0, 0, b->rows - 1, b->cols - 1, 0x07);
                row = b->rows - 1;
            }
        }
        cursor_set(b, row, col);
        return;
    case '\b':
        cursor_get(b, &row, &col);
        if (col > 0) cursor_set(b, row, col - 1);
        return;
    case '\a':
        return; /* bell: audio hook later */
    default:
        break;
    }
    cursor_get(b, &row, &col);
    if (b->mode == 0x13) {
        gfx_draw_char(b, col, row, ch, 0x0F);
        cursor_advance(b, 0x0F);
    } else {
        uint32_t a = text_phys(b) + (uint32_t)(row * b->cols + col) * 2;
        x86_write8(b->c, a, ch);
        x86_write8(b->c, a + 1, 0x07);
        cursor_advance(b, 0x07);
    }
}

void bios_puts(bios *b, const char *s) {
    while (*s) bios_putc(b, (uint8_t)*s++);
}

/* ---------------------------------------------------------- INT 10h ---- */

static void int10(bios *b, x86 *c) {
    uint8_t ah = (uint8_t)(c->r[R_AX] >> 8);
    uint8_t al = (uint8_t)c->r[R_AX];
    int row, col;

    switch (ah) {
    case 0x00: /* set video mode */
        b->mode = al & 0x7F;
        if (b->mode == 0x13) {
            b->cols = 40; b->rows = 25;
            if (!(al & 0x80)) {
                int i;
                for (i = 0; i < 320 * 200; i++) x86_write8(c, 0xA0000u + i, 0);
            }
            x86_write8(c, BDA + 0x49, al);
            x86_write16(c, BDA + 0x4A, 40);
            x86_write16(c, BDA + 0x4C, 0xFA00);
        } else {
            b->mode = 3;
            b->cols = 80; b->rows = 25;
            if (!(al & 0x80)) {
                int i;
                for (i = 0; i < 8 * 4096; i++)
                    x86_write8(c, 0xB8000u + (uint32_t)i, (i & 1) ? 0x07 : ' ');
            }
            x86_write8(c, BDA + 0x49, 3);
            x86_write16(c, BDA + 0x4A, 80);
            x86_write16(c, BDA + 0x4C, 0x1000);
        }
        { int i; for (i = 0; i < 8; i++) x86_write16(c, BDA + 0x50 + i * 2, 0); }
        b->page = 0;
        x86_write8(c, BDA + 0x62, 0);
        return;

    case 0x01: /* cursor shape */
        x86_write16(c, BDA + 0x60, c->r[R_CX]);
        return;
    case 0x02: { /* set cursor on the page in BH */
        uint8_t page = (uint8_t)(c->r[R_BX] >> 8) & 7;
        x86_write16(c, BDA + 0x50 + page * 2, c->r[R_DX]);
        return;
    }
    case 0x03: { /* get cursor position and shape for page BH */
        uint8_t page = (uint8_t)(c->r[R_BX] >> 8) & 7;
        c->r[R_CX] = x86_read16(c, BDA + 0x60);
        c->r[R_DX] = x86_read16(c, BDA + 0x50 + page * 2);
        return;
    }
    case 0x05: /* select page (page 0 only; others alias) */
        b->page = al & 7;
        x86_write8(c, BDA + 0x62, b->page);
        return;
    case 0x06: case 0x07: { /* scroll window up/down, AL=0 clears */
        int top = (c->r[R_CX] >> 8) & 0xff, left = c->r[R_CX] & 0xff;
        int bottom = (c->r[R_DX] >> 8) & 0xff, right = c->r[R_DX] & 0xff;
        int lines;
        if (top >= b->rows || left >= b->cols || top > bottom || left > right) return;
        if (bottom >= b->rows) bottom = b->rows - 1;
        if (right >= b->cols) right = b->cols - 1;
        lines = al;
        if (!lines || lines > bottom - top + 1) lines = bottom - top + 1;
        while (lines--) {
            if (ah == 0x06) scroll_up(b, top, left, bottom, right, (uint8_t)(c->r[R_BX] >> 8));
            else scroll_down(b, top, left, bottom, right, (uint8_t)(c->r[R_BX] >> 8));
        }
        return;
    }
    case 0x08: /* read char+attr */
        cursor_get(b, &row, &col);
        {
            uint32_t a = text_phys(b) + (uint32_t)(row * b->cols + col) * 2;
            if (b->mode == 0x13) {
                c->r[R_AX] = x86_read8(c, 0xA0000u + (uint32_t)row * 8 * 320 + (uint32_t)col * 8);
            } else {
                c->r[R_AX] = (uint16_t)(x86_read8(c, a) |
                                        (x86_read8(c, a + 1) << 8));
            }
        }
        return;
    case 0x09: case 0x0A: { /* AL=character, CX=count, BL=attribute */
        unsigned i, n = c->r[R_CX];
        uint8_t page = (uint8_t)(c->r[R_BX] >> 8) & 7;
        uint8_t attr = (uint8_t)c->r[R_BX];
        uint16_t pos = x86_read16(c, BDA + 0x50 + page * 2);
        row = pos >> 8; col = pos & 0xff;
        for (i = 0; i < n; i++) {
            unsigned cell = (unsigned)(row * b->cols + col) + i;
            unsigned rr = cell / (unsigned)b->cols;
            unsigned cc = cell % (unsigned)b->cols;
            if (rr >= (unsigned)b->rows) break;
            if (b->mode == 0x13) {
                gfx_draw_char(b, (int)cc, (int)rr, al, attr);
            } else {
                uint32_t a = 0xB8000u + (uint32_t)page * 0x1000u + cell * 2;
                x86_write8(c, a, al);
                if (ah == 0x09) x86_write8(c, a + 1, attr);
            }
        }
        return;
    }
    case 0x0B: return;                       /* background color: accepted */
    case 0x0C: {                             /* write pixel */
        uint16_t x = c->r[R_CX], y = c->r[R_DX];
        if (b->mode == 0x13 && x < 320 && y < 200) {
            uint32_t a = 0xA0000u + (uint32_t)y * 320 + x;
            if (al & 0x80) x86_write8(c, a, (uint8_t)(x86_read8(c, a) ^ al));
            else x86_write8(c, a, al);
        }
        return;
    }
    case 0x0D: {                             /* read pixel */
        uint16_t x = c->r[R_CX], y = c->r[R_DX];
        uint8_t v = 0;
        if (b->mode == 0x13 && x < 320 && y < 200)
            v = x86_read8(c, 0xA0000u + (uint32_t)y * 320 + x);
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | v);
        return;
    }
    case 0x0E: bios_putc(b, al); return;     /* teletype */
    case 0x0F:                               /* get mode: AL=mode, AH=cols */
        c->r[R_AX] = (uint16_t)((b->cols << 8) | (b->mode & 0x7F));
        c->r[R_BX] = (uint16_t)((c->r[R_BX] & 0x00FF) | ((uint16_t)b->page << 8));
        return;
    case 0x10: /* palette / DAC */
        switch (al) {
        case 0x10: { /* set DAC register: BX index, DH=G CH=R CL=B */
            int idx = c->r[R_BX] & 0xFF;
            b->dac[idx * 3] = (c->r[R_CX] >> 8) & 0x3F;
            b->dac[idx * 3 + 1] = (c->r[R_DX] >> 8) & 0x3F;
            b->dac[idx * 3 + 2] = c->r[R_CX] & 0x3F;
            return;
        }
        case 0x12: { /* set DAC block: BX=start, CX=count, ES:DX table */
            int start = c->r[R_BX] & 0xFF;
            uint32_t t = x86_phys(c->seg[S_ES], c->r[R_DX]);
            int i, n = c->r[R_CX] & 0xFF;
            for (i = 0; i < n && start + i < 256; i++)
                memcpy(&b->dac[(start + i) * 3], &c->mem[t + i * 3], 3);
            return;
        }
        case 0x15: { /* read DAC: BX index → DH G, CH R, CL B */
            int idx = c->r[R_BX] & 0xFF;
            c->r[R_CX] = (uint16_t)((b->dac[idx * 3] << 8) | b->dac[idx * 3 + 2]);
            c->r[R_DX] = (uint16_t)((b->dac[idx * 3 + 1] << 8) | (c->r[R_DX] & 0xFF));
            return;
        }
        default: return;
        }
    case 0x11: return;                       /* fonts: 8x8 stays */
    case 0x1A:                               /* video combination */
        if (al == 0x00) { /* get display combination: VGA color, no second adapter */
            c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xff00) | 0x1a);
            c->r[R_BX] = 0x0008;
        }
        return;
    case 0x12: case 0x1B: case 0x1C: default:
        return;                              /* unimplemented fn: no-op */
    }
}

/* ---------------------------------------------------------- INT 13h ---- */

static int chs_to_lba(int cyl, int head, int sect, uint32_t *lba) {
    if (cyl >= 80 || head >= 2 || sect < 1 || sect > 18) return -1;
    *lba = (uint32_t)((cyl * 2 + head) * 18 + (sect - 1));
    return 0;
}

static void int13(bios *b, x86 *c) {
    uint8_t ah = (uint8_t)(c->r[R_AX] >> 8);
    uint8_t al = (uint8_t)c->r[R_AX];
    uint16_t base = c->flags;
    int ok = 1;
    uint8_t status = 0;

    switch (ah) {
    case 0x00: /* reset */
        c->r[R_AX] = 0;
        break;
    case 0x01: /* last status */
        c->r[R_AX] = 0;
        break;
    case 0x02: case 0x03: {                  /* read/write sectors */
        uint8_t count = al;
        uint8_t cyl = (uint8_t)((c->r[R_CX] >> 8) & 0xFF);
        uint8_t sect = (uint8_t)(c->r[R_CX] & 0x3F);
        uint8_t head = (uint8_t)((c->r[R_DX] >> 8) & 0xFF);
        uint8_t drive = (uint8_t)(c->r[R_DX] & 0xFF);
        uint32_t phys = x86_phys(c->seg[S_ES], c->r[R_BX]);
        uint8_t done = 0;
        int i;

        if (drive != 0) { ok = 0; status = 0x80; /* no such drive */ }
        else if (count == 0) { ok = 0; status = 0x01; }
        for (i = 0; ok && i < count; i++) {
            uint32_t lba;
            int sc = sect + i;
            int cy = cyl + sc / 18;
            sc = sc % 18 + 1;
            if (chs_to_lba(cy, head, sc, &lba) != 0) { ok = 0; status = 0x04; break; }
            if (ah == 0x02) {
                if (b->h->storage_read(b->h->ctx, lba, 1, &c->mem[phys]) != 0) {
                    ok = 0; status = 0x04;
                }
            } else {
                if (b->h->storage_write(b->h->ctx, lba, 1, &c->mem[phys]) != 0) {
                    ok = 0; status = 0x03; /* write protected */
                }
            }
            phys += 512;
            done++;
        }
        if (ok) c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | count);
        else c->r[R_AX] = (uint16_t)((status << 8) | done);
        break;
    }
    case 0x08: /* drive parameters (floppy A:) */
        if ((c->r[R_DX] & 0xFF) != 0) {
            c->r[R_AX] = 0x8000;
            ok = 0;
        } else {
            c->r[R_AX] = 0;
            c->r[R_CX] = (uint16_t)(79 << 8 | 18);   /* CH=79, CL=18 */
            c->r[R_DX] = (uint16_t)(1 << 8 | 1);     /* DH=1 head, DL=1 drive */
            c->seg[S_ES] = ROM_SEG;
            c->r[R_DI] = ROM_DPT;
            c->r[R_BX] = 0x0004;                     /* 1.44M drive type */
        }
        break;
    case 0x15: /* drive type */
        if ((c->r[R_DX] & 0xFF) == 0) c->r[R_AX] = 0x0100; /* no change line */
        else c->r[R_AX] = 0;
        break;
    case 0x16: /* media change */
        c->r[R_AX] = 0;
        break;
    case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x48:
        ok = 0; status = 0x01;                 /* no EDD/LBA on this machine */
        break;
    default:
        ok = 0; status = 0x01;
        break;
    }
    if (ok) ret_flags(c, (uint16_t)(base & ~F_CF));
    else    ret_flags(c, (uint16_t)(base | F_CF));
}

/* ---------------------------------------------------------- INT 16h ---- */

static int kbd_has_key(x86 *c) {
    return x86_read16(c, BDA + 0x1A) != x86_read16(c, BDA + 0x1C);
}

static int kbd_peek(x86 *c, uint16_t *out) {
    uint16_t head = x86_read16(c, BDA + 0x1A);
    if (head == x86_read16(c, BDA + 0x1C)) return -1;
    *out = x86_read16(c, head);
    return 0;
}

static void kbd_pop(x86 *c, uint16_t *out) {
    uint16_t head = x86_read16(c, BDA + 0x1A);
    if (out) *out = x86_read16(c, head);
    head = (uint16_t)(head + 2);
    if (head >= BDA + 0x3E) head = BDA + 0x1E;
    x86_write16(c, BDA + 0x1A, head);
}

static void int16(bios *b, x86 *c) {
    uint8_t ah = (uint8_t)(c->r[R_AX] >> 8);
    uint16_t key;
    uint16_t base = c->flags;

    switch (ah) {
    case 0x00: case 0x10:
        if (!kbd_has_key(c)) { b->waiting = 1; block_key(c); return; }
        kbd_pop(c, &key);
        c->r[R_AX] = key;
        b->waiting = 0;
        return;
    case 0x01: case 0x11: {
        uint16_t f = base;
        if (!kbd_has_key(c)) f |= F_ZF;
        else {
            f &= (uint16_t)~F_ZF;
            if (kbd_peek(c, &key) == 0) c->r[R_AX] = key;
        }
        ret_flags(c, f);
        return;
    }
    case 0x02: /* shift flags */
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | x86_read8(c, BDA + 0x17));
        return;
    case 0x05:                                 /* store key: accepted */
        kbd_push(b, (uint8_t)(c->r[R_CX] >> 8), (uint8_t)c->r[R_CX]);
        return;
    default:
        ret_flags(c, (uint16_t)(base | F_CF));
        return;
    }
}

/* ---------------------------------------------------------- INT 1Ah ---- */

static uint32_t bios_tick_count(bios *b) {
    uint64_t ms = b->h->ticks_ms(b->h->ctx) - b->boot_ms;
    return (uint32_t)((ms * 1000) / 54925);   /* 18.2065 Hz */
}

static void int1a(bios *b, x86 *c) {
    uint8_t ah = (uint8_t)(c->r[R_AX] >> 8);
    uint16_t base = c->flags;

    switch (ah) {
    case 0x00: {
        uint32_t t = bios_tick_count(b) + b->tick_base;
        c->r[R_CX] = (uint16_t)(t >> 16);
        c->r[R_DX] = (uint16_t)t;
        c->r[R_AX] = (uint16_t)((c->r[R_AX] & 0xFF00) | (x86_read8(c, BDA + 0x70) & 0xFF));
        return;
    }
    case 0x01:
        b->tick_base = ((uint32_t)c->r[R_CX] << 16) | c->r[R_DX];
        b->tick_base -= bios_tick_count(b);
        return;
    case 0x02: { /* RTC time — synthesized from monotonic clock (no RTC in HAL) */
        uint64_t sec = 12 * 3600 + (b->h->ticks_ms(b->h->ctx) - b->boot_ms) / 1000
                       + b->rtc_base_sec;
        sec %= 86400;
        c->r[R_CX] = (uint16_t)(((sec / 3600) << 8) | ((sec / 60) % 60));
        c->r[R_DX] = (uint16_t)(((sec % 60) << 8) | 0x00);
        ret_flags(c, (uint16_t)(base & ~F_CF));
        return;
    }
    case 0x03:
        b->rtc_base_sec = 0;
        ret_flags(c, (uint16_t)(base & ~F_CF));
        return;
    case 0x04: /* date: fixed 2026-12-17 (no RTC in HAL) */
        c->r[R_CX] = 0x2026;                   /* century BCD, year BCD */
        c->r[R_DX] = 0x1217;                   /* month BCD, day BCD */
        ret_flags(c, (uint16_t)(base & ~F_CF));
        return;
    case 0x05:
        ret_flags(c, (uint16_t)(base & ~F_CF));
        return;
    default:
        ret_flags(c, (uint16_t)(base | F_CF));
        return;
    }
}

/* ------------------------------------------------------------ ports ---- */

void bios_port_out(bios *b, uint16_t port, uint16_t val, int size) {
    (void)size;
    if (port == 0x3C8) {
        b->dac_wreg = val & 0xFF;
        b->dac_phase = 0;
    } else if (port == 0x3C9) {
        b->dac[b->dac_wreg * 3 + b->dac_phase] = val & 0x3F;
        if (++b->dac_phase == 3) { b->dac_phase = 0; b->dac_wreg++; }
    } else if (port == 0x3C7) {
        b->dac_rreg = val & 0xFF;
        b->dac_rphase = 0;
    } else if (port == 0x3DA || port == 0x3D4 || port == 0x3D5 ||
               port == 0x3C0 || port == 0x3C1 || port == 0x3C2 ||
               port == 0x3C5 || port == 0x3CE || port == 0x3CF) {
        /* status/CRTC/misc registers accepted and ignored */
    }
}

uint16_t bios_port_in(bios *b, uint16_t port, int size) {
    (void)size;
    if (port == 0x3C9) {
        uint16_t v = b->dac[b->dac_rreg * 3 + b->dac_rphase] & 0x3F;
        if (++b->dac_rphase == 3) { b->dac_rphase = 0; b->dac_rreg++; }
        return v;
    }
    if (port == 0x3DA || port == 0x3BA) return 0x08; /* not in retrace */
    return 0xFF;
}

/* ------------------------------------------------------- lifecycle ----- */

bios *bios_create(rosetta_hal *h, x86 *c) {
    bios *b = (bios *)h->alloc(h->ctx, sizeof(bios));
    if (!b) return NULL;
    memset(b, 0, sizeof *b);
    b->h = h;
    b->c = c;
    b->mode = 3;
    b->cols = 80;
    b->rows = 25;
    b->boot_ms = h->ticks_ms(h->ctx);
    dac_defaults(b);
    return b;
}

void bios_destroy(bios *b) {
    if (b) b->h->free(b->h->ctx, b);
}

void bios_reset(bios *b) {
    static const uint8_t i10[] = { 0xCD, 0xE0, 0xCF };
    static const uint8_t i13[] = { 0xCD, 0xE1, 0xCF };
    static const uint8_t i16[] = { 0xCD, 0xE2, 0xCF };
    static const uint8_t i1a[] = { 0xCD, 0xE3, 0xCF };
    static const uint8_t i11[] = { 0xB8, 0x21, 0x00, 0xCF };   /* mov ax,0021h; iret */
    static const uint8_t i12[] = { 0xB8, 0x80, 0x02, 0xCF };   /* mov ax,0280h; iret */
    static const uint8_t dpt[11] = { 0xAF, 0x02, 0x12, 0x1B, 0xFF, 0x6C,
                                     0x0F, 0x08, 0x00, 0x54, 0x00 };
    x86 *c = b->c;
    int i;

    rom_bytes(c, ROM_INT10, i10, 3);
    rom_bytes(c, ROM_INT13, i13, 3);
    rom_bytes(c, ROM_INT16, i16, 3);
    rom_bytes(c, ROM_INT1A, i1a, 3);
    rom_bytes(c, ROM_INT11, i11, 4);
    rom_bytes(c, ROM_INT12, i12, 4);
    rom_bytes(c, ROM_DPT, dpt, 11);

    ivt_set(c, 0x10, ROM_INT10, ROM_SEG);
    ivt_set(c, 0x11, ROM_INT11, ROM_SEG);
    ivt_set(c, 0x12, ROM_INT12, ROM_SEG);
    ivt_set(c, 0x13, ROM_INT13, ROM_SEG);
    ivt_set(c, 0x16, ROM_INT16, ROM_SEG);
    ivt_set(c, 0x1A, ROM_INT1A, ROM_SEG);

    /* BDA */
    x86_write16(c, BDA + 0x10, 0x0021);       /* equipment: color 80x25, 1 floppy */
    x86_write16(c, BDA + 0x13, 640);          /* KB of conventional memory */
    x86_write8(c,  BDA + 0x17, 0);            /* shift flags */
    x86_write16(c, BDA + 0x1A, BDA + 0x1E);   /* kbd head */
    x86_write16(c, BDA + 0x1C, BDA + 0x1E);   /* kbd tail */
    x86_write16(c, BDA + 0x80, BDA + 0x1E);   /* buffer start */
    x86_write16(c, BDA + 0x82, BDA + 0x3E);   /* buffer end */
    x86_write8(c,  BDA + 0x49, 3);            /* mode 3 */
    x86_write16(c, BDA + 0x4A, 80);           /* columns */
    x86_write16(c, BDA + 0x4C, 0x1000);       /* page size */
    for (i = 0; i < 8; i++) x86_write16(c, BDA + 0x50 + i * 2, 0);
    x86_write16(c, BDA + 0x60, 0x0607);       /* cursor shape */
    x86_write8(c,  BDA + 0x62, 0);            /* active page */
    x86_write16(c, BDA + 0x63, 0x3D4);        /* CRTC base */
    x86_write8(c,  BDA + 0x65, 0x29);         /* mode select reg */
    x86_write8(c,  BDA + 0x70, 0);            /* midnight flag */
    b->mode = 3;
    b->cols = 80;
    b->rows = 25;
    b->page = 0;
    b->waiting = 0;
    b->key_prev = 0;
    b->tick_base = 0;
    b->boot_ms = b->h->ticks_ms(b->h->ctx);
    dac_defaults(b);
}

/* ------------------------------------------------------- dispatch ------ */

int bios_int(bios *b, x86 *c, uint8_t vector) {
    switch (vector) {
    case 0xE0: int10(b, c); return BIOS_OK;
    case 0xE1: int13(b, c); return BIOS_OK;
    case 0xE2: int16(b, c);
        return b->waiting ? BIOS_BLOCKED : BIOS_OK;
    case 0xE3: int1a(b, c); return BIOS_OK;
    default: return BIOS_OK;
    }
}

/* ------------------------------------------------------------ render --- */

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static uint16_t dac_color(const bios *b, int idx) {
    uint8_t r = (uint8_t)(b->dac[idx * 3] << 2 | b->dac[idx * 3] >> 4);
    uint8_t g = (uint8_t)(b->dac[idx * 3 + 1] << 2 | b->dac[idx * 3 + 1] >> 4);
    uint8_t bl = (uint8_t)(b->dac[idx * 3 + 2] << 2 | b->dac[idx * 3 + 2] >> 4);
    return rgb565(r, g, bl);
}

static const uint16_t ega16_565[16] = {
    0x0000, 0x0015, 0x03E0, 0x03FF, 0xF800, 0xF81F, 0xFD20, 0xC618,
    0x8410, 0x841F, 0x9FF0, 0x9FFF, 0xFA68, 0xFA7F, 0xFFE0, 0xFFFF
};

/* Present guest text without modifying B800: wrap ordinary text at word
 * boundaries and remove leading indentation only on long wrapped rows.
 * Rows with colored backgrounds and the active cursor row retain fixed-column
 * wrapping instead, so the caret doesn't jump while the user types. */
static void present_wrapped_text(bios *b, uint16_t *fb, int w, int h) {
    struct segment { uint8_t row, first, end; } segments[25 * 80];
    int glyph_y[16], count = 0, columns = w >> 3, cell_h = h / b->rows;
    int rows, crow, ccol, cursor_line = -1, cursor_x = 0, top = 0;
    int r, c, n, y, x;
    uint32_t base = text_phys(b);
    if (columns > b->cols) columns = b->cols;
    if (cell_h < 8) cell_h = 8;
    if (cell_h > 16) cell_h = 16;
    rows = h / cell_h;
    for (y = 0; y < cell_h; y++) glyph_y[y] = y * 8 / cell_h;
    cursor_get(b, &crow, &ccol);
    for (r = 0; r < b->rows; r++) {
        uint32_t row_base = base + (uint32_t)r * (uint32_t)b->cols * 2;
        int last = -1, colored = 0, pos = 0;
        for (c = 0; c < b->cols; c++) {
            uint8_t ch = b->c->mem[row_base + c * 2];
            uint8_t attr = b->c->mem[row_base + c * 2 + 1];
            if ((ch && ch != ' ') || (attr & 0x70)) last = c;
            if (attr & 0x70) colored = 1;
        }
        if (r == crow && ccol >= 0 && ccol < b->cols) {
            if (ccol > last) last = ccol;
            colored = 1; /* preserve cell positions on the active row */
        }
        if (!colored && last >= columns) {
            int first = 0;
            while (first <= last && (b->c->mem[row_base + first * 2] == ' ' ||
                                     b->c->mem[row_base + first * 2] == 0)) first++;
            pos = first;
        }
        do {
            int end = pos + columns, next;
            if (end > last + 1) end = last + 1;
            if (end < pos) end = pos; /* one segment for an empty row */
            if (!colored && end <= last) {
                int cut = -1;
                /* Include the boundary itself when it is a space. */
                for (c = pos + 1; c <= end; c++) {
                    uint8_t ch = b->c->mem[row_base + c * 2];
                    if (ch == ' ' || ch == 0) cut = c;
                }
                if (cut > pos) end = cut;
            }
            segments[count].row = (uint8_t)r;
            segments[count].first = (uint8_t)pos;
            segments[count].end = (uint8_t)end;
            if (r == crow && ccol >= pos && ccol < end) {
                cursor_line = count; cursor_x = ccol - pos;
            }
            count++;
            next = end;
            if (!colored) while (next <= last &&
                (b->c->mem[row_base + next * 2] == ' ' ||
                 b->c->mem[row_base + next * 2] == 0)) next++;
            pos = next;
        } while (pos <= last);
    }
    if (cursor_line >= rows) top = cursor_line - rows + 1;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) fb[y * w + x] = 0;
    for (n = 0; n < count; n++) {
        int line = n - top;
        if (line < 0 || line >= rows) continue;
        r = segments[n].row;
        for (c = segments[n].first; c < segments[n].end; c++) {
            uint32_t a = base + (uint32_t)(r * b->cols + c) * 2;
            uint8_t ch = b->c->mem[a], attr = b->c->mem[a + 1];
            const uint8_t *glyph = dos_glyph(ch);
            uint16_t fg = ega16_565[attr & 15], bg = ega16_565[(attr >> 4) & 7];
            for (y = 0; y < cell_h; y++) {
                uint16_t *dst = fb + (line * cell_h + y) * w + (c - segments[n].first) * 8;
                uint8_t bits = glyph[glyph_y[y]];
                for (x = 0; x < 8; x++) dst[x] = (bits & (1u << x)) ? fg : bg;
            }
        }
    }
    if (cursor_line >= top && cursor_line < top + rows) {
        int cy = (cursor_line - top + 1) * cell_h - 1;
        int cx = cursor_x * 8;
        for (x = 0; x < 8; x++) fb[cy * w + cx + x] = 0xffff;
    }
}

void bios_present(bios *b) {
    rosetta_hal *h = b->h;
    int W, H, x, y;
    uint16_t *fb = h->video_lock(h->ctx, &W, &H);
    if (!fb || W <= 0 || H <= 0) return;

    if (b->mode == 0x13) {
        /* Incremental nearest-neighbor scaling avoids per-pixel division. */
        int sy = 0, yerr = 0;
        uint16_t colors[256];
        for (x = 0; x < 256; x++) colors[x] = dac_color(b, (uint8_t)x);
        for (y = 0; y < H; y++) {
            int sx = 0, xerr = 0;
            for (x = 0; x < W; x++) {
                uint8_t idx = x86_read8(b->c, 0xA0000u + (uint32_t)sy * 320u + (uint32_t)sx);
                fb[y * W + x] = colors[idx];
                xerr += 320;
                while (xerr >= W) { xerr -= W; sx++; }
            }
            yerr += 200;
            while (yerr >= H) { yerr -= H; sy++; }
        }
    } else if (h->fit_text == ROSETTA_TEXT_WRAP && W >= 8 && H >= 8) {
        present_wrapped_text(b, fb, W, H);
    } else {
        /* Narrow profiles may fit all 80 columns with compressed glyphs.
         * Otherwise keep 8-pixel cells and pan to follow the cursor. */
        int cell_w = 8, vis_cols, vis_rows = H >> 3;
        int crow, ccol, pan = 0, rowpan = 0, i;
        uint8_t masks[8];
        if (h->fit_text == ROSETTA_TEXT_FIT && W >= b->cols && W < b->cols * 8)
            cell_w = W / b->cols;
        vis_cols = W / cell_w;
        /* Upstream font8x8 stores its leftmost pixel in bit zero. When
         * shrinking, merge source columns to retain thin strokes. */
        for (i = 0; i < cell_w; i++) {
            int first = i * 8 / cell_w, last = (i + 1) * 8 / cell_w;
            masks[i] = (uint8_t)(((1u << last) - 1) ^ ((1u << first) - 1));
        }
        cursor_get(b, &crow, &ccol);
        if (vis_cols < b->cols) {
            pan = ccol - vis_cols / 2;
            if (pan < 0) pan = 0;
            if (pan > b->cols - vis_cols) pan = b->cols - vis_cols;
        }
        if (vis_rows < b->rows) {
            rowpan = crow - vis_rows / 2;
            if (rowpan < 0) rowpan = 0;
            if (rowpan > b->rows - vis_rows) rowpan = b->rows - vis_rows;
        }
        for (y = 0; y < H; y++) {
            int r = rowpan + (y >> 3), c;
            uint16_t *line = fb + y * W;
            for (x = 0; x < W; x++) line[x] = 0;
            if (r >= b->rows) continue;
            for (c = 0; c < vis_cols && c + pan < b->cols; c++) {
                uint32_t a = text_phys(b) + (uint32_t)(r * b->cols + c + pan) * 2;
                uint8_t ch = b->c->mem[a], attr = b->c->mem[a + 1];
                const uint8_t *glyph = dos_glyph(ch);
                uint8_t bits = glyph[y & 7];
                uint16_t fg = ega16_565[attr & 0x0F];
                uint16_t bg = ega16_565[(attr >> 4) & 0x07];
                /* Text pages 0..7, 40/80 columns and 25 rows always
                 * address below 1 MiB, so A20 and bounds checks are moot. */
                for (i = 0; i < cell_w; i++)
                    line[c * cell_w + i] = (bits & masks[i]) ? fg : bg;
            }
        }
        if (crow >= rowpan && crow < rowpan + vis_rows &&
            ccol >= pan && ccol < pan + vis_cols) {
            int cy = (crow - rowpan) * 8 + 7;
            int cx0 = (ccol - pan) * cell_w;
            for (x = cx0; x < cx0 + cell_w && x < W; x++)
                fb[cy * W + x] = 0xFFFF;
        }
    }
    h->video_present(h->ctx);
}

int bios_mode(const bios *b) { return b->mode; }

int bios_text_cursor(const bios *b, int *row, int *col) {
    if (b->mode == 0x13) return -1;
    cursor_get((bios *)b, row, col);
    return 0;
}

uint32_t bios_ticks(const bios *b) {
    return bios_tick_count((bios *)b);
}

void bios_datetime(const bios *b, uint16_t *date, uint16_t *time) {
    uint64_t sec = 12 * 3600 + (b->h->ticks_ms(b->h->ctx) - b->boot_ms) / 1000;
    sec %= 86400;
    /* fixed calendar date 2026-12-17 (Thursday) — no RTC in the HAL */
    if (date) *date = (uint16_t)(((2026 - 1980) << 9) | (12 << 5) | 17);
    if (time) *time = (uint16_t)(((sec / 3600) << 11) | (((sec / 60) % 60) << 5) | ((sec % 60) / 2));
}

int bios_key_poll(bios *b, uint16_t *key) {
    if (!kbd_has_key(b->c)) return -1;
    kbd_pop(b->c, key);
    return 0;
}

int bios_key_ready(bios *b) {
    return kbd_has_key(b->c);
}
