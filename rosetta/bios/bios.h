/* SPDX-License-Identifier: MIT */
/*
 * BIOS layer: INT 10h (video), 11h (equipment), 12h (memory), 13h (disk),
 * 16h (keyboard), 1Ah (time) implemented as real ROM stubs in the guest's
 * F000:xxxx region that re-enter native dispatch through private vectors
 * E0h-E3h (see docs/PHASE0.md).  Also owns the BDA (40:xx), the VGA text
 * buffer at B800:0000, the Mode 13h framebuffer at A000:0000 and the DAC
 * palette state.
 */
#ifndef ROSETTA_BIOS_H
#define ROSETTA_BIOS_H

#include <stdint.h>
#include "../hal/rosetta_hal.h"
#include "../cpu/x86.h"

enum {
    BIOS_OK = 0,
    BIOS_BLOCKED = 1,   /* waiting for input; IP was rewound to the INT */
};

typedef struct bios bios;

bios *bios_create(rosetta_hal *h, x86 *c);
void bios_destroy(bios *b);

/* Install IVT entries + ROM stubs + BDA defaults (called on reset). */
void bios_reset(bios *b);

/* Dispatch for private vectors E0h (video), E1h (disk), E2h (keyboard),
 * E3h (time).  Returns BIOS_OK or BIOS_BLOCKED. */
int bios_int(bios *b, x86 *c, uint8_t vector);

/* Pump physical input into the BDA key buffer (called every machine
 * iteration; also called by the blocked-run loop). */
void bios_poll(bios *b);
int bios_waiting(const bios *b);   /* key read pending */

/* Console helpers used by the DOS layer (teletype semantics of AH=0Eh). */
void bios_putc(bios *b, uint8_t ch);
void bios_puts(bios *b, const char *s);

/* Port dispatch (DAC + video registers) — wired by machine.c. */
void bios_port_out(bios *b, uint16_t port, uint16_t val, int size);
uint16_t bios_port_in(bios *b, uint16_t port, int size);

/* Current video state (for tests / host preview). */
int bios_mode(const bios *b);
int bios_text_cursor(const bios *b, int *row, int *col);

/* Render the visible screen into the HAL surface and present it. */
void bios_present(bios *b);

/* INT 1Ah tick source is hal->ticks_ms; expose the count for tests. */
uint32_t bios_ticks(const bios *b);

#endif /* ROSETTA_BIOS_H */

/* DOS-packed date/time synthesized from the monotonic clock (no RTC in the
 * HAL; same source as INT 1Ah). date: ((y-1980)<<9)|(mo<<5)|d,
 * time: (h<<11)|(m<<5)|(s/2). */
void bios_datetime(const bios *b, uint16_t *date, uint16_t *time);

/* Pop one word from the BDA key buffer (scan<<8|ascii). 0 = ok, -1 empty. */
int bios_key_poll(bios *b, uint16_t *key);
/* Is the buffer non-empty? */
int bios_key_ready(bios *b);
