/* SPDX-License-Identifier: MIT */
#include "hal_s40.h"
#include "../machine.h"
#include "s40/runtime.h"
#include <stdio.h>

/* Focus loss and s40_error use longjmp and bypass this function's stack.
 * Raw firmware descriptors are not tracked by the SDK's FILE cleanup, so
 * register an idempotent callback before acquiring any Rosetta resources. */
static s40_rosetta *context;
static machine *current_machine;
static void cleanup_rosetta(void) {
    machine *m = current_machine;
    s40_rosetta *s = context;
    current_machine = NULL;
    context = NULL;
    if (m) machine_destroy(m);
    if (s) s40_rosetta_destroy(s);
}

int s40_app_main(void) {
    int rc;
    s40_on_exit(cleanup_rosetta, 1);
    context = s40_rosetta_create("E:\\ROSETTA\\");
    if (!context) { s40_error("Rosetta HAL initialization failed"); return 1; }
    current_machine = machine_create(s40_rosetta_hal(context));
    if (!current_machine) { s40_error("Out of memory"); return 1; }
    if (machine_load(current_machine, "C:\\COMMAND.COM", "") != 0) {
        s40_error("Cannot load E:\\ROSETTA\\COMMAND.COM"); return 1;
    }
    machine_set_instruction_slice(current_machine, 20000);
    rc = machine_run(current_machine, 0);
    if (rc == X86_STOP_FAULT || rc == X86_STOP_HLT) {
        x86 *cpu = machine_cpu(current_machine);
        /* A HLT might be intentional idle or an unexpected jump; the
         * interpreter cannot currently wake it with hardware interrupts. */
        s40_error("DOS %s %04X:%04X %02X %02X %02X",
                  rc == X86_STOP_HLT ? "HLT" : "fault", (unsigned)cpu->fault_cs,
                  (unsigned)cpu->fault_ip, (unsigned)cpu->fault_bytes[0],
                  (unsigned)cpu->fault_bytes[1], (unsigned)cpu->fault_bytes[2]);
        return 1;
    }
    cleanup_rosetta();
    if (rc != X86_STOP_EXIT) { s40_error("DOS stopped: %d", rc); return 1; }
    return 0;
}
