/* SPDX-License-Identifier: MIT */
/*
 * Host test runner: load a .COM/.EXE, run it, verify the exit code.
 *
 *   runner [opts] <image> <expected_exit>
 *     --root DIR      C: root directory        (default: ./rootc)
 *     --aimg FILE     A: FAT12 image           (default: ./a.img if present)
 *     --cmdtail STR   command tail (default "")
 *     --keys MASK     initial key mask (uint64)
 *     --key-after N   keys visible only after N input polls (block test)
 *     --screen FILE   dump final screen as PGM
 *     --script STR    ASCII keystrokes; bytes 1..4 mean up/down/left/right
 *     --dump-text     print the B800 text screen
 *     --no-find       model a HAL with no directory enumeration
 *     --max-ms N      run budget (default 10000)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <stdint.h>

#include "../machine.h"
#include "../host/hal_host.h"

/* Feed ASCII as BIOS keyboard events, honoring the BDA ring capacity. */
static int no_find_first(void *ctx, const char *pattern, hal_dirent *entry) {
    (void)ctx; (void)pattern; (void)entry; return -1;
}
static int no_find_next(void *ctx, hal_dirent *entry) {
    (void)ctx; (void)entry; return -1;
}

static int script_key(x86 *c, unsigned char ch) {
    static const char letters[] = "qwertyuiopasdfghjklzxcvbnm";
    static const unsigned char scans[] = {0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1e,0x1f,0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x2c,0x2d,0x2e,0x2f,0x30,0x31,0x32};
    const char *p;
    unsigned char scan = 0;
    uint16_t head, tail, next;
    if (ch >= 1 && ch <= 4) {
        static const unsigned char arrow_scans[] = {0x48, 0x50, 0x4b, 0x4d};
        scan = arrow_scans[ch - 1];
        ch = 0;
    } else {
        if (ch == '\n') ch = '\r';
        p = strchr(letters, ch >= 'A' && ch <= 'Z' ? ch + ('a'-'A') : ch);
        if (p && ch) scan = scans[p - letters];
        else if (ch >= '1' && ch <= '9') scan = (unsigned char)(2 + ch - '1');
        else if (ch == '0') scan = 0x0b;
        else if (ch == ' ') scan = 0x39;
        else if (ch == '\r') scan = 0x1c;
        else if (ch == '\b') scan = 0x0e;
        else if (ch == 0x1b) scan = 0x01;
        else if (ch == '.') scan = 0x34;
        else if (ch == '/') scan = 0x35;
        else if (ch == '\\') scan = 0x2b;
        else if (ch == ':') scan = 0x27;
        else if (ch == '-') scan = 0x0c;
        else if (ch == '*') scan = 0x37;
        else if (ch == '=') scan = 0x0d;
        else return -1;
    }
    head = x86_read16(c, 0x41a); tail = x86_read16(c, 0x41c);
    next = (uint16_t)(tail + 2); if (next >= 0x43e) next = 0x41e;
    if (next == head) return 0;
    x86_write16(c, tail, (uint16_t)(scan << 8 | ch));
    x86_write16(c, 0x41c, next);
    return 1;
}

static const char *stop_name(int rc) {
    switch (rc) {
    case X86_STOP_NONE:   return "NONE";
    case X86_STOP_HLT:    return "HLT";
    case X86_STOP_BUDGET: return "TIMEOUT/BUDGET";
    case X86_STOP_FAULT:  return "FAULT";
    case X86_STOP_EXIT:   return "EXIT";
    default:              return "?";
    }
}

int main(int argc, char **argv) {
    const char *root = "./rootc";
    const char *aimg = NULL;
    const char *cmdtail = "";
    const char *screen = NULL;
    const char *expect_text = NULL;
    const char *script = NULL;
    int dump_text = 0;
    int no_find = 0;
    long max_ms = 10000;
    uint64_t keys = 0;
    int key_after = 0;
    const char *image = NULL;
    char imgpath[300];
    long expect = -1;
    int i, rc;
    host_ctx *hc;
    machine *m;
    x86 *c;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--aimg") && i + 1 < argc) aimg = argv[++i];
        else if (!strcmp(argv[i], "--cmdtail") && i + 1 < argc)
            cmdtail = argv[++i];
        else if (!strcmp(argv[i], "--keys") && i + 1 < argc)
            keys = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--key-after") && i + 1 < argc)
            key_after = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--screen") && i + 1 < argc)
            screen = argv[++i];
        else if (!strcmp(argv[i], "--expect-text") && i + 1 < argc)
            expect_text = argv[++i];
        else if (!strcmp(argv[i], "--script") && i + 1 < argc)
            script = argv[++i];
        else if (!strcmp(argv[i], "--dump-text"))
            dump_text = 1;
        else if (!strcmp(argv[i], "--no-find")) no_find = 1;
        else if (!strcmp(argv[i], "--max-ms") && i + 1 < argc) {
            char *end;
            max_ms = strtol(argv[++i], &end, 10);
            if (*end || end == argv[i] || max_ms <= 0) {
                fprintf(stderr, "--max-ms must be a positive integer\n");
                return 2;
            }
        }
        else if (!image) image = argv[i];
        else if (expect < 0) expect = strtol(argv[i], NULL, 0);
        else { fprintf(stderr, "extra arg: %s\n", argv[i]); return 2; }
    }
    if (!image || expect < 0) {
        fprintf(stderr,
                "usage: runner [opts] <image.com|exe> <expected_exit>\n");
        return 2;
    }

    hc = host_create(root, aimg, 320, 240);
    if (!hc) { fprintf(stderr, "host_create failed\n"); return 2; }
    host_set_keys(hc, keys, key_after);
    if (no_find) {
        host_hal(hc)->fs_find_first = no_find_first;
        host_hal(hc)->fs_find_next = no_find_next;
    }

    m = machine_create(host_hal(hc));
    if (!m) { fprintf(stderr, "machine_create failed\n"); return 2; }
    c = machine_cpu(m);

    /* bare paths are host files -> C: (no drive prefix means A: in DOS) */
    if (!(image[0] && image[1] == ':')) {
        snprintf(imgpath, sizeof imgpath, "C:%s", image);
        image = imgpath;
    }
    {
        int lrc = machine_load(m, image, cmdtail);
        if (lrc != 0) {
            fprintf(stderr, "FAIL load %s (rc=%d)\n", image, lrc);
            machine_destroy(m); host_destroy(hc);
            return 1;
        }
    }

    if (script) {
        uint64_t start = host_hal(hc)->ticks_ms(host_hal(hc)->ctx);
        size_t pos = 0;
        rc = machine_run(m, 100); /* let initialization finish before typing */
        while (rc == X86_STOP_BUDGET &&
               host_hal(hc)->ticks_ms(host_hal(hc)->ctx) - start < (uint64_t)max_ms) {
            if (script[pos]) {
                int q = script_key(c, (unsigned char)script[pos]);
                if (q < 0) { fprintf(stderr, "unsupported script character at %zu\n", pos); break; }
                if (q > 0) pos++;
            }
            rc = machine_run(m, 10);
        }
        if (script[pos]) fprintf(stderr, "script incomplete at byte %zu\n", pos);
        if (script[pos] && rc == X86_STOP_EXIT) rc = X86_STOP_FAULT;
    } else rc = machine_run(m, (uint64_t)max_ms);
    c = machine_cpu(m);

    if (screen) host_dump_screen(hc, screen);
    if (dump_text) {
        int row, col;
        for (row = 0; row < 25; row++) {
            char line[81];
            for (col = 0; col < 80; col++) {
                uint8_t ch = c->mem[0xB8000u + 2 * (row * 80 + col)];
                line[col] = (ch >= 32 && ch < 127) ? (char)ch : ' ';
            }
            line[80] = 0;
            /* trim trailing blanks */
            for (col = 79; col >= 0 && line[col] == ' '; col--) ;
            line[col + 1] = 0;
            if (line[0]) printf("| %s\n", line);
        }
    }

    if (rc == X86_STOP_FAULT)
        printf("Guest fault %04X:%04X %02X %02X %02X\n", c->fault_cs, c->fault_ip,
               c->fault_bytes[0], c->fault_bytes[1], c->fault_bytes[2]);
    {
        int text_ok = 1;
        if (expect_text && rc == X86_STOP_EXIT) {
            size_t L = strlen(expect_text), i2, k;
            text_ok = 0;
            for (i2 = 0; i2 + L <= 80u * 25u && !text_ok; i2++) {
                for (k = 0; k < L; k++)
                    if (c->mem[0xB8000u + 2 * (i2 + k)] !=
                        (uint8_t)expect_text[k])
                        break;
                if (k == L) text_ok = 1;
            }
        }
        if (machine_exited(m) &&
            (int)machine_exit_code(m) == (int)expect &&
            rc == X86_STOP_EXIT && text_ok) {
            printf("PASS %-28s exit=%d%s\n", image, machine_exit_code(m),
                   expect_text ? " +screen-text" : "");
            machine_destroy(m); host_destroy(hc);
            return 0;
        }
        if (expect_text && !text_ok)
            printf("note: screen text \"%s\" NOT found in B800\n",
                   expect_text);
    }

    printf("FAIL %-28s stop=%s exited=%d exit=%d expect=%ld "
           "AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X "
           "CS=%04X IP=%04X SP=%04X SS=%04X DS=%04X\n",
           image, stop_name(rc), machine_exited(m),
           machine_exited(m) ? machine_exit_code(m) : -1, expect,
           c->r[R_AX], c->r[R_BX], c->r[R_CX], c->r[R_DX],
           c->r[R_SI], c->r[R_DI],
           c->seg[S_CS], c->ip, c->r[R_SP], c->seg[S_SS], c->seg[S_DS]);
    machine_destroy(m); host_destroy(hc);
    return 1;
}
