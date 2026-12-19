/* SPDX-License-Identifier: MIT */
#include "hal_s40.h"
#include "../machine.h"
#include "s40/runtime.h"
#include <stdio.h>

int s40_app_main(void) {
    s40_rosetta *context = s40_rosetta_create("E:\\ROSETTA\\");
    machine *m;
    int rc;
    if (!context) { s40_error("Rosetta HAL initialization failed"); return 1; }
    m = machine_create(s40_rosetta_hal(context));
    if (!m) { s40_rosetta_destroy(context); s40_error("Out of memory"); return 1; }
    if (machine_load(m, "C:\\COMMAND.COM", "") != 0) {
        machine_destroy(m); s40_rosetta_destroy(context);
        s40_error("Cannot load E:\\ROSETTA\\COMMAND.COM"); return 1;
    }
    machine_set_instruction_slice(m, 20000);
    rc = machine_run(m, 0);
    machine_destroy(m);
    s40_rosetta_destroy(context);
    if (rc != X86_STOP_EXIT) { s40_error("DOS stopped: %d", rc); return 1; }
    return 0;
}
