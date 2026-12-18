/* SPDX-License-Identifier: MIT */
/*
 * The machine: x86 CPU + BIOS + DOS + HAL, wired together.
 *  - software interrupts E0h-E3h -> BIOS, E4h/E5h -> DOS (native);
 *    everything else dispatches through the real IVT.
 *  - port I/O -> bios_port_* (DAC, CRTC, ...).
 *  - run loop: sliced execution with input polling between slices so
 *    blocked INT 16h/21h calls spin cheaply until a key arrives.
 */
#ifndef ROSETTA_MACHINE_H
#define ROSETTA_MACHINE_H

#include "hal/rosetta_hal.h"
#include "cpu/x86.h"
#include "bios/bios.h"
#include "dos/dos.h"

typedef struct machine machine;

machine *machine_create(rosetta_hal *h);
void machine_destroy(machine *m);

/* Full reset: BIOS IVT/stubs/BDA + DOS system area + CPU state. */
void machine_reset(machine *m);

/* Load a DOS image ("A:\\X.COM" / "C:\\PROG.EXE") as the initial program. */
int machine_load(machine *m, const char *path, const char *cmdtail);

/* Run until program exit, HLT, fault, or max_ms elapsed (0 = no limit).
 * Returns X86_STOP_EXIT / _HLT / _FAULT / _BUDGET (timeout). */
int machine_run(machine *m, uint64_t max_ms);
/* Maximum instructions between input/event pumps; zero restores the default. */
void machine_set_instruction_slice(machine *m, uint32_t instructions);

/* Accessors for tests / host front-ends. */
x86   *machine_cpu(machine *m);
bios  *machine_bios(machine *m);
dos   *machine_dos(machine *m);
int    machine_exited(machine *m);
uint8_t machine_exit_code(machine *m);

#endif /* ROSETTA_MACHINE_H */
