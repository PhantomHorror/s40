/* SPDX-License-Identifier: MIT */
/*
 * ROM / system-data layout shared by bios.c and dos.c.
 * All addresses below are REAL guest-physical locations written at reset:
 *  - F000:E000..E0xx  BIOS/DOS dispatch stubs (code bytes, see bios.c)
 *  - F000:0000..      DOS system structures (SysInitVars, DPBs, SFT, CDS,
 *                     device headers, FAT/directory caches)
 *  - IVT[22/23/24]    default terminate / ctrl-break / critical-error stubs
 * Documented in docs/PHASE0.md.
 */
#ifndef ROSETTA_ROM_H
#define ROSETTA_ROM_H

#define ROSETTA_ROM_SEG      0xF000u

/* stubs: `int E<n>` + `iret` (3 bytes) */
#define ROSETTA_ROM_INT10    0xE000u   /* CD E0 CF */
#define ROSETTA_ROM_INT13    0xE003u
#define ROSETTA_ROM_INT16    0xE006u
#define ROSETTA_ROM_INT1A    0xE009u
#define ROSETTA_ROM_INT21    0xE00Cu   /* CD E4 CF (dos.c) */
#define ROSETTA_ROM_INT20    0xE00Fu   /* CD E5 CF (dos.c) */
#define ROSETTA_ROM_INT11    0xE012u   /* B8 21 00 CF */
#define ROSETTA_ROM_INT12    0xE016u   /* B8 80 02 CF */
#define ROSETTA_ROM_DPT      0xE01Au   /* 11-byte floppy parameter table */

/* default service vectors */
#define ROSETTA_ROM_TERM     0xE02Bu   /* F4        (HLT)      -> INT 22h */
#define ROSETTA_ROM_CTRLBRK  0xE02Eu   /* CF        (IRET)     -> INT 23h */
#define ROSETTA_ROM_INT2F    0xE034u   /* CD E6 CF */
#define ROSETTA_ROM_CRITERR  0xE02Fu   /* B0 02 CF  (AL=2;IRET) -> INT 24h */

/* DOS system structures live at F000:0000 (physical 0xF0000). */
#define ROSETTA_DOS_SEG      0xF000u
#define DOSD_SYVINITS        0x0000u  /* 71 bytes (inc/sysvar.inc) */
/* device driver headers: 18 bytes each (next4,attr2,strat2,int2,name8) */
#define DOSD_DEVNULL         0x0050u  /* 80..97   */
#define DOSD_DEVCON          0x0086u  /* 134..151 */
#define DOSD_DPB_A           0x0100u  /* inc/dpb.inc */
#define DOSD_DPB_C           0x0140u
#define DOSD_SFT             0x0180u  /* 16 entries x 80 bytes */
#define DOSD_CDS             0x0680u  /* 26 entries x 88 bytes (inc/curdir.inc) */
#define DOSD_FATCACHE        0x0F80u  /* 512 */
#define DOSD_DIRCACHE        0x1180u  /* 512 */
#define DOSD_SCRATCH         0x1380u  /* 256: InDOS flag etc. */
#define DOSD_END             0x1480u

#define DOS_SFT_ENTRIES      16
#define DOS_SFT_SIZE         80
#define DOS_CDS_ENTRIES      26
#define DOS_CDS_SIZE         88

#endif /* ROSETTA_ROM_H */
