/* SPDX-License-Identifier: MIT */
/* Experimental firmware-hosted adapter. See README for unsupported SDK
 * operations and the distinction between host tests and handset validation. */
#include "hal_s40.h"
/* Defined by bios.c, which includes the upstream font definition. */
extern char font8x8_basic[128][8];
#include "s40/runtime.h"
#include "s40/video.h"
#include "s40/audio.h"
#include "firmware/bindings.h"
#include "firmware/files.h"
#include "libc/path.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#define S40_FILES 32
#define KEY_QUEUE 64
struct s40_rosetta {
    rosetta_hal hal;
    char root[96];
    int files[S40_FILES];
    int disk;
    uint16_t *pixels, *panel, *bar;
    int frame_dirty, bar_y;
    uint32_t last_present;
    int landscape, keyboard, row, col, ctrl, alt, shift;
    uint16_t keys[KEY_QUEUE];
    unsigned head, tail;
    int tap_key, tap_index, digit_down, digit_held;
    uint32_t tap_at, digit_at, last_tick, star_at;
    int star_down, star_held;
    uint64_t tick_high;
};

static void enqueue(s40_rosetta *s, uint16_t word) {
    unsigned n = (s->tail + 1) % KEY_QUEUE;
    if (n != s->head) { s->keys[s->tail] = word; s->tail = n; }
}
static int queued_key(void *v, uint16_t *out) {
    s40_rosetta *s = v;
    if (s->head == s->tail) return 0;
    *out = s->keys[s->head]; s->head = (s->head + 1) % KEY_QUEUE;
    return 1;
}
static uint8_t scan_code(int ch) {
    static const uint8_t letters[26] = {
        0x1e,0x30,0x2e,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
        0x31,0x18,0x19,0x10,0x13,0x1f,0x14,0x16,0x2f,0x11,0x2d,0x15,0x2c
    };
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (ch >= 'a' && ch <= 'z') return letters[ch-'a'];
    if (ch >= '1' && ch <= '9') return (uint8_t)(ch-'1'+2);
    switch (ch) {
    case '0': return 0x0b; case '\r': return 0x1c; case 8: return 0x0e;
    case 27: return 1; case ' ': return 0x39; case '.': return 0x34;
    case '/': return 0x35; case '\\': return 0x2b; case '-': return 0x0c;
    case ':': return 0x27; case ',': return 0x33; case '*': return 0x37;
    case '#': return 0x04; case '=': return 0x0d; case '_': return 0x0c;
    default: return 0;
    }
}
static void emit(s40_rosetta *s, int ch) {
    uint8_t scan = scan_code(ch);
    if (!scan) return;
    if (s->shift && ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
    if (s->ctrl && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')))
        ch = (ch & 31);
    if (s->alt) ch = 0;
    enqueue(s, (uint16_t)(scan << 8 | (unsigned char)ch));
    s->ctrl = s->alt = s->shift = 0;
}
static const char *const taps[10] = {
    " 0", "1.,:-/\\_", "abc2", "def3", "ghi4", "jkl5", "mno6", "pqrs7", "tuv8", "wxyz9"
};
static void commit_tap(s40_rosetta *s) {
    if (s->tap_key >= 0) emit(s, taps[s->tap_key][s->tap_index]);
    s->tap_key = -1;
}
/* Values above ASCII denote modifier keys in the on-screen keyboard. */
enum { VK_CTRL = 256, VK_ALT, VK_VIEW, VK_TAB, VK_F1, VK_SHIFT = VK_F1 + 10 };
static const int keyboard[5][12] = {
    {'q','w','e','r','t','y','u','i','o','p',0,0},
    {'a','s','d','f','g','h','j','k','l',0,0,0},
    {'z','x','c','v','b','n','m',' ','*','#','=',0},
    {'\\',':','.','/','-',13,8,VK_CTRL,VK_ALT,27,VK_VIEW,VK_SHIFT},
    {VK_TAB,VK_F1,VK_F1+1,VK_F1+2,VK_F1+3,VK_F1+4,VK_F1+5,
     VK_F1+6,VK_F1+7,VK_F1+8,VK_F1+9,'_'}
};
static const int key_counts[5] = {10,9,11,12,12};
static void move_selection(s40_rosetta *s, int dx, int dy) {
    s->row = (s->row + dy + 5) % 5;
    s->col = (s->col + dx + key_counts[s->row]) % key_counts[s->row];
}
static void toggle_text_view(s40_rosetta *s) {
    s->hal.fit_text = s->hal.fit_text == ROSETTA_TEXT_WRAP ? ROSETTA_TEXT_FIT : ROSETTA_TEXT_WRAP;
}
static void activate(s40_rosetta *s) {
    int key = keyboard[s->row][s->col];
    if (key == VK_CTRL) s->ctrl = !s->ctrl;
    else if (key == VK_ALT) s->alt = !s->alt;
    else if (key == VK_SHIFT) s->shift = !s->shift;
    else if (key == VK_VIEW) toggle_text_view(s);
    else if (key == VK_TAB) enqueue(s, 0x0f09);
    else if (key >= VK_F1 && key <= VK_F1 + 9) enqueue(s, (uint16_t)((0x3b + key - VK_F1) << 8));
    else emit(s, key);
}
static void digit_hold(s40_rosetta *s, uint32_t now) {
    if (s->digit_down >= 0 && !s->digit_held && (uint32_t)(now - s->digit_at) >= 750) {
        s->tap_key = -1; /* replace the current pending multi-tap character */
        emit(s, '0' + s->digit_down);
        s->digit_held = 1;
    }
}
static void star_hold(s40_rosetta *s, uint32_t now) {
    if (s->star_down && !s->star_held && (uint32_t)(now - s->star_at) >= 750) {
        toggle_text_view(s);
        s->star_held = 1;
    }
}
/* Landscape is shown with the phone turned counterclockwise, so its physical
 * D-pad directions must turn with it when moving the visible selection. */
static int keyboard_direction(s40_rosetta *s, int k) {
    if (!s->landscape) return k;
    if (k == S40_KEYCODE_UP) return S40_KEYCODE_LEFT;
    if (k == S40_KEYCODE_DOWN) return S40_KEYCODE_RIGHT;
    if (k == S40_KEYCODE_LEFT) return S40_KEYCODE_DOWN;
    if (k == S40_KEYCODE_RIGHT) return S40_KEYCODE_UP;
    return k;
}
static uint64_t input_poll(void *v) {
    s40_rosetta *s = v;
    s40_event e;
    uint32_t now = s40_uptime_ms();
    s40_pump();
    while (s40_poll_event(&e)) {
        int k;
        if (e.category == S40_EVENT_FOCUS) s->frame_dirty = 1;
        if (e.category == S40_EVENT_FOCUS && e.type == S40_FOCUS_LOST) {
            commit_tap(s); s->ctrl = s->alt = s->shift = 0;
            s->digit_down = -1; s->digit_held = 0;
            s->star_down = s->star_held = 0;
            continue;
        }
        if (e.category != S40_EVENT_KEYBOARD) continue;
        k = s40_event_key(&e);
        /* Finish a held digit before an intervening key, so a later key-up
         * cannot emit a second, out-of-order character. */
        if (s->digit_down >= 0 && e.type == S40_KEY_DOWN && (k < '0' || k > '9')) {
            digit_hold(s, now);
            if (!s->digit_held) commit_tap(s);
            s->digit_down = -1; s->digit_held = 0;
        }
        if (k == '*') {
            if (e.type == S40_KEY_DOWN && !s->star_down) {
                commit_tap(s); s->star_down = 1; s->star_held = 0; s->star_at = now;
            } else if (e.type == S40_KEY_UP && s->star_down) {
                star_hold(s, now);
                if (!s->star_held) emit(s, '*');
                s->star_down = s->star_held = 0;
            }
            continue;
        }
        if (k >= '0' && k <= '9' && e.type == S40_KEY_UP) {
            if (s->digit_down == k - '0') {
                digit_hold(s, now);
                s->digit_down = -1; s->digit_held = 0;
            }
            continue;
        }
        if (e.type == S40_KEY_UP) continue;
        if (k == S40_KEYCODE_SOFT_LEFT && e.type == S40_KEY_DOWN) {
            commit_tap(s); s->keyboard = !s->keyboard; continue;
        }
        if (k == S40_KEYCODE_SOFT_RIGHT && e.type == S40_KEY_DOWN) {
            commit_tap(s); s->landscape = !s->landscape; continue;
        }
        if (s->keyboard) {
            int direction = keyboard_direction(s, k);
            if (direction == S40_KEYCODE_LEFT) { move_selection(s,-1,0); continue; }
            if (direction == S40_KEYCODE_RIGHT) { move_selection(s,1,0); continue; }
            if (direction == S40_KEYCODE_UP) { move_selection(s,0,-1); continue; }
            if (direction == S40_KEYCODE_DOWN) { move_selection(s,0,1); continue; }
            if (k == S40_KEYCODE_SELECT) { commit_tap(s); activate(s); continue; }
            /* Numeric keys and Backspace remain usable while the keyboard
             * is visible; only navigation and selection are intercepted. */
        }
        if (k >= '0' && k <= '9') {
            int n = k - '0';
            if (e.type != S40_KEY_DOWN) continue;
            if (s->digit_down >= 0) {
                if (s->digit_down == n) continue; /* duplicate down */
                digit_hold(s, now);
                s->digit_down = -1;
            }
            if (s->tap_key == n && (uint32_t)(now - s->tap_at) < 750)
                s->tap_index = (s->tap_index + 1) % (int)strlen(taps[n]);
            else { commit_tap(s); s->tap_key = n; s->tap_index = 0; }
            s->tap_at = now;
            s->digit_down = n; s->digit_at = now; s->digit_held = 0;
        } else {
            commit_tap(s);
            k = keyboard_direction(s, k); /* arrows follow the displayed orientation */
            if (k == S40_KEYCODE_UP) enqueue(s, 0x4800);
            else if (k == S40_KEYCODE_DOWN) enqueue(s, 0x5000);
            else if (k == S40_KEYCODE_LEFT) enqueue(s, 0x4b00);
            else if (k == S40_KEYCODE_RIGHT) enqueue(s, 0x4d00);
            else if (k == S40_KEYCODE_SELECT || k == '\n') emit(s, '\r');
            else if (k == '#' || k == S40_KEYCODE_BACKSPACE) emit(s, 8);
            else if (k >= 32 && k < 127) emit(s, k);
        }
    }
    digit_hold(s, now);
    if (s->digit_down < 0 && s->tap_key >= 0 && (uint32_t)(now - s->tap_at) >= 750) commit_tap(s);
    star_hold(s, now);
    return 0;
}
static uint16_t *video_lock(void *v, int *w, int *h) {
    s40_rosetta *s = v;
    *w = s->landscape ? 320 : 240;
    *h = s->landscape ? 200 : 280;
    return s->pixels;
}
static void panel_pixel(s40_rosetta *s, int x, int y, uint16_t color) {
    uint16_t *dst = s->landscape ? s->panel + x * 240 + (239 - y) : s->panel + y * 240 + x;
    if (*dst != color) { *dst = color; s->frame_dirty = 1; }
}
static void pixel(s40_rosetta *s, int x, int y, uint16_t color) {
    if (s->bar && y >= s->bar_y) s->bar[(y - s->bar_y) * (s->landscape ? 320 : 240) + x] = color;
    else panel_pixel(s, x, y, color);
}
static void character(s40_rosetta *s, int x, int y, char ch, uint16_t color) {
    const uint8_t *glyph = (const uint8_t *)font8x8_basic[(unsigned char)ch & 127];
    int i, j, w = s->landscape ? 320 : 240, h = s->landscape ? 240 : 320;
    for (j = 0; j < 8; j++) for (i = 0; i < 8; i++)
        if (x+i < w && y+j < h && (glyph[j] & (1u << i))) pixel(s,x+i,y+j,color);
}
static void label(s40_rosetta *s, int x, int y, const char *p, uint16_t color) {
    while (*p) { character(s,x,y,*p++,color); x += 8; }
}
static void present(void *v) {
    s40_rosetta *s = v;
    int x,y, w=s->landscape?320:240, guest_h=s->landscape?200:280;
    uint16_t bar[320 * 40];
    s->bar = NULL;
    for (y=0;y<guest_h;y++) for (x=0;x<w;x++) pixel(s,x,y,s->pixels[y*w+x]);
    s->bar = bar; s->bar_y = guest_h;
    for (y=guest_h;y<guest_h+40;y++) for (x=0;x<w;x++) pixel(s,x,y,0x2104);
    if (s->keyboard) {
        int r,c;
        for (r=0;r<5;r++) for (c=0;c<key_counts[r];c++) {
            int k=keyboard[r][c]; char text[4]; const char *p=text;
            if (k==VK_CTRL) p="^"; else if (k==VK_ALT) p="@"; else if (k==VK_VIEW) p="V";
            else if (k==VK_SHIFT) p="Sh";
            else if (k==VK_TAB) p="T";
            else if (k>=VK_F1 && k<=VK_F1+9) { text[0]='F'; text[1]=(char)('1'+k-VK_F1); text[2]=0; if (k==VK_F1+9) text[1]='0'; }
            else if (k==13) p="E"; else if (k==8) p="B"; else if (k==27) p="X";
            else if (k==' ') p="S"; else { text[0]=(char)k; text[1]=0; }
            label(s,c*16,guest_h+r*8,p,(r==s->row && c==s->col)?0xffe0:
                  ((k==VK_CTRL && s->ctrl) || (k==VK_ALT && s->alt) ||
                   (k==VK_SHIFT && s->shift))?0x07e0:0xffff);
        }
        {
            int k = keyboard[s->row][s->col];
            const char *hint = k == 13 ? "Enter" : k == 8 ? "Bksp" : k == 27 ? "Esc" :
                               k == ' ' ? "Space" : k == VK_CTRL ? "Ctrl" :
                               k == VK_ALT ? "Alt" : k == VK_VIEW ? "View" :
                               k == VK_TAB ? "Tab" : k == VK_SHIFT ? "Shift" :
                               k == VK_F1 + 9 ? "F10" :
                               (k >= VK_F1 && k < VK_F1 + 9) ? "F1-F9" : "Type";
            label(s,200,guest_h,hint,0x7bef);
            label(s,200,guest_h+8,"Hold",0x7bef);
            label(s,200,guest_h+16,"0-9",0x7bef);
            label(s,200,guest_h+24,"=num",0x7bef);
            label(s,200,guest_h+32,"1=_",0x7bef);
        }
    } else {
        char status[40];
        if (s->tap_key >= 0) snprintf(status,sizeof status,"T9: %c",taps[s->tap_key][s->tap_index]);
        else snprintf(status,sizeof status,"T9  Left:keys  Right:rotate");
        label(s,0,guest_h,status,0xffff);
        label(s,0,guest_h+8,"#=Back  Select=Enter",0x7bef);
        label(s,0,guest_h+16,"Hold *=View  Tap *=*",0xffff);
        label(s,0,guest_h+24,s->disk>=0?"A.IMG open":"A.IMG unavailable",0x7bef);
        label(s,0,guest_h+32,"Hold 0-9=num  1 has _",0x7bef);
    }
    s->bar = NULL;
    for (y=0;y<40;y++) for (x=0;x<w;x++) panel_pixel(s,x,guest_h+y,bar[y*w+x]);
    /* Refresh periodically as well, so an external foreground redraw does not
     * leave stale LCD content. Never clear dirty after a failed present. */
    if (s->frame_dirty || (uint32_t)(s40_uptime_ms()-s->last_present) >= 1000) {
        if (s40_video_present() == 0) { s->frame_dirty = 0; s->last_present = s40_uptime_ms(); }
    }
}
static uint64_t ticks(void *v) {
    s40_rosetta *s=v; uint32_t n=s40_uptime_ms();
    if (n < s->last_tick) s->tick_high += (uint64_t)1 << 32;
    s->last_tick=n; return s->tick_high | n;
}
static void *allocate(void *v, uint32_t n) { (void)v; return malloc(n); }
static void release(void *v, void *p) { (void)v; free(p); }
static void cache_sync(void *v, void *p, uint32_t n) {
    typedef void (*sync_fn)(void *, unsigned);
    sync_fn sync = (sync_fn)(uintptr_t)s40_result[FW_API_DESCRIPTOR + API_CACHE_SYNC];
    (void)v; if (sync) sync(p,n);
}
static int storage_transfer(s40_rosetta *s, uint32_t lba, uint32_t count, void *buf, int write) {
    uint32_t off, bytes;
    int n;
    if (s->disk < 0 || !count || !buf || lba > (uint32_t)INT_MAX / 512) return -1;
    off = lba * 512;
    if (count > ((uint32_t)INT_MAX - off) / 512) return -1;
    bytes = count * 512;
    if (fw_filesys_lseek(s->disk, (int)off, SEEK_SET) != (int)off) return -1;
    n = write ? fw_filesys_write(s->disk, buf, bytes) : fw_filesys_read(s->disk, buf, bytes);
    return n == (int)bytes ? 0 : -1;
}
static int storage_read(void *v,uint32_t lba,uint32_t count,void *buf) {
    return storage_transfer(v,lba,count,buf,0);
}
static int storage_write(void *v,uint32_t lba,uint32_t count,const void *buf) {
    return storage_transfer(v,lba,count,(void *)buf,1);
}
static int audio_write(void *v,const int16_t *p,int n,int rate) {
    (void)v; (void)p; (void)n; (void)rate; return 0; /* no speaker producer yet */
}
static int path16(s40_rosetta *s,const char *path,uint16_t *out) {
    /* DOS's C: is a namespace under root, never a firmware drive override. */
    if (!path || strchr(path,':') || strstr(path,"..")) return 0;
    while (*path=='/' || *path=='\\') path++;
    return s40_path16(s->root,path,out,FW_FILE_PATH_UNITS);
}
static int fs_open(void *v,const char *path,int mode) {
    s40_rosetta *s=v; uint16_t p[FW_FILE_PATH_UNITS]; unsigned flags; int i,fd;
    if (!path16(s,path,p)) return -1;
    /* The published firmware ABI lacks atomic O_EXCL. Do not silently
     * replace a file on DOS create-new (mode 3). */
    if ((mode & 6)==2) return -1;
    for(i=0;i<S40_FILES && s->files[i]>=0;i++) {}
    if(i==S40_FILES) return -1;
    flags=(mode&1)?FW_FILE_READ_WRITE:FW_FILE_READ_ONLY;
    if(mode&2) flags|=FW_FILE_CREATE;
    if(mode&4) flags|=FW_FILE_TRUNCATE;
    fd=fw_filesys_open(p,flags,FW_FILE_OWNER_READ_WRITE);
    if(fd<0) return -1;
    s->files[i]=fd;
    return i+1;
}
static int fd_of(s40_rosetta *s,int h) { return h>0 && h<=S40_FILES ? s->files[h-1] : -1; }
static int fs_close(void *v,int h) {
    s40_rosetta *s=v; int fd=fd_of(s,h), rc;
    if(fd<0) return -1;
    rc=fw_filesys_close(fd); s->files[h-1]=-1;
    return rc<0?-1:0;
}
static int32_t fs_read(void *v,int h,void *b,int32_t n) { int fd=fd_of(v,h); return fd<0||n<0?-1:fw_filesys_read(fd,b,(unsigned)n); }
static int32_t fs_write(void *v,int h,const void *b,int32_t n) { int fd=fd_of(v,h); return fd<0||n<0?-1:fw_filesys_write(fd,b,(unsigned)n); }
static int64_t fs_seek(void *v,int h,int64_t off,int whence) {
    int fd=fd_of(v,h); if(fd<0 || off<INT_MIN || off>INT_MAX || whence<0 || whence>2) return -1;
    return fw_filesys_lseek(fd,(int)off,whence);
}
static int64_t fs_size(void *v,int h) {
    int fd=fd_of(v,h),pos,end;
    if(fd<0 || (pos=fw_filesys_lseek(fd,0,SEEK_CUR))<0) return -1;
    end=fw_filesys_lseek(fd,0,SEEK_END);
    if(fw_filesys_lseek(fd,pos,SEEK_SET)<0) return -1;
    return end;
}
static int fs_unlink(void *v,const char *p) { uint16_t path[FW_FILE_PATH_UNITS]; return path16(v,p,path)?fw_filesys_unlink(path):-1; }
static int fs_mkdir(void *v,const char *p) { uint16_t path[FW_FILE_PATH_UNITS]; return path16(v,p,path)?fw_filesys_mkdir(path,0700):-1; }
static int fs_unsupported(void *v,const char *p) { (void)v;(void)p;return -1; }
static int fs_rename_unsupported(void *v,const char *a,const char *b) { (void)v;(void)a;(void)b;return -1; }
static int find_first(void *v,const char *p,hal_dirent *e) { (void)v;(void)p;(void)e;return -1; }
static int find_next(void *v,hal_dirent *e) { (void)v;(void)e;return -1; }

s40_rosetta *s40_rosetta_create(const char *root) {
    s40_rosetta *s; int i; size_t n;
    if (!root || (n=strlen(root))<3 || n>=96 || root[1]!=':' || root[n-1]!='\\') return NULL;
    s=calloc(1,sizeof *s); if(!s) return NULL;
    s->disk=-1; s->frame_dirty=1;
    memcpy(s->root,root,n+1); s->tap_key=-1; s->digit_down=-1; s->landscape=1;
    for(i=0;i<S40_FILES;i++) s->files[i]=-1;
    s->pixels=calloc(320*280,sizeof *s->pixels);
    s->panel=s40_video_open(240,320);
    if(!s->pixels || !s->panel) { s40_rosetta_destroy(s); return NULL; }
    s40_video_set_scale(S40_VIDEO_NATIVE);
    {
        uint16_t path[FW_FILE_PATH_UNITS];
        if (path16(s,"A.IMG",path))
            s->disk=fw_filesys_open(path,FW_FILE_READ_WRITE,FW_FILE_OWNER_READ_WRITE);
    }
    s->hal.ctx=s; s->hal.video_lock=video_lock; s->hal.video_present=present;
    s->hal.input_poll=input_poll; s->hal.key_read=queued_key;
    s->hal.fit_text=ROSETTA_TEXT_WRAP;
    s->hal.storage_read=storage_read; s->hal.storage_write=storage_write;
    s->hal.audio_write=audio_write; s->hal.ticks_ms=ticks; s->hal.cache_sync=cache_sync;
    s->hal.alloc=allocate; s->hal.free=release;
    s->hal.fs_open=fs_open; s->hal.fs_close=fs_close; s->hal.fs_read=fs_read;
    s->hal.fs_write=fs_write; s->hal.fs_size=fs_size; s->hal.fs_seek=fs_seek;
    s->hal.fs_unlink=fs_unlink; s->hal.fs_mkdir=fs_mkdir; s->hal.fs_rmdir=fs_unsupported;
    s->hal.fs_rename=fs_rename_unsupported; s->hal.fs_find_first=find_first; s->hal.fs_find_next=find_next;
    return s;
}
void s40_rosetta_destroy(s40_rosetta *s) {
    int i; if(!s) return;
    for(i=0;i<S40_FILES;i++) if(s->files[i]>=0) fw_filesys_close(s->files[i]);
    if(s->disk >= 0) fw_filesys_close(s->disk);
    if(s->panel) s40_video_close();
    free(s->pixels); free(s);
}
rosetta_hal *s40_rosetta_hal(s40_rosetta *s) { return s?&s->hal:NULL; }
