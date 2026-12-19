/* SPDX-License-Identifier: MIT */
/*
 * Rosetta HAL — the only boundary between the DOS machine (kernel, BIOS,
 * x86 engine) and a device profile.  Every pointer is provided by a device
 * profile: the host test harness (hal_host.c) or the Nokia S40 SDK port
 * (hal_s40.c).  A future bare-metal RM-217 profile implements this same
 * vtable; nothing above it may touch hardware directly.
 *
 * Contract notes:
 *  - Video: the profile owns an RGB565 surface of its native size; the DOS
 *    renderer draws into it and calls present.  No assumption about panel
 *    orientation is made here (portrait 240x320 vs landscape 320x240 are
 *    chosen by the profile and reported through video_w/video_h).
 *  - Input: an abstract key mask; DOS-side mapping (T9, virtual QWERTY)
 *    lives above the HAL.
 *  - Storage: ONE block device (the SD card image / host file) with
 *    512-byte sectors — it is the A: FAT12 volume.  The C: volume is
 *    the host namespace below (fs_*), not a block device.
 *  - cache_sync() MUST perform D-cache clean + I-cache invalidation over the
 *    range so JIT code becomes executable (RM-217: the discovered firmware
 *    helper only if resolved and verified). The interpreter does not need it.
 */
#ifndef ROSETTA_HAL_H
#define ROSETTA_HAL_H

#include <stdint.h>

/* Abstract keys (bit indices of the key mask). */
enum {
    RK_UP = 0, RK_DOWN, RK_LEFT, RK_RIGHT,
    RK_SOFT1, RK_SOFT2, RK_SELECT, RK_BACK,
    RK_0, RK_1, RK_2, RK_3, RK_4, RK_5, RK_6, RK_7, RK_8, RK_9,
    RK_STAR, RK_HASH,
    RK_A, RK_B, RK_C, RK_D, RK_E, RK_F, RK_G, RK_H, RK_I, RK_J, RK_K,
    RK_L, RK_M, RK_N, RK_O, RK_P, RK_Q, RK_R, RK_S, RK_T, RK_U, RK_V,
    RK_W, RK_X, RK_Y, RK_Z,
    RK_SPACE, RK_ENTER,
    RK_COUNT
};

/* Text display policies. WRAP changes presentation only, not guest memory. */
enum { ROSETTA_TEXT_PAN = 0, ROSETTA_TEXT_FIT = 1, ROSETTA_TEXT_WRAP = 2 };

/* One directory entry reported by fs_find_first/fs_find_next.
 * name: host-style file name (no path), possibly long; DOS filters it
 * against 8.3 patterns itself.  attr: bit0 read-only, bit4 directory. */
typedef struct hal_dirent {
    char name[80];
    uint32_t size;
    uint8_t attr;
    uint16_t time;   /* DOS packed time (hh<<11|mm<<5|ss/2) — host converts */
    uint16_t date;   /* DOS packed date ((y-1980)<<9|mo<<5|d) */
} hal_dirent;

typedef struct rosetta_hal {
    void *ctx;

    /* Video: RGB565, native profile size.  Lock returns the live surface. */
    uint16_t *(*video_lock)(void *ctx, int *w, int *h);
    void (*video_present)(void *ctx);

    /* Input: returns the current pressed-key mask (1ull << RK_*). */
    uint64_t (*input_poll)(void *ctx);

    /* Storage (A: volume): 512-byte sectors, count >= 1.  0 on success. */
    int (*storage_read)(void *ctx, uint32_t lba, uint32_t count, void *buf);
    int (*storage_write)(void *ctx, uint32_t lba, uint32_t count, const void *buf);

    /* Audio: signed 16-bit mono PCM; rate is 11025 or 22050.  Returns the
     * number of frames accepted (0 = queue full, <0 = error). */
    int (*audio_write)(void *ctx, const int16_t *samples, int frames, int rate);

    /* Monotonic milliseconds. */
    uint64_t (*ticks_ms)(void *ctx);

    /* D-cache clean + I-cache invalidate for [start, start+len).  Required
     * for JIT code emission; may be NULL on hosts (engine treats NULL as a
     * no-op only when ROSETTA_JIT is disabled). */
    void (*cache_sync)(void *ctx, void *start, uint32_t len);

    /* Memory: ordinary host allocation. Executable permissions and cache
     * coherence for generated code must be established before enabling JIT. */
    void *(*alloc)(void *ctx, uint32_t size);
    void (*free)(void *ctx, void *ptr);

    /* --- host namespace ("C:" volume) ---
     * fs_open mode bits (as produced by the DOS layer):
     *   bit0 = write (else read-only), bit1 = create, bit2 = truncate.
     *   create && !truncate (mode 3) must behave O_EXCL (AH=5Bh). */
    int (*fs_open)(void *ctx, const char *path, int mode); /* -1 error, else handle */
    int (*fs_close)(void *ctx, int h);
    int32_t (*fs_read)(void *ctx, int h, void *buf, int32_t n);
    int32_t (*fs_write)(void *ctx, int h, const void *buf, int32_t n);
    int64_t (*fs_size)(void *ctx, int h);
    int64_t (*fs_seek)(void *ctx, int h, int64_t off, int whence); /* 0/1/2 */
    int (*fs_unlink)(void *ctx, const char *path);
    int (*fs_mkdir)(void *ctx, const char *path);
    int (*fs_rmdir)(void *ctx, const char *path);
    int (*fs_rename)(void *ctx, const char *from, const char *to);
    /* find_first resets the cursor for this pattern ("C:\DIR\*.*");
     * find_next advances.  0 = ok, -1 = exhausted. */
    int (*fs_find_first)(void *ctx, const char *pattern, hal_dirent *out);
    int (*fs_find_next)(void *ctx, hal_dirent *out);

    /* Optional queued BIOS key words (scan << 8 | ASCII). Return 1 when a
     * word was dequeued, 0 when empty. Unlike input_poll this preserves
     * repeated keystrokes and punctuation from virtual keyboards. */
    int (*key_read)(void *ctx, uint16_t *key);

    /* ROSETTA_TEXT_PAN, _FIT, or _WRAP; does not affect graphics modes. */
    int fit_text;
} rosetta_hal;

#endif /* ROSETTA_HAL_H */
