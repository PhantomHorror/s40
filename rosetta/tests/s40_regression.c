/* Host-model tests for the S40 adapter, not a claim of phone behavior. */
#include "../s40/hal_s40.h"
#include "../machine.h"
#include "s40/runtime.h"
#include "s40/video.h"
#include "firmware/bindings.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t panel[240*320];
static s40_event events[128];
static unsigned in_head, in_tail;
static uint32_t now, result[FW_API_DESCRIPTOR + API_CACHE_SYNC + 1];
uint32_t *s40_result = result;
static int closed, opened_flags;
static uint16_t opened_path[256];
void s40_pump(void) {}
int s40_poll_event(s40_event *e) { if(in_head==in_tail) return 0; *e=events[in_head++]; return 1; }
uint32_t s40_uptime_ms(void) { return now; }
void s40_set_root(const char *p) { (void)p; }
uint16_t *s40_video_open(unsigned w,unsigned h) { assert(w==240&&h==320); return panel; }
void s40_video_set_scale(unsigned scale) { assert(scale==S40_VIDEO_NATIVE); }
int s40_video_present(void) { return 0; }
void s40_video_close(void) {}
int fw_filesys_open(const uint16_t *p,unsigned f,unsigned m) {
    unsigned i=0; (void)m; opened_flags=(int)f;
    while ((opened_path[i]=p[i]) != 0 && i<254) i++;
    return 0; /* firmware descriptor zero is valid */
}
int fw_filesys_close(int fd) { assert(fd==0); closed++; return 0; }
int fw_filesys_read(int fd,void *p,unsigned n) { (void)fd;(void)p;(void)n;return 0; }
int fw_filesys_write(int fd,const void *p,unsigned n) { (void)fd;(void)p;return (int)n; }
int fw_filesys_lseek(int fd,int off,int whence) { (void)fd;(void)whence;return off; }
int fw_filesys_unlink(const uint16_t *p) { (void)p;return 0; }
int fw_filesys_mkdir(const uint16_t *p,unsigned mode) { (void)p;(void)mode;return 0; }
static void event_type(int key, int type) {
    assert(in_tail<128); events[in_tail].category=S40_EVENT_KEYBOARD;
    events[in_tail].type=type; events[in_tail++].value=key;
}
static void event(int key) { event_type(key, S40_KEY_DOWN); }
int main(void) {
    s40_rosetta *s=s40_rosetta_create("E:\\ROSETTA\\");
    rosetta_hal *h; uint16_t k,*p; int w,height,fd,i; machine *m;
    assert(s); h=s40_rosetta_hal(s);
    p=h->video_lock(h->ctx,&w,&height); assert(w==320 && height==200);
    p[0]=0xf800; h->video_present(h->ctx); assert(panel[239]==0xf800);
    /* On the counterclockwise-held handset, physical left is screen down. */
    event(S40_KEYCODE_SOFT_LEFT); event(S40_KEYCODE_LEFT); event(S40_KEYCODE_SELECT);
    h->input_poll(h->ctx); assert(h->key_read(h->ctx,&k) && k==0x1e61);
    /* Physical left reaches the bottom row; physical up wraps to its V. */
    event(S40_KEYCODE_LEFT); event(S40_KEYCODE_LEFT); event(S40_KEYCODE_UP);
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->fit_text == ROSETTA_TEXT_FIT && !h->key_read(h->ctx,&k));
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->fit_text == ROSETTA_TEXT_WRAP);
    event(S40_KEYCODE_DOWN); event(S40_KEYCODE_LEFT); event(S40_KEYCODE_SOFT_LEFT);
    h->input_poll(h->ctx);
    event(S40_KEYCODE_SOFT_RIGHT); h->input_poll(h->ctx);
    p=h->video_lock(h->ctx,&w,&height); assert(w==240 && height==280);
    p[0]=0x07e0; h->video_present(h->ctx); assert(panel[0]==0x07e0);
    /* The bar's T glyph (0x3f) must begin on the left, not be mirrored. */
    assert(panel[280*240] == 0xffff && panel[280*240+5] == 0xffff);
    assert(panel[280*240+6] == 0x2104 && panel[280*240+7] == 0x2104);
    assert(h->fit_text == ROSETTA_TEXT_WRAP);
    /* A quick physical star remains a literal wildcard. */
    event_type('*', S40_KEY_DOWN); event_type('*', S40_KEY_UP); h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x372a);
    /* Holding it switches view, without typing a star, and switches back. */
    event_type('*', S40_KEY_DOWN); event_type('*', S40_KEY_REPEAT); h->input_poll(h->ctx);
    now+=800; h->input_poll(h->ctx); assert(h->fit_text == ROSETTA_TEXT_FIT);
    now+=800; h->input_poll(h->ctx); assert(h->fit_text == ROSETTA_TEXT_FIT);
    event_type('*', S40_KEY_UP); h->input_poll(h->ctx); assert(!h->key_read(h->ctx,&k));
    event_type('*', S40_KEY_DOWN); h->input_poll(h->ctx);
    now+=800; h->input_poll(h->ctx); assert(h->fit_text == ROSETTA_TEXT_WRAP);
    event_type('*', S40_KEY_UP); h->input_poll(h->ctx); assert(!h->key_read(h->ctx,&k));
    event('2'); h->input_poll(h->ctx); assert(!h->key_read(h->ctx,&k));
    now+=800; h->input_poll(h->ctx); assert(h->key_read(h->ctx,&k) && k==0x1e61);
    event(S40_KEYCODE_SOFT_LEFT); event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x1071);
    /* Physical numeric keys and # still work with the virtual keyboard open. */
    event('#'); h->input_poll(h->ctx); assert(h->key_read(h->ctx,&k) && k==0x0e08);
    event('2'); event_type('2', S40_KEY_REPEAT); h->input_poll(h->ctx);
    now+=800; h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x1e61 && !h->key_read(h->ctx,&k));
    event('2'); event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x1e61);
    assert(h->key_read(h->ctx,&k) && k==0x1071);
    for(i=0;i<3;i++) event(S40_KEYCODE_DOWN);
    for(i=0;i<7;i++) event(S40_KEYCODE_RIGHT);
    event(S40_KEYCODE_SELECT); event(S40_KEYCODE_DOWN); event(S40_KEYCODE_SELECT);
    h->input_poll(h->ctx); assert(h->key_read(h->ctx,&k) && k==0x1709);
    /* View toggle: keyboard row 4, V after Escape. Changes presentation
     * only and must not emit a guest keystroke. */
    for(i=0;i<3;i++) event(S40_KEYCODE_DOWN);
    for(i=0;i<3;i++) event(S40_KEYCODE_RIGHT);
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->fit_text == ROSETTA_TEXT_FIT && !h->key_read(h->ctx,&k));
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->fit_text == ROSETTA_TEXT_WRAP && !h->key_read(h->ctx,&k));
    event(S40_KEYCODE_SOFT_LEFT); h->input_poll(h->ctx);
    fd=h->fs_open(h->ctx,"COMMAND.COM",0); assert(fd==1 && opened_flags==0);
    assert(opened_path[0]=='E' && opened_path[1]==':' && opened_path[11]=='C');
    assert(h->fs_close(h->ctx,fd)==0 && closed==1);
    assert(h->fs_open(h->ctx,"COMMAND.COM",3)<0); /* never truncate on exclusive create */
    fd=h->fs_open(h->ctx,"NEW.TXT",7); assert(fd==1 && opened_flags==0x302);
    assert(h->fs_close(h->ctx,fd)==0 && closed==2);
    assert(h->fs_open(h->ctx,"../escape",0)<0);
    assert(h->fs_find_first(h->ctx,"*.*",NULL)<0);
    m=machine_create(h); assert(m);
    /* Landscape guest mode 13h remains 320x200 plus its separate bar. */
    event(S40_KEYCODE_SOFT_RIGHT); h->input_poll(h->ctx);
    machine_cpu(m)->r[R_AX]=0x0013; bios_int(machine_bios(m),machine_cpu(m),0xe0);
    x86_write8(machine_cpu(m),0xa0000 + 320*200 - 1,4);
    bios_present(machine_bios(m));
    assert(panel[319*240 + (239-199)] == 0xa800);
    for(i=0;i<20;i++) event(S40_KEYCODE_UP);
    bios_poll(machine_bios(m));
    for(i=0;i<15;i++) { assert(bios_key_poll(machine_bios(m),&k)==0 && k==0x4800); }
    bios_poll(machine_bios(m));
    for(i=0;i<5;i++) { assert(bios_key_poll(machine_bios(m),&k)==0 && k==0x4800); }
    assert(bios_key_poll(machine_bios(m),&k)<0);
    machine_destroy(m); s40_rosetta_destroy(s);
    puts("PASS S40 HAL host-model regressions");
    return 0;
}
