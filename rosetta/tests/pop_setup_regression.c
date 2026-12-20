/* Optional integration test: caller supplies their own PoP 1.4 setup files.
 * No original game code or data is included in this repository. */
#include "../machine.h"
#include "../host/hal_host.h"
#include <stdio.h>
#include <string.h>

#define SCREEN_BASE 0xb8000u
#define CELLS (80 * 25)

/* Model the phone's lack of directory enumeration and rename. Host file I/O
 * still differs from firmware, so this is not a handset test. */
static int no_find_first(void *v, const char *p, hal_dirent *e) { (void)v; (void)p; (void)e; return -1; }
static int no_find_next(void *v, hal_dirent *e) { (void)v; (void)e; return -1; }
static int no_rename(void *v, const char *a, const char *b) { (void)v; (void)a; (void)b; return -1; }
static int (*real_open)(void *, const char *, int);
static int (*real_close)(void *, int);
static int32_t (*real_write)(void *, int, const void *, int32_t);
static int setup_handle = -1, setup_bytes;
static int tracked_open(void *v, const char *p, int mode) {
    int h = real_open(v, p, mode);
    if (h >= 0 && (mode & 6) == 6 && strcmp(p, "SETUP.DAT") == 0) setup_handle = h;
    return h;
}
static int tracked_close(void *v, int h) {
    if (h == setup_handle) setup_handle = -1;
    return real_close(v, h);
}
static int32_t tracked_write(void *v, int h, const void *p, int32_t n) {
    int32_t done = real_write(v, h, p, n);
    if (h == setup_handle && done > 0) setup_bytes += done;
    return done;
}

static int find_text(x86 *c, const char *text) {
    int pos, i;
    size_t n = strlen(text);
    for (pos = 0; pos + (int)n <= CELLS; pos++) {
        for (i = 0; i < (int)n; i++)
            if (x86_read8(c, SCREEN_BASE + (uint32_t)(pos + i) * 2) != (unsigned char)text[i]) break;
        if (i == (int)n) return pos;
    }
    return -1;
}
static int attribute(x86 *c, const char *text) {
    int pos = find_text(c, text);
    return pos < 0 ? -1 : x86_read8(c, SCREEN_BASE + (uint32_t)pos * 2 + 1);
}
static int queue_key(x86 *c, uint16_t word) {
    uint16_t head = x86_read16(c, 0x41a), tail = x86_read16(c, 0x41c);
    uint16_t next = (uint16_t)(tail + 2);
    if (next >= 0x43e) next = 0x41e;
    if (head == next) return -1;
    x86_write16(c, tail, word);
    x86_write16(c, 0x41c, next);
    return 0;
}
static int press(machine *m, uint16_t word) {
    if (queue_key(machine_cpu(m), word) != 0) return -1;
    return machine_run(m, 400);
}
static int menu_test(const char *root) {
    host_ctx *h = host_create(root, NULL, 320, 240);
    machine *m;
    x86 *c;
    int i, rc, sound = -1, music = -1, first, second;
    int result = 1;
    if (!h) { fprintf(stderr, "cannot create host HAL\n"); return 1; }
    {
        rosetta_hal *hal = host_hal(h);
        hal->fs_find_first = no_find_first; hal->fs_find_next = no_find_next;
        hal->fs_rename = no_rename;
        real_open = hal->fs_open; real_close = hal->fs_close; real_write = hal->fs_write;
        hal->fs_open = tracked_open; hal->fs_close = tracked_close; hal->fs_write = tracked_write;
    }
    m = machine_create(host_hal(h));
    if (!m) { host_destroy(h); return 1; }
    c = machine_cpu(m);
    if (machine_load(m, "C:SETUP.EXE", "") != 0) {
        fprintf(stderr, "cannot load SETUP.EXE\n"); goto done;
    }
    for (i = 0; i < 150; i++) {
        rc = machine_run(m, 100);
        if (rc != X86_STOP_BUDGET) {
            fprintf(stderr, "setup stopped before menu: %d\n", rc); goto done;
        }
        if (find_text(c, "Specify Hardware Configuration") >= 0 &&
            (sound = attribute(c, "Sound Device")) >= 0 &&
            (music = attribute(c, "Music Synthesizer")) >= 0 && sound != music) break;
    }
    if (i == 150) { fprintf(stderr, "v1.4 configuration menu not reached\n"); goto done; }
    if (press(m, 0x5000) != X86_STOP_BUDGET ||
        attribute(c, "Sound Device") != music || attribute(c, "Music Synthesizer") != sound) {
        fprintf(stderr, "down arrow did not move selection to Music Synthesizer\n"); goto done;
    }
    if (press(m, 0x4800) != X86_STOP_BUDGET ||
        attribute(c, "Sound Device") != sound || attribute(c, "Music Synthesizer") != music) {
        fprintf(stderr, "up arrow did not move selection to Sound Device\n"); goto done;
    }
    if (press(m, 0x1c0d) != X86_STOP_BUDGET || find_text(c, "Select Sound (Digital) Device") < 0) {
        fprintf(stderr, "sound device submenu not reached\n"); goto done;
    }
    first = attribute(c, "Standard PC Internal Speaker");
    second = attribute(c, "Sound Blaster Pro");
    if (first < 0 || second < 0 || first == second || press(m, 0x5000) != X86_STOP_BUDGET ||
        attribute(c, "Standard PC Internal Speaker") != second ||
        attribute(c, "Sound Blaster Pro") != first) {
        fprintf(stderr, "down arrow did not move selection in submenu\n"); goto done;
    }
    /* Cancel the submenu, select the explicit save option and confirm Y. */
    if (press(m, 0x011b) != X86_STOP_BUDGET ||
        press(m, 0x5000) != X86_STOP_BUDGET || press(m, 0x5000) != X86_STOP_BUDGET ||
        press(m, 0x1c0d) != X86_STOP_BUDGET || find_text(c, "Do you want to exit to DOS?") < 0) {
        fprintf(stderr, "save confirmation not reached\n"); goto done;
    }
    setup_bytes = 0;
    if (press(m, 0x1579) != X86_STOP_EXIT || setup_bytes != 32) {
        fprintf(stderr, "save/exit failed or SETUP.DAT did not receive 32 bytes (%d)\n", setup_bytes); goto done;
    }
    printf("PASS PoP 1.4 setup: navigation and SETUP.DAT save (modeled no-find host)\n");
    result = 0;
done:
    machine_destroy(m);
    host_destroy(h);
    return result;
}
int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s staged-setup-directory\n", argv[0]); return 2; }
    return menu_test(argv[1]);
}
