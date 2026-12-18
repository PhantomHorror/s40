/* Focused BIOS regressions for keyboard masks, text writes and mode 13h. */
#include "../machine.h"
#include "../host/hal_host.h"
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "BIOS check failed at line %d\n", __LINE__); return 1; } } while (0)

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

    x86_write8(c, 0xafa00, 0x5a);
    c->r[R_AX] = 0x0013; bios_int(b, c, 0xe0);
    CHECK(x86_read8(c, 0xafa00) == 0x5a);
    c->r[R_AX] = 0x0c05; c->r[R_CX] = 0; c->r[R_DX] = 200;
    bios_int(b, c, 0xe0);
    CHECK(x86_read8(c, 0xafa00) == 0x5a);
    bios_present(b);
    machine_destroy(m); host_destroy(h);
    puts("PASS BIOS input/video regressions");
    return 0;
}
