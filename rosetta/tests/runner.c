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
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "../machine.h"
#include "../host/hal_host.h"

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
    int dump_text = 0;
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
        else if (!strcmp(argv[i], "--dump-text"))
            dump_text = 1;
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

    rc = machine_run(m, 10000);      /* 10 s safety cap */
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
