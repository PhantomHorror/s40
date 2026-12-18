/* SPDX-License-Identifier: MIT */
/*
 * Host profile of the Rosetta HAL: Linux/POSIX test harness.
 *  - C: volume  -> a directory on the host (root)
 *  - A: volume  -> a FAT12 image file (512-byte sectors)
 *  - video      -> an RGB565 framebuffer (present can dump it)
 *  - input      -> a key mask the test can set, optionally delayed N polls
 *                  to exercise blocked INT 16h/21h loops
 */
#ifndef ROSETTA_HAL_HOST_H
#define ROSETTA_HAL_HOST_H

#include <stdint.h>
#include "../hal/rosetta_hal.h"

typedef struct host_ctx host_ctx;

/* root: directory backing C:  (may be NULL -> a private tmp dir is used)
 * storage: path of the A: image file (NULL -> no A: device) */
host_ctx *host_create(const char *root, const char *storage,
                      int fbw, int fbh);
void host_destroy(host_ctx *hc);

rosetta_hal *host_hal(host_ctx *hc);

/* Key mask (1ull << RK_*).  after_polls > 0: the mask only becomes
 * visible after that many input_poll calls (tests blocked input). */
void host_set_keys(host_ctx *hc, uint64_t mask, int after_polls);

/* RGB565 framebuffer (fbw x fbh), owned by the host. */
uint16_t *host_framebuffer(host_ctx *hc, int *w, int *h);

/* Save the current framebuffer as a binary PGM (P5, 8-bit luma) for
 * eyeballing test output.  0 on success. */
int host_dump_screen(host_ctx *hc, const char *path);

#endif /* ROSETTA_HAL_HOST_H */
