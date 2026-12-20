/* Model s40_finish/s40_error's non-local exit, not actual phone firmware. */
#include "../s40/hal_s40.h"
#include "../machine.h"
#include "s40/runtime.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

static jmp_buf env;
static void (*exit_callback)(void);
static int halt_kind, contexts_freed, machines_freed;
static int fake_context, fake_machine, fake_hal;
static x86 fake_cpu;
static char error_text[128];
void s40_on_exit(void (*fn)(void), int on_error) { assert(on_error); exit_callback=fn; }
void s40_error(const char *fmt, ...) {
    va_list args; va_start(args,fmt);
    vsnprintf(error_text,sizeof error_text,fmt,args); va_end(args);
    longjmp(env, 1);
}
void s40_finish(int status) { (void)status; longjmp(env, 1); }
s40_rosetta *s40_rosetta_create(const char *p) { (void)p; return halt_kind==4 ? NULL : (s40_rosetta *)&fake_context; }
void s40_rosetta_destroy(s40_rosetta *s) { assert(s==(s40_rosetta *)&fake_context); contexts_freed++; }
rosetta_hal *s40_rosetta_hal(s40_rosetta *s) { assert(s==(s40_rosetta *)&fake_context); return (rosetta_hal *)&fake_hal; }
machine *machine_create(rosetta_hal *h) { assert(h==(rosetta_hal *)&fake_hal); return halt_kind==3 ? NULL : (machine *)&fake_machine; }
void machine_destroy(machine *m) { assert(m==(machine *)&fake_machine); machines_freed++; }
int machine_load(machine *m,const char *path,const char *tail) { (void)m;(void)path;(void)tail; return halt_kind==2 ? -1 : 0; }
void machine_set_instruction_slice(machine *m,uint32_t n) { (void)m;assert(n==20000); }
int machine_run(machine *m,uint64_t n) { (void)m;(void)n; if(halt_kind==1) s40_finish(0); return halt_kind==5 ? X86_STOP_FAULT : (halt_kind==6 ? X86_STOP_HLT : X86_STOP_EXIT); }
x86 *machine_cpu(machine *m) { assert(m==(machine *)&fake_machine); return &fake_cpu; }
int main(void) {
    fake_cpu.fault_cs=0x1234; fake_cpu.fault_ip=0xabcd;
    fake_cpu.fault_bytes[0]=0x66; fake_cpu.fault_bytes[1]=0x0f; fake_cpu.fault_bytes[2]=0x01;
    for (halt_kind=0; halt_kind<7; halt_kind++) {
        contexts_freed=machines_freed=0; exit_callback=NULL; error_text[0]=0;
        if (!setjmp(env)) assert(s40_app_main()==0);
        assert(exit_callback); exit_callback(); exit_callback(); /* idempotent */
        assert(contexts_freed==(halt_kind==4 ? 0 : 1));
        assert(machines_freed==((halt_kind==3 || halt_kind==4) ? 0 : 1));
        if (halt_kind==5) assert(strcmp(error_text,"DOS fault 1234:ABCD 66 0F 01")==0);
        if (halt_kind==6) assert(strcmp(error_text,"DOS HLT 1234:ABCD 66 0F 01")==0);
    }
    puts("PASS S40 app cleanup after normal and non-local exit");
    return 0;
}
