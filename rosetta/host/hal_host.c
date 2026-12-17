/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "hal_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>

#define HOST_MAX_FILES 64
#define HOST_MAX_DIRS  8

struct host_ctx {
    rosetta_hal hal;
    char root[512];
    char storage_path[512];
    FILE *storage;
    uint16_t *fb;
    int fbw, fbh;
    uint64_t keys;
    int key_delay;              /* polls remaining before keys show */
    int poll_count;
    int fs_fd[HOST_MAX_FILES];  /* index -> host fd (0 = free) */
    DIR *find_dir[HOST_MAX_DIRS];
    char find_dirpath[HOST_MAX_DIRS][400];
    int find_slot;
    struct timespec t0;
};

/* ------------------------------------------------------------- video --- */

static uint16_t *h_video_lock(void *ctx, int *w, int *h) {
    host_ctx *hc = (host_ctx *)ctx;
    if (w) *w = hc->fbw;
    if (h) *h = hc->fbh;
    return hc->fb;
}

static void h_video_present(void *ctx) {
    (void)ctx;                       /* host: nothing to push */
}

/* -------------------------------------------------------------- input --- */

static uint64_t h_input_poll(void *ctx) {
    host_ctx *hc = (host_ctx *)ctx;
    hc->poll_count++;
    if (hc->key_delay > 0) {
        hc->key_delay--;
        return 0;
    }
    return hc->keys;
}

/* ------------------------------------------------------------ storage --- */

static int h_storage_read(void *ctx, uint32_t lba, uint32_t count, void *buf) {
    host_ctx *hc = (host_ctx *)ctx;
    if (!hc->storage) return -1;
    if (fseek(hc->storage, (long)lba * 512, SEEK_SET) != 0) return -1;
    return fread(buf, 512, count, hc->storage) == count ? 0 : -1;
}

static int h_storage_write(void *ctx, uint32_t lba, uint32_t count,
                           const void *buf) {
    host_ctx *hc = (host_ctx *)ctx;
    if (!hc->storage) return -1;
    if (fseek(hc->storage, (long)lba * 512, SEEK_SET) != 0) return -1;
    return fwrite(buf, 512, count, hc->storage) == count ? 0 : -1;
}

/* -------------------------------------------------------------- audio --- */

static int h_audio_write(void *ctx, const int16_t *samples, int frames,
                         int rate) {
    (void)ctx; (void)samples; (void)rate;
    return frames;                  /* swallow: host has no speaker */
}

/* ------------------------------------------------------- misc HAL ------- */

static uint64_t h_ticks_ms(void *ctx) {
    host_ctx *hc = (host_ctx *)ctx;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)(now.tv_sec - hc->t0.tv_sec) * 1000u +
           (uint64_t)((now.tv_nsec - hc->t0.tv_nsec) / 1000000);
}

static void h_cache_sync(void *ctx, void *start, uint32_t len) {
    (void)ctx; (void)start; (void)len;   /* host: coherent caches */
}

static void *h_alloc(void *ctx, uint32_t size) {
    (void)ctx;
    return malloc(size ? size : 1);
}

static void h_free(void *ctx, void *ptr) {
    (void)ctx;
    free(ptr);
}

/* ---------------------------------------------------------------- fs ---- */

/* Resolve a DOS-layer path (relative, '/'-separated, no drive) into the
 * host root.  Rejects anything that climbs above the root. */
static int resolve(host_ctx *hc, const char *path, char *out, size_t cap) {
    if (!path) path = "";
    if (strstr(path, "..")) return -1;
    if (snprintf(out, cap, "%s/%s", hc->root, path) >= (int)cap) return -1;
    return 0;
}

/* Walk a path component-by-component, matching names case-insensitively:
 * DOS programs open UPPERCASE names ("USA-MS.IDX") while the staged host
 * files keep their original case. Returns 0 with the real path in out. */
static int join1(char *dst, size_t cap, const char *base, const char *comp) {
    int n;
    if (!base[0])
        n = snprintf(dst, cap, "%s", comp);
    else if (!strcmp(base, "/"))
        n = snprintf(dst, cap, "/%s", comp);
    else
        n = snprintf(dst, cap, "%s/%s", base, comp);
    return (n > 0 && n < (int)cap) ? 0 : -1;
}

static int fold_path(const char *full, char *out, size_t cap) {
    char work[600], base[600], cand[600];
    char *comp[64];
    int nc = 0, i;
    char *s;
    struct stat st;

    if (!full || strlen(full) >= sizeof work) return -1;
    memcpy(work, full, strlen(full) + 1);
    s = work;
    while (*s && nc < 64) {
        while (*s == '/') s++;
        if (!*s) break;
        comp[nc++] = s;
        while (*s && *s != '/') s++;
        if (*s) *s++ = 0;
    }
    base[0] = 0;
    if (full[0] == '/') strcpy(base, "/");
    for (i = 0; i < nc; i++) {
        if (join1(cand, sizeof cand, base, comp[i]) != 0) return -1;
        if (stat(cand, &st) == 0) {               /* exact match */
            snprintf(base, sizeof base, "%s", cand);
            continue;
        }
        {                                        /* case-insensitive scan */
            char parent[600];
            DIR *d;
            struct dirent *de;
            int found = 0;
            if (!base[0])
                snprintf(parent, sizeof parent, ".");
            else if (!strcmp(base, "/"))
                snprintf(parent, sizeof parent, "/");
            else
                snprintf(parent, sizeof parent, "%s", base);
            d = opendir(parent);
            if (!d) return -1;
            while ((de = readdir(d)) != NULL) {
                if (strcasecmp(de->d_name, comp[i]) == 0) {
                    if (join1(cand, sizeof cand, base, de->d_name) == 0) {
                        snprintf(base, sizeof base, "%s", cand);
                        found = 1;
                    }
                    break;
                }
            }
            closedir(d);
            if (!found) return -1;
        }
    }
    if (!base[0]) snprintf(base, sizeof base, ".");
    if (strlen(base) >= cap) return -1;
    snprintf(out, cap, "%s", base);
    return 0;
}

/* Resolve full to its real host casing when it exists (else keep as-is:
 * O_CREAT paths create the leaf with the name the guest typed). */
static void fold_existing(char *full, size_t cap) {
    char real[600];
    if (fold_path(full, real, sizeof real) == 0)
        snprintf(full, cap, "%s", real);
}

static int h_fs_open(void *ctx, const char *path, int mode) {
    host_ctx *hc = (host_ctx *)ctx;
    char full[600];
    int flags = (mode & 1) ? O_RDWR : O_RDONLY;
    int i, fd;
    if (resolve(hc, path, full, sizeof full) != 0) return -1;
    fold_existing(full, sizeof full);
    if (mode & 2) flags |= O_CREAT;
    if (mode & 4) flags |= O_TRUNC;
    if ((mode & 6) == 2) flags |= O_EXCL;      /* create && !trunc */
    fd = open(full, flags, 0644);
    if (getenv("ROSETTA_FSDBG"))
        fprintf(stderr, "[fs_open %s mode=%x -> fd=%d]\n", full, mode, fd);
    if (fd < 0) return -1;
    if (fd < 3) {                              /* keep 0/1/2 for stdio */
        int nfd = fcntl(fd, F_DUPFD, 3);
        close(fd);
        fd = nfd;
        if (fd < 0) return -1;
    }
    for (i = 0; i < HOST_MAX_FILES; i++)
        if (hc->fs_fd[i] == 0) { hc->fs_fd[i] = fd; return i + 1; }
    close(fd);
    return -1;
}

static int fd_of(host_ctx *hc, int h) {
    if (h < 1 || h > HOST_MAX_FILES) return -1;
    if (hc->fs_fd[h - 1] == 0) return -1;
    return hc->fs_fd[h - 1];
}

static int h_fs_close(void *ctx, int h) {
    host_ctx *hc = (host_ctx *)ctx;
    int fd = fd_of(hc, h);
    if (fd < 0) return -1;
    if (getenv("ROSETTA_FSDBG")) fprintf(stderr, "[fs_close h=%d fd=%d]\n", h, fd);
    close(fd);
    hc->fs_fd[h - 1] = 0;
    return 0;
}

static int32_t h_fs_read(void *ctx, int h, void *buf, int32_t n) {
    host_ctx *hc = (host_ctx *)ctx;
    int fd = fd_of(hc, h);
    if (fd < 0 || n < 0) return -1;
    return (int32_t)read(fd, buf, (size_t)n);
}

static int32_t h_fs_write(void *ctx, int h, const void *buf, int32_t n) {
    host_ctx *hc = (host_ctx *)ctx;
    int fd = fd_of(hc, h);
    if (fd < 0 || n < 0) return -1;
    {
        int32_t r = (int32_t)write(fd, buf, (size_t)n);
        if (getenv("ROSETTA_FSDBG"))
            fprintf(stderr, "[fs_write h=%d fd=%d n=%d -> %d]\n",
                    h, fd, n, r);
        return r;
    }
}

static int64_t h_fs_size(void *ctx, int h) {
    host_ctx *hc = (host_ctx *)ctx;
    struct stat st;
    int fd = fd_of(hc, h);
    if (fd < 0 || fstat(fd, &st) != 0) return -1;
    return (int64_t)st.st_size;
}

static int64_t h_fs_seek(void *ctx, int h, int64_t off, int whence) {
    host_ctx *hc = (host_ctx *)ctx;
    int fd = fd_of(hc, h);
    if (fd < 0) return -1;
    return (int64_t)lseek(fd, (off_t)off, whence);
}

static int h_fs_unlink(void *ctx, const char *path) {
    host_ctx *hc = (host_ctx *)ctx;
    char full[600];
    if (resolve(hc, path, full, sizeof full) != 0) return -1;
    fold_existing(full, sizeof full);
    return unlink(full);
}

static int h_fs_mkdir(void *ctx, const char *path) {
    host_ctx *hc = (host_ctx *)ctx;
    char full[600];
    if (resolve(hc, path, full, sizeof full) != 0) return -1;
    fold_existing(full, sizeof full);
    return mkdir(full, 0755);
}

static int h_fs_rmdir(void *ctx, const char *path) {
    host_ctx *hc = (host_ctx *)ctx;
    char full[600];
    if (resolve(hc, path, full, sizeof full) != 0) return -1;
    return rmdir(full);
}

static int h_fs_rename(void *ctx, const char *from, const char *to) {
    host_ctx *hc = (host_ctx *)ctx;
    char a[600], b[600];
    if (resolve(hc, from, a, sizeof a) != 0) return -1;
    if (resolve(hc, to, b, sizeof b) != 0) return -1;
    fold_existing(a, sizeof a);
    fold_existing(b, sizeof b);
    return rename(a, b);
}

/* DOS packed date/time from st_mtime. */
static void stat_to_dos(const struct stat *st, uint16_t *date,
                        uint16_t *time) {
    struct tm tmv;
    localtime_r(&st->st_mtime, &tmv);
    int y = tmv.tm_year + 1900;
    if (y < 1980) y = 1980;
    *date = (uint16_t)(((y - 1980) << 9) | ((tmv.tm_mon + 1) << 5) |
                       tmv.tm_mday);
    *time = (uint16_t)((tmv.tm_hour << 11) | (tmv.tm_min << 5) |
                       (tmv.tm_sec / 2));
}

static int fill_dirent(host_ctx *hc, const char *dirpath,
                       const struct dirent *de, hal_dirent *out) {
    char full[600];
    struct stat st;
    memset(out, 0, sizeof *out);
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) return -1;
    {
        size_t n = strlen(de->d_name);
        if (n >= sizeof out->name) n = sizeof out->name - 1;
        memcpy(out->name, de->d_name, n);
        out->name[n] = 0;
    }
    if (snprintf(full, sizeof full, "%s/%s", dirpath, de->d_name) >=
        (int)sizeof full)
        return -1;
    if (stat(full, &st) == 0) {
        out->size = (uint32_t)st.st_size;
        out->attr = S_ISDIR(st.st_mode) ? 0x10 : 0x00;
        stat_to_dos(&st, &out->date, &out->time);
    }
    (void)hc;
    return 0;
}

/* Pattern "DIR/SUB/wild*.txt": keep the directory part open, let the DOS
 * layer filter names (match11) — we return every entry of the dir. */
static int h_fs_find_next(void *ctx, hal_dirent *out);   /* fwd */

static int h_fs_find_first(void *ctx, const char *pattern,
                           hal_dirent *out) {
    host_ctx *hc = (host_ctx *)ctx;
    char dirpath[600], resolved[600];
    const char *slash;
    int i, slot = -1;

    for (i = 0; i < HOST_MAX_DIRS; i++)
        if (hc->find_dir[i]) { closedir(hc->find_dir[i]); hc->find_dir[i] = NULL; }

    slash = strrchr(pattern, '/');
    if (slash) {
        size_t n = (size_t)(slash - pattern);
        if (n >= sizeof dirpath) return -1;
        memcpy(dirpath, pattern, n);
        dirpath[n] = 0;
    } else {
        snprintf(dirpath, sizeof dirpath, ".");
    }
    if (resolve(hc, dirpath, resolved, sizeof resolved) != 0) return -1;
    fold_existing(resolved, sizeof resolved);
    for (i = 0; i < HOST_MAX_DIRS; i++)
        if (!hc->find_dir[i]) { slot = i; break; }
    if (slot < 0) return -1;
    hc->find_dir[slot] = opendir(resolved);
    if (!hc->find_dir[slot]) return -1;
    {
        size_t n = strlen(resolved);
        if (n >= sizeof hc->find_dirpath[slot])
            n = sizeof hc->find_dirpath[slot] - 1;
        memcpy(hc->find_dirpath[slot], resolved, n);
        hc->find_dirpath[slot][n] = 0;
    }
    hc->find_slot = slot;
    return h_fs_find_next(ctx, out);
}

static int h_fs_find_next(void *ctx, hal_dirent *out) {
    host_ctx *hc = (host_ctx *)ctx;
    struct dirent *de;
    int slot = hc->find_slot;
    if (slot < 0 || slot >= HOST_MAX_DIRS || !hc->find_dir[slot]) return -1;
    while ((de = readdir(hc->find_dir[slot])) != NULL) {
        if (fill_dirent(hc, hc->find_dirpath[slot], de, out) == 0)
            return 0;
    }
    closedir(hc->find_dir[slot]);
    hc->find_dir[slot] = NULL;
    return -1;
}

/* ------------------------------------------------------------ profile --- */

rosetta_hal *host_hal(host_ctx *hc) { return hc ? &hc->hal : NULL; }

host_ctx *host_create(const char *root, const char *storage,
                      int fbw, int fbh) {
    host_ctx *hc = (host_ctx *)calloc(1, sizeof *hc);
    if (!hc) return NULL;
    snprintf(hc->root, sizeof hc->root, "%s",
             root ? root : "/tmp/rosetta-c");
    if (storage) {
        snprintf(hc->storage_path, sizeof hc->storage_path, "%s", storage);
        hc->storage = fopen(storage, "r+b");
        if (!hc->storage) hc->storage = fopen(storage, "w+b");
        if (!hc->storage) { free(hc); return NULL; }
    }
    hc->fbw = fbw > 0 ? fbw : 320;
    hc->fbh = fbh > 0 ? fbh : 240;
    hc->fb = (uint16_t *)calloc((size_t)hc->fbw * hc->fbh, sizeof(uint16_t));
    if (!hc->fb) { if (hc->storage) fclose(hc->storage); free(hc); return NULL; }
    clock_gettime(CLOCK_MONOTONIC, &hc->t0);

    hc->hal.ctx = hc;
    hc->hal.video_lock = h_video_lock;
    hc->hal.video_present = h_video_present;
    hc->hal.input_poll = h_input_poll;
    hc->hal.storage_read = h_storage_read;
    hc->hal.storage_write = h_storage_write;
    hc->hal.audio_write = h_audio_write;
    hc->hal.ticks_ms = h_ticks_ms;
    hc->hal.cache_sync = h_cache_sync;
    hc->hal.alloc = h_alloc;
    hc->hal.free = h_free;
    hc->hal.fs_open = h_fs_open;
    hc->hal.fs_close = h_fs_close;
    hc->hal.fs_read = h_fs_read;
    hc->hal.fs_write = h_fs_write;
    hc->hal.fs_size = h_fs_size;
    hc->hal.fs_seek = h_fs_seek;
    hc->hal.fs_unlink = h_fs_unlink;
    hc->hal.fs_mkdir = h_fs_mkdir;
    hc->hal.fs_rmdir = h_fs_rmdir;
    hc->hal.fs_rename = h_fs_rename;
    hc->hal.fs_find_first = h_fs_find_first;
    hc->hal.fs_find_next = h_fs_find_next;
    return hc;
}

void host_destroy(host_ctx *hc) {
    int i;
    if (!hc) return;
    for (i = 0; i < HOST_MAX_FILES; i++)
        if (hc->fs_fd[i]) close(hc->fs_fd[i]);
    for (i = 0; i < HOST_MAX_DIRS; i++)
        if (hc->find_dir[i]) closedir(hc->find_dir[i]);
    if (hc->storage) fclose(hc->storage);
    free(hc->fb);
    free(hc);
}

void host_set_keys(host_ctx *hc, uint64_t mask, int after_polls) {
    hc->keys = mask;
    hc->key_delay = after_polls;
}

uint16_t *host_framebuffer(host_ctx *hc, int *w, int *h) {
    if (w) *w = hc->fbw;
    if (h) *h = hc->fbh;
    return hc->fb;
}

int host_dump_screen(host_ctx *hc, const char *path) {
    FILE *f = fopen(path, "wb");
    int x, y;
    if (!f) return -1;
    fprintf(f, "P5\n%d %d\n255\n", hc->fbw, hc->fbh);
    for (y = 0; y < hc->fbh; y++)
        for (x = 0; x < hc->fbw; x++) {
            uint16_t p = hc->fb[y * hc->fbw + x];
            uint8_t g = (uint8_t)(((p >> 11) & 31) * 255 / 31 * 3 / 5 +
                                  ((p >> 5) & 63) * 255 / 63 * 5 / 8 +
                                  (p & 31) * 255 / 31 * 3 / 8);
            fputc(g, f);
        }
    fclose(f);
    return 0;
}
