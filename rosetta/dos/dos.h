/* SPDX-License-Identifier: MIT */
/*
 * DOS kernel (MS-DOS 4.00 semantics): memory arenas (MCB chain per
 * inc/arena.inc), PSP (inc/pdb.inc), handles/SFT, FAT12 A: volume,
 * host-backed C: volume, INT 21h/20h services and EXEC (dos/exec.asm).
 * Dispatch: IVT[20h/21h] -> F000 stubs -> private vectors E4h/E5h.
 */
#ifndef ROSETTA_DOS_H
#define ROSETTA_DOS_H

#include <stdint.h>
#include "../cpu/x86.h"
#include "../hal/rosetta_hal.h"
#include "../bios/bios.h"

typedef struct dos dos;

enum { DOS_OK = 0, DOS_BLOCKED = 1 };

dos *dos_create(rosetta_hal *h, x86 *c, bios *b);
void dos_destroy(dos *d);

/* Install IVT[20/21] + default INT22/23/24 vectors + DOS system area. */
void dos_reset(dos *d);

/* Native dispatch for vectors E4h (INT 21h) and E5h (INT 20h). */
int dos_int(dos *d, x86 *c, uint8_t vector);

/* Load a .COM or MZ .EXE from a DOS path ("A:\\FOO.COM" or "C:\\BAR.EXE")
 * as the initial program (test runner / launcher entry point; EXEC 4Bh
 * shares the same machinery).  Returns 0, or -1 on failure. */
int dos_load_program(dos *d, x86 *c, const char *path, const char *cmdtail);

/* Status for the run loop. */
int dos_exited(const dos *d);
uint8_t dos_exit_code(const dos *d);
int dos_exec_depth(const dos *d);
const char *dos_cwd(const dos *d, int drive);   /* drive: 0=A: 1=C: */

#endif /* ROSETTA_DOS_H */
