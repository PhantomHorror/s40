/* Focused BIOS regressions for keyboard masks, text writes and mode 13h. */
#include "../machine.h"
#include "../host/hal_host.h"
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "BIOS check failed at line %d\n", __LINE__); return 1; } } while (0)

extern char font8x8_basic[128][8];
static void put_text(x86 *c, int row, const char *text) {
    int col = 0;
    while (*text && col < 80)
        x86_write16(c, 0xb8000 + (row * 80 + col++) * 2,
                    (uint16_t)(0x0f00 | (unsigned char)*text++));
}
static int glyph_is(const uint16_t *fb, int width, int x, int y, int height, char ch) {
    int dx, dy;
    for (dy = 0; dy < height; dy++) for (dx = 0; dx < 8; dx++) {
        unsigned bits = (unsigned char)font8x8_basic[(unsigned char)ch][dy * 8 / height];
        if (fb[(y + dy) * width + x + dx] != ((bits & (1u << dx)) ? 0xffff : 0)) return 0;
    }
    return 1;
}

int main(void) {
    host_ctx *h = host_create(".", NULL, 320, 240);
    machine *m;
    x86 *c;
    bios *b;
    uint16_t key, *fb;
    int w, height, i;
    CHECK(h);
    m = machine_create(host_hal(h));
    CHECK(m);
    c = machine_cpu(m); b = machine_bios(m);
    for (i = RK_U; i <= RK_ENTER; i++) {
        host_set_keys(h, 1ull << i, 0); bios_poll(b);
        CHECK(bios_key_poll(b, &key) == 0);
        CHECK((uint8_t)key == (i <= RK_Z ? 'u' + i - RK_U : (i == RK_SPACE ? ' ' : '\r')));
        host_set_keys(h, 0, 0); bios_poll(b);
    }
    host_set_keys(h, 1ull << RK_8, 0); bios_poll(b);
    CHECK(bios_key_poll(b, &key) == 0 && key == 0x0938);
    host_set_keys(h, 0, 0); bios_poll(b);
    host_set_keys(h, 1ull << RK_9, 0); bios_poll(b);
    CHECK(bios_key_poll(b, &key) == 0 && key == 0x0a39);
    host_set_keys(h, 0, 0); bios_poll(b);

    /* INT 10h AX=1A00h reports its signature in AL, VGA color in BL. */
    c->r[R_AX] = 0x1a00; c->r[R_BX] = 0xffff; bios_int(b,c,0xe0);
    CHECK(c->r[R_AX] == 0x1a1a && c->r[R_BX] == 0x0008);
    c->r[R_AX] = 0x1a01; c->r[R_BX] = 0x1234; bios_int(b,c,0xe0);
    CHECK(c->r[R_AX] == 0x1a01 && c->r[R_BX] == 0x1234);

    /* The common INT 10h clear-window call (AL=0) clears the entire
     * rectangle with BH's attribute, not just one scrolled row. */
    for (int rr = 0; rr < 4; rr++) for (int cc = 0; cc < 5; cc++)
        x86_write16(c, 0xb8000 + (rr * 80 + cc) * 2, (uint16_t)(0x0700 | ('A' + rr)));
    c->r[R_AX] = 0x0600; c->r[R_BX] = 0x1e00;
    c->r[R_CX] = 0x0101; c->r[R_DX] = 0x0303; bios_int(b,c,0xe0);
    for (int rr = 1; rr <= 3; rr++) for (int cc = 1; cc <= 3; cc++)
        CHECK(x86_read16(c, 0xb8000 + (rr * 80 + cc) * 2) == 0x1e20);
    CHECK(x86_read16(c, 0xb8000 + 80 * 2) == 0x0742);
    for (int rr = 0; rr < 4; rr++)
        x86_write16(c, 0xb8000 + rr * 80 * 2, (uint16_t)(0x0700 | ('A' + rr)));
    c->r[R_AX] = 0x0602; c->r[R_BX] = 0x2f00;
    c->r[R_CX] = 0; c->r[R_DX] = 0x0300; bios_int(b,c,0xe0);
    CHECK(x86_read16(c,0xb8000)==0x0743 && x86_read16(c,0xb8000+80*2)==0x0744);
    CHECK(x86_read16(c,0xb8000+160*2)==0x2f20 && x86_read16(c,0xb8000+240*2)==0x2f20);
    c->r[R_AX] = 0x0700; c->r[R_BX] = 0x1700;
    c->r[R_CX] = 0; c->r[R_DX] = 0x0300; bios_int(b,c,0xe0);
    for (int rr = 0; rr < 4; rr++) CHECK(x86_read16(c,0xb8000+rr*80*2)==0x1720);
    /* Cursor functions use the requested BH page, and report DX. */
    c->r[R_AX]=0x0200; c->r[R_BX]=0x0100; c->r[R_DX]=0x0712; bios_int(b,c,0xe0);
    c->r[R_AX]=0x0100; c->r[R_CX]=0x0406; bios_int(b,c,0xe0);
    c->r[R_AX]=0x0300; c->r[R_BX]=0x0100; c->r[R_DX]=0; bios_int(b,c,0xe0);
    CHECK(c->r[R_DX]==0x0712 && c->r[R_CX]==0x0406 && x86_read16(c,0x450)==0);
    c->r[R_AX]=0x0003; bios_int(b,c,0xe0);

    c->r[R_AX] = 0x0958; c->r[R_BX] = 0x001e; c->r[R_CX] = 3;
    bios_int(b, c, 0xe0);
    for (i = 0; i < 3; i++) CHECK(x86_read16(c, 0xb8000 + i * 2) == 0x1e58);
    CHECK(x86_read16(c, 0x450) == 0);
    c->r[R_AX] = 0x0a59; c->r[R_BX] = 0x0002; c->r[R_CX] = 2;
    bios_int(b, c, 0xe0);
    CHECK(x86_read16(c, 0xb8000) == 0x1e59 && x86_read16(c, 0xb8002) == 0x1e59);
    x86_write16(c, 0xb8000, 0x1020); bios_present(b);
    fb = host_framebuffer(h, &w, &height);
    CHECK(w == 320 && height == 240 && fb[0] == 0x0015);

    /* Rendering from the last text page stays in-range and uses its own
     * attributes, including the final source pixel of a cell. */
    c->r[R_AX] = 0x0507; bios_int(b, c, 0xe0);
    x86_write16(c, 0xbf000, 0x4020); bios_present(b);
    CHECK(fb[6 * w + 7] == 0xf800);
    c->r[R_AX] = 0x0500; bios_int(b, c, 0xe0);

    /* font8x8 stores leftmost pixels in bit 0: C's third row is 0x03. */
    x86_write16(c, 0xb8000, 0x0f43); bios_present(b);
    CHECK(fb[2 * w] == 0xffff && fb[2 * w + 1] == 0xffff);
    CHECK(fb[2 * w + 6] == 0 && fb[2 * w + 7] == 0);
    /* Fit mode shows all 80 columns even at the left edge of the screen. */
    host_hal(h)->fit_text = 1;
    x86_write16(c, 0xb8000 + 79 * 2, 0x0f43); bios_present(b);
    CHECK(fb[2 * w + 316] == 0xffff && fb[2 * w + 317] == 0);
    x86_write16(c, 0xb8000 + 79 * 2, 0x4020); bios_present(b);
    CHECK(fb[316] == 0xf800 && fb[319] == 0xf800);
    /* CP437 box drawing must remain connected in compressed view. */
    x86_write16(c, 0xb8000 + 2, 0x0fc4); /* horizontal */
    x86_write16(c, 0xb8000 + 4, 0x0fc4);
    x86_write16(c, 0xb8000 + 6, 0x0fb3); /* vertical */
    bios_present(b);
    for (i = 4; i < 12; i++) CHECK(fb[4 * w + i] == 0xffff);
    CHECK(fb[13] != 0 && fb[7 * w + 13] != 0);
    /* Full-width cursor must also land in the final compressed cell. */
    c->r[R_AX] = 0x0200; c->r[R_BX] = 0; c->r[R_DX] = 79;
    bios_int(b, c, 0xe0); bios_present(b);
    CHECK(fb[7 * w + 316] == 0xffff && fb[7 * w + 319] == 0xffff);
    host_hal(h)->fit_text = 0;
    c->r[R_AX] = 0x0200; c->r[R_BX] = 0; c->r[R_DX] = 0;
    bios_int(b, c, 0xe0);

    x86_write8(c, 0xafa00, 0x5a);
    c->r[R_AX] = 0x0013; bios_int(b, c, 0xe0);
    /* Mode 13h teletype uses the same left-to-right glyph convention. */
    c->r[R_AX] = 0x0e43; c->r[R_BX] = 0; bios_int(b, c, 0xe0);
    CHECK(x86_read8(c, 0xa0000 + 2 * 320) == 15);
    CHECK(x86_read8(c, 0xa0000 + 2 * 320 + 6) == 0);
    CHECK(x86_read8(c, 0xafa00) == 0x5a);
    c->r[R_AX] = 0x0c05; c->r[R_CX] = 0; c->r[R_DX] = 200;
    bios_int(b, c, 0xe0);
    CHECK(x86_read8(c, 0xafa00) == 0x5a);
    bios_present(b);
    machine_destroy(m); host_destroy(h);
    /* Portrait 240 pixels: 3 pixels per guest column, including column 79. */
    h = host_create(".", NULL, 240, 280); CHECK(h);
    m = machine_create(host_hal(h)); CHECK(m);
    c = machine_cpu(m); b = machine_bios(m); host_hal(h)->fit_text = 1;
    x86_write16(c, 0xb8000 + 79 * 2, 0x0f43); bios_present(b);
    fb = host_framebuffer(h, &w, &height);
    CHECK(w == 240 && height == 280);
    CHECK(fb[2 * w + 237] == 0xffff && fb[2 * w + 238] == 0);
    x86_write16(c, 0xb8000 + 79 * 2, 0x4020); bios_present(b);
    CHECK(fb[237] == 0xf800 && fb[239] == 0xf800);
    machine_destroy(m); host_destroy(h);

    /* Full-size landscape glyphs: guest columns 40..79 wrap to a second
     * displayed row without changing the underlying 80-column buffer. */
    h = host_create(".", NULL, 320, 200); CHECK(h);
    m = machine_create(host_hal(h)); CHECK(m);
    c = machine_cpu(m); b = machine_bios(m);
    host_hal(h)->fit_text = ROSETTA_TEXT_WRAP;
    x86_write16(c, 0xb8000 + 40 * 2, 0x0f43);
    x86_write16(c, 0xb8000 + 79 * 2, 0x4020);
    x86_write16(c, 0xb8000 + 80 * 2, 0x0f43);
    bios_present(b); fb = host_framebuffer(h, &w, &height);
    CHECK(fb[10 * w] == 0xffff && fb[10 * w + 1] == 0xffff && fb[10 * w + 6] == 0);
    CHECK(fb[8 * w + 312] == 0xf800 && fb[8 * w + 319] == 0xf800);
    CHECK(fb[18 * w] == 0xffff); /* next guest row follows wrapped line */
    CHECK(x86_read16(c, 0xb8000 + 40 * 2) == 0x0f43);
    c->r[R_AX] = 0x0200; c->r[R_BX] = 0; c->r[R_DX] = 79;
    bios_int(b, c, 0xe0); bios_present(b);
    CHECK(fb[15 * w + 312] == 0xffff && fb[15 * w + 319] == 0xffff);
    /* Following the cursor at the bottom scrolls the *view*, not B800. */
    c->r[R_AX] = 0x0200; c->r[R_BX] = 0; c->r[R_DX] = 0x184f;
    bios_int(b, c, 0xe0); bios_present(b);
    CHECK(fb[199 * w + 312] == 0xffff && fb[199 * w + 319] == 0xffff);
    CHECK(x86_read16(c, 0xb8000 + 40 * 2) == 0x0f43);
    machine_destroy(m); host_destroy(h);

    /* Portrait uses taller 8x11 cells and wraps after 30 columns. */
    h = host_create(".", NULL, 240, 280); CHECK(h);
    m = machine_create(host_hal(h)); CHECK(m);
    c = machine_cpu(m); b = machine_bios(m);
    host_hal(h)->fit_text = ROSETTA_TEXT_WRAP;
    x86_write16(c, 0xb8000 + 30 * 2, 0x0f43);
    x86_write16(c, 0xb8000 + 60 * 2, 0x0f43);
    bios_present(b); fb = host_framebuffer(h, &w, &height);
    CHECK(fb[14 * w] == 0xffff && fb[14 * w + 1] == 0xffff && fb[14 * w + 6] == 0);
    CHECK(fb[25 * w] == 0xffff && fb[25 * w + 1] == 0xffff);
    c->r[R_AX] = 0x0200; c->r[R_BX] = 0; c->r[R_DX] = 79;
    bios_int(b, c, 0xe0); bios_present(b);
    CHECK(fb[32 * w + 152] == 0xffff && fb[32 * w + 159] == 0xffff);
    machine_destroy(m); host_destroy(h);

    /* An indented, long banner is left-aligned when wrapped and breaks at
     * a word boundary. Guest text and the active prompt remain unchanged. */
    h = host_create(".", NULL, 240, 280); CHECK(h);
    m = machine_create(host_hal(h)); CHECK(m);
    c = machine_cpu(m); b = machine_bios(m);
    host_hal(h)->fit_text = ROSETTA_TEXT_WRAP;
    put_text(c, 0, "           (C)Copyright Microsoft Corp 1981-1988");
    put_text(c, 1, "C>");
    c->r[R_AX] = 0x0200; c->r[R_BX] = 0; c->r[R_DX] = 0x0102;
    bios_int(b, c, 0xe0); bios_present(b);
    fb = host_framebuffer(h, &w, &height);
    CHECK(glyph_is(fb, w, 0, 0, 11, '('));
    CHECK(glyph_is(fb, w, 26 * 8, 0, 11, 'p'));
    CHECK(glyph_is(fb, w, 0, 11, 11, '1'));
    CHECK(glyph_is(fb, w, 0, 22, 11, 'C'));
    CHECK((x86_read16(c, 0xb8000) & 0xff) == ' ');
    machine_destroy(m); host_destroy(h);

    /* The same banner fits on one wrapped landscape line after trimming the
     * indentation; the next guest row is not shifted or overlapped. */
    h = host_create(".", NULL, 320, 200); CHECK(h);
    m = machine_create(host_hal(h)); CHECK(m);
    c = machine_cpu(m); b = machine_bios(m);
    host_hal(h)->fit_text = ROSETTA_TEXT_WRAP;
    put_text(c, 0, "           (C)Copyright Microsoft Corp 1981-1988");
    put_text(c, 1, "C>");
    c->r[R_AX] = 0x0200; c->r[R_BX] = 0; c->r[R_DX] = 0x0102;
    bios_int(b, c, 0xe0); bios_present(b);
    fb = host_framebuffer(h, &w, &height);
    CHECK(glyph_is(fb, w, 0, 0, 8, '('));
    CHECK(glyph_is(fb, w, 36 * 8, 0, 8, '8'));
    CHECK(glyph_is(fb, w, 0, 8, 8, 'C'));
    machine_destroy(m); host_destroy(h);

    /* One column is the worst case for the segment buffer. An unbroken
     * 80-column row must advance without dropping cells or overflowing. */
    h = host_create(".", NULL, 8, 200); CHECK(h);
    m = machine_create(host_hal(h)); CHECK(m);
    c = machine_cpu(m); b = machine_bios(m);
    host_hal(h)->fit_text = ROSETTA_TEXT_WRAP;
    for (int row = 0; row < 25; row++) for (int col = 0; col < 80; col++)
        x86_write16(c, 0xb8000 + (row * 80 + col) * 2, 0x0f43);
    c->r[R_AX] = 0x0200; c->r[R_BX] = 0; c->r[R_DX] = 0x184f;
    bios_int(b, c, 0xe0); bios_present(b);
    fb = host_framebuffer(h, &w, &height);
    CHECK(glyph_is(fb, w, 0, 0, 8, 'C'));
    CHECK(fb[199 * w] == 0xffff);
    machine_destroy(m); host_destroy(h);
    puts("PASS BIOS input/video regressions");
    return 0;
}
