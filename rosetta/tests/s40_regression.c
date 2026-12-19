/* Host-model tests for the S40 adapter, not a claim of phone behavior. */
#include "../s40/hal_s40.h"
#include "../machine.h"
#include "s40/runtime.h"
#include "s40/video.h"
#include "firmware/bindings.h"
#include "firmware/files.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t panel[240*320];
static s40_event events[256];
static unsigned in_head, in_tail;
static uint32_t now, result[FW_API_DESCRIPTOR + API_CACHE_SYNC + 1];
uint32_t *s40_result = result;
static int closed, opened_flags, video_open_fails, video_closed, presented;
static int disk_enabled, disk_offset, disk_closed, disk_short;
static unsigned char disk_bytes[2048];
static uint16_t opened_path[256];
void s40_pump(void) {}
int s40_poll_event(s40_event *e) { if(in_head==in_tail) return 0; *e=events[in_head++]; return 1; }
uint32_t s40_uptime_ms(void) { return now; }
void s40_set_root(const char *p) { (void)p; }
uint16_t *s40_video_open(unsigned w,unsigned h) { assert(w==240&&h==320); return video_open_fails ? NULL : panel; }
void s40_video_set_scale(unsigned scale) { assert(scale==S40_VIDEO_NATIVE); }
int s40_video_present(void) { presented++; return 0; }
void s40_video_close(void) { video_closed++; }
int fw_filesys_open(const uint16_t *p,unsigned f,unsigned m) {
    unsigned i=0; (void)m; opened_flags=(int)f;
    while ((opened_path[i]=p[i]) != 0 && i<254) i++;
    if (p[11]=='A' && p[12]=='.') return disk_enabled ? 0 : -1;
    return 1;
}
int fw_filesys_close(int fd) { if(fd==0) disk_closed++; else { assert(fd==1); closed++; } return 0; }
int fw_filesys_read(int fd,void *p,unsigned n) {
    if(fd!=0) return 0;
    if(disk_short || disk_offset<0 || n>sizeof(disk_bytes)-(unsigned)disk_offset) return 0;
    memcpy(p,disk_bytes+disk_offset,n); disk_offset+=(int)n; return (int)n;
}
int fw_filesys_write(int fd,const void *p,unsigned n) {
    if(fd!=0) return (int)n;
    if(disk_short || disk_offset<0 || n>sizeof(disk_bytes)-(unsigned)disk_offset) return 0;
    memcpy(disk_bytes+disk_offset,p,n); disk_offset+=(int)n; return (int)n;
}
int fw_filesys_lseek(int fd,int off,int whence) {
    if(fd==0) { if(whence!=0 || off<0 || off>(int)sizeof(disk_bytes)) return -1; disk_offset=off; }
    return off;
}
int fw_filesys_unlink(const uint16_t *p) { (void)p;return 0; }
int fw_filesys_mkdir(const uint16_t *p,unsigned mode) { (void)p;(void)mode;return 0; }
static void event_type(int key, int type) {
    assert(in_tail<256); events[in_tail].category=S40_EVENT_KEYBOARD;
    events[in_tail].type=type; events[in_tail++].value=key;
}
static void event(int key) {
    event_type(key, S40_KEY_DOWN);
    if (key >= '0' && key <= '9') event_type(key, S40_KEY_UP);
}
int main(void) {
    s40_rosetta *s=s40_rosetta_create("E:\\ROSETTA\\");
    rosetta_hal *h; uint16_t k,*p; int w,height,fd,i; machine *m;
    assert(s); h=s40_rosetta_hal(s);
    p=h->video_lock(h->ctx,&w,&height); assert(w==320 && height==200);
    p[0]=0xf800; h->video_present(h->ctx); assert(panel[239]==0xf800 && presented==1);
    h->video_present(h->ctx); assert(presented==1); /* identical frame */
    p[1]=0x001f; h->video_present(h->ctx); assert(presented==2);
    now+=1001; h->video_present(h->ctx); assert(presented==3); /* refresh */
    /* On the counterclockwise-held handset, physical left is screen down. */
    event(S40_KEYCODE_SOFT_LEFT); event(S40_KEYCODE_LEFT); event(S40_KEYCODE_SELECT);
    h->input_poll(h->ctx); assert(h->key_read(h->ctx,&k) && k==0x1e61);
    h->video_present(h->ctx); assert(presented==4); /* status/keyboard changed */
    h->video_present(h->ctx); assert(presented==4);
    /* Physical left reaches the bottom row; physical up wraps to its V. */
    event(S40_KEYCODE_LEFT); event(S40_KEYCODE_LEFT); event(S40_KEYCODE_UP); event(S40_KEYCODE_UP);
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->fit_text == ROSETTA_TEXT_FIT && !h->key_read(h->ctx,&k));
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->fit_text == ROSETTA_TEXT_WRAP);
    event(S40_KEYCODE_DOWN); event(S40_KEYCODE_DOWN); event(S40_KEYCODE_LEFT); event(S40_KEYCODE_LEFT); event(S40_KEYCODE_SOFT_LEFT);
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
    /* Eight short taps on 1 cycle to underscore. */
    for(i=0;i<8;i++) event('1');
    h->input_poll(h->ctx); now+=800; h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x0c5f && !h->key_read(h->ctx,&k));
    /* Holding a physical digit commits that digit exactly once, even across
     * a repeat and release. A short press still gives the multi-tap letter. */
    event_type('2',S40_KEY_DOWN); h->input_poll(h->ctx); now+=800;
    event_type('2',S40_KEY_REPEAT); h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x0332 && !h->key_read(h->ctx,&k));
    event_type('2',S40_KEY_UP); h->input_poll(h->ctx); assert(!h->key_read(h->ctx,&k));
    /* An intervening key commits the short tap in order, no late digit. */
    event_type('2',S40_KEY_DOWN); event('#'); event_type('2',S40_KEY_UP);
    h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x1e61);
    assert(h->key_read(h->ctx,&k) && k==0x0e08 && !h->key_read(h->ctx,&k));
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
    event(S40_KEYCODE_SELECT); event(S40_KEYCODE_DOWN); event(S40_KEYCODE_DOWN); event(S40_KEYCODE_SELECT);
    h->input_poll(h->ctx); assert(h->key_read(h->ctx,&k) && k==0x1709);
    /* View toggle: keyboard row 4, V after Escape. Changes presentation
     * only and must not emit a guest keystroke. */
    for(i=0;i<3;i++) event(S40_KEYCODE_DOWN);
    for(i=0;i<3;i++) event(S40_KEYCODE_RIGHT);
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->fit_text == ROSETTA_TEXT_FIT && !h->key_read(h->ctx,&k));
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->fit_text == ROSETTA_TEXT_WRAP && !h->key_read(h->ctx,&k));
    /* Shift is one-shot, so the virtual y can answer uppercase-Y prompts. */
    event(S40_KEYCODE_RIGHT); event(S40_KEYCODE_SELECT); /* Shift */
    event(S40_KEYCODE_DOWN); event(S40_KEYCODE_DOWN); /* row 1, col 1 */
    for(i=0;i<4;i++) event(S40_KEYCODE_RIGHT); /* y */
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x1559);
    event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x1579);
    for(i=0;i<3;i++) event(S40_KEYCODE_DOWN);
    for(i=0;i<5;i++) event(S40_KEYCODE_RIGHT); /* V */
    /* Fifth row contains literal underscore, Tab and F1. */
    event(S40_KEYCODE_DOWN); event(S40_KEYCODE_RIGHT); event(S40_KEYCODE_SELECT);
    event(S40_KEYCODE_RIGHT); event(S40_KEYCODE_SELECT);
    event(S40_KEYCODE_RIGHT); event(S40_KEYCODE_SELECT); h->input_poll(h->ctx);
    assert(h->key_read(h->ctx,&k) && k==0x0c5f);
    assert(h->key_read(h->ctx,&k) && k==0x0f09);
    assert(h->key_read(h->ctx,&k) && k==0x3b00);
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
    /* End-to-end guest INT 16h read of a D-pad arrow, not merely HAL dequeue.
     * This does not model applications that hook the physical keyboard IRQ. */
    {
        x86 *cpu = machine_cpu(m);
        static const uint8_t prog[] = {0xb4,0x00,0xcd,0x16,0xf4};
        cpu->seg[S_CS]=0x1000; cpu->seg[S_SS]=0x2000;
        cpu->ip=0x100; cpu->r[R_SP]=0xfffe; cpu->flags=0x202;
        for (i=0;i<(int)sizeof prog;i++) x86_write8(cpu,0x10100+i,prog[i]);
        event(S40_KEYCODE_DOWN); bios_poll(machine_bios(m));
        assert(x86_run(cpu)==X86_STOP_HLT && cpu->r[R_AX]==0x5000);
        machine_reset(m);
        /* INT 16h status updates ZF but must not clear caller's IF or CF. */
        { static const uint8_t check[] = {0xb4,0x01,0xcd,0x16,0xf4};
          cpu->seg[S_CS]=0x1000; cpu->seg[S_SS]=0x2000;
          cpu->ip=0x100; cpu->r[R_SP]=0xfffe; cpu->flags=0x203;
          for (i=0;i<(int)sizeof check;i++) x86_write8(cpu,0x10100+i,check[i]);
          assert(x86_run(cpu)==X86_STOP_HLT);
          assert((cpu->flags & (F_IF|F_CF|F_ZF)) == (F_IF|F_CF|F_ZF));
        }
        machine_reset(m);
        /* DOS AH=08h must return extended arrows as 00h then scan code. */
        { static const uint8_t dos_read[] = {0xb4,0x08,0xcd,0x21,0x88,0xc3,
                                             0xb4,0x08,0xcd,0x21,0xf4};
          cpu->seg[S_CS]=0x1000; cpu->seg[S_SS]=0x2000;
          cpu->ip=0x100; cpu->r[R_SP]=0xfffe; cpu->flags=0x202; cpu->budget=100;
          for (i=0;i<(int)sizeof dos_read;i++) x86_write8(cpu,0x10100+i,dos_read[i]);
          event(S40_KEYCODE_DOWN); bios_poll(machine_bios(m));
          assert(x86_run(cpu)==X86_STOP_HLT && (cpu->r[R_BX]&0xff)==0 && (cpu->r[R_AX]&0xff)==0x50);
        }
        machine_reset(m);
        /* DOS non-blocking AH=06h also returns both bytes and then sets ZF. */
        { static const uint8_t dos_poll[] = {0xb2,0xff,0xb4,0x06,0xcd,0x21,0x88,0xc3,
                                             0xb4,0x06,0xcd,0x21,0x88,0xc7,
                                             0xb4,0x06,0xcd,0x21,0xf4};
          cpu->seg[S_CS]=0x1000; cpu->seg[S_SS]=0x2000;
          cpu->ip=0x100; cpu->r[R_SP]=0xfffe; cpu->flags=0x202; cpu->budget=100;
          for (i=0;i<(int)sizeof dos_poll;i++) x86_write8(cpu,0x10100+i,dos_poll[i]);
          event(S40_KEYCODE_DOWN); bios_poll(machine_bios(m));
          assert(x86_run(cpu)==X86_STOP_HLT && cpu->r[R_BX]==0x5000);
          assert((cpu->flags & (F_IF|F_ZF)) == (F_IF|F_ZF));
          assert(cpu->r[R_AX] == 0x0600); /* empty: AL=0, AH preserved */
        }
        machine_reset(m);
        /* An application can read both bytes of an extended key by issuing
         * INT 21h twice without reloading AH. Test all character-input APIs. */
        {
          static const int functions[] = {0x01, 0x06, 0x07, 0x08};
          uint8_t read_twice[] = {0xb4,0x00,0xb2,0xff,0xcd,0x21,0x9c,0x59,
                                  0x89,0xc3,0xcd,0x21,0x9c,0x5e,0xf4};
          int f, j, ordinary;
          for (f=0;f<4;f++) for (ordinary=0;ordinary<2;ordinary++) {
            machine_reset(m); read_twice[1]=(uint8_t)functions[f];
            cpu->seg[S_CS]=0x1000; cpu->seg[S_SS]=0x2000;
            cpu->ip=0x100; cpu->r[R_SP]=0xfffe; cpu->flags=0x202; cpu->budget=100;
            for (j=0;j<(int)sizeof read_twice;j++) x86_write8(cpu,0x10100+j,read_twice[j]);
            if (!ordinary) {
              event(S40_KEYCODE_DOWN); bios_poll(machine_bios(m));
            } else {
              /* Two normal BIOS key words, read without reloading AH. */
              x86_write16(cpu,0x41a,0x41e); x86_write16(cpu,0x41c,0x422);
              x86_write16(cpu,0x41e,0x1e61); x86_write16(cpu,0x420,0x3062);
            }
            assert(x86_run(cpu)==X86_STOP_HLT);
            assert(cpu->r[R_BX]==((functions[f]<<8)|(ordinary ? 'a' : 0)));
            assert(cpu->r[R_AX]==((functions[f]<<8)|(ordinary ? 'b' : 0x50)));
            if (functions[f]==0x06) {
              assert(!(cpu->r[R_CX]&F_ZF)); /* first byte available, even if 00 */
              assert(!(cpu->r[R_SI]&F_ZF)); /* second byte available */
            }
          }
        }
        machine_reset(m);
        /* All four D-pad directions, in both orientations, reach guest BIOS
         * and DOS polling APIs when the overlay is closed. This models SDK
         * events; it is not a substitute for reading the phone's real keys. */
        {
          static const int physical[] = {S40_KEYCODE_UP, S40_KEYCODE_DOWN,
                                         S40_KEYCODE_LEFT, S40_KEYCODE_RIGHT};
          static const unsigned scans[2][4] = {{0x48,0x50,0x4b,0x4d},
                                               {0x4b,0x4d,0x50,0x48}};
          static const uint8_t bios_test[] = {0xb4,0x01,0xcd,0x16,0x74,0x05,
                                              0xb4,0x00,0xcd,0x16,0xf4,0xf4};
          static const uint8_t dos_test[] = {0xb4,0x08,0xcd,0x21,0x88,0xc3,
                                             0xb4,0x08,0xcd,0x21,0xf4};
          int orient, direction, api, j;
          for (orient=0;orient<2;orient++) {
            if (orient) { event(S40_KEYCODE_SOFT_RIGHT); h->input_poll(h->ctx); }
            for (direction=0;direction<4;direction++) for (api=0;api<2;api++) {
              const uint8_t *program = api ? dos_test : bios_test;
              int size = api ? (int)sizeof dos_test : (int)sizeof bios_test;
              machine_reset(m);
              cpu->seg[S_CS]=0x1000; cpu->seg[S_SS]=0x2000;
              cpu->ip=0x100; cpu->r[R_SP]=0xfffe; cpu->flags=0x202; cpu->budget=100;
              for (j=0;j<size;j++) x86_write8(cpu,0x10100+j,program[j]);
              event(physical[direction]); bios_poll(machine_bios(m));
              assert(x86_run(cpu)==X86_STOP_HLT);
              if (api) assert((cpu->r[R_BX]&0xff)==0 && (cpu->r[R_AX]&0xff)==scans[orient][direction]);
              else assert(cpu->r[R_AX]==(scans[orient][direction]<<8));
            }
          }
          event(S40_KEYCODE_SOFT_RIGHT); h->input_poll(h->ctx); /* portrait again */
        }
        machine_reset(m);
    }
    /* Landscape guest mode 13h remains 320x200 plus its separate bar. */
    event(S40_KEYCODE_SOFT_RIGHT); h->input_poll(h->ctx);
    machine_cpu(m)->r[R_AX]=0x0013; bios_int(machine_bios(m),machine_cpu(m),0xe0);
    x86_write8(machine_cpu(m),0xa0000 + 320*200 - 1,4);
    bios_present(machine_bios(m));
    assert(panel[319*240 + (239-199)] == 0xa800);
    for(i=0;i<20;i++) event(S40_KEYCODE_UP);
    bios_poll(machine_bios(m));
    for(i=0;i<15;i++) { assert(bios_key_poll(machine_bios(m),&k)==0 && k==0x4b00); }
    bios_poll(machine_bios(m));
    for(i=0;i<5;i++) { assert(bios_key_poll(machine_bios(m),&k)==0 && k==0x4b00); }
    assert(bios_key_poll(machine_bios(m),&k)<0);
    machine_destroy(m); s40_rosetta_destroy(s);
    assert(video_closed==1 && disk_closed==0);
    /* A: uses firmware fd zero, does not create/truncate, and fails short I/O. */
    disk_enabled=1; memset(disk_bytes,0,sizeof disk_bytes);
    s=s40_rosetta_create("E:\\ROSETTA\\"); assert(s); h=s40_rosetta_hal(s);
    assert(opened_flags==FW_FILE_READ_WRITE && opened_path[11]=='A');
    { unsigned char in[512], out[512]; memset(in,0xa5,sizeof in); memset(out,0,sizeof out);
      assert(h->storage_write(h->ctx,2,1,in)==0);
      assert(h->storage_read(h->ctx,2,1,out)==0 && memcmp(in,out,512)==0);
      assert(h->storage_read(h->ctx,0,0,out)<0);
      assert(h->storage_read(h->ctx,0xffffffffu,1,out)<0);
      assert(h->storage_write(h->ctx,0,0xffffffffu,in)<0);
      disk_short=1; assert(h->storage_read(h->ctx,0,1,out)<0);
      assert(h->storage_write(h->ctx,0,1,in)<0); disk_short=0;
    }
    s40_rosetta_destroy(s); assert(disk_closed==1 && video_closed==2);
    video_open_fails=1; assert(!s40_rosetta_create("E:\\ROSETTA\\"));
    assert(video_closed==2 && disk_closed==1);
    puts("PASS S40 HAL host-model regressions");
    return 0;
}
