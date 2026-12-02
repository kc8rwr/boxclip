/*
 * BOXPASTE - shared definitions between the resident and installer parts
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef PASTETSR_H
#define PASTETSR_H

#include <stdint.h>
#include "vbox.h"
#include "translit.h"

#define TSR_MAGIC       "BOXPST01"      /* 8 bytes; bump when the layout changes */
/* The TSR only uses one request slot, so its locked area is one slot big
 * (plus room to align it inside one page). */
#define TSR_AREA_SIZE   VBOX_SLOT_SIZE
#define TSR_POOL_SIZE   (15 + 2 * TSR_AREA_SIZE)
#define TSR_STACK_SIZE  512

/* Hotkey modifier bits. */
#define MOD_SHIFT       0x01
#define MOD_CTRL        0x02
#define MOD_ALT         0x04

typedef void (__interrupt __far *isr_t)(void);

/* Everything the resident part needs, in one block the installer fills in
 * and a later BOXPASTE /U finds again (by the magic, in the resident copy). */
typedef struct {
	char     magic[8];
	uint16_t psp;                       /* resident copy's PSP */

	/* Host link, set up by the installer. */
	uint16_t iobase;
	uint8_t __far *slot;                /* request slot (in pool, locked) */
	uint32_t slot_phys;
	uint8_t  vds_locked;
	uint8_t  vds_dds[16];               /* to unlock the pool on unload */

	/* Paste buffer (after the resident image). */
	uint8_t __far *buf;
	uint32_t buf_lin;
	uint16_t buf_size;

	uint16_t cp[128];                   /* active code page, upper half */
	uint8_t  mode;                      /* XL_CONVERT/STRIP/RAW; a later
	                                       BOXPASTE /X changes it */
	uint8_t  hot_scan;
	uint8_t  hot_mods;
	uint8_t  rate;                      /* most keys fed per timer tick */

	isr_t    old08, old09;
	isr_t    self08, self09;

	/* Runtime state. */
	volatile uint8_t pending;           /* hotkey pressed, fetch due */
	volatile uint8_t busy;              /* inside the timer worker */
	uint16_t feed_pos, feed_len;        /* UTF-16 units in buf */
	uint8_t  pend[XL_MAX];              /* converted bytes of the current unit */
	uint8_t  pend_pos, pend_len;
	uint8_t  last_char;
	uint8_t  beep_ticks, beeps_left, beep_gap;
	uint32_t client, needed;            /* worker scratch (ss != ds) */
	uint16_t tail_before;               /* keyboard buffer tail before INT 09 */
	uint8_t  marker;                    /* show an on-screen marker with beeps */
	uint8_t  marker_ticks, marker_len;
	uint16_t marker_seg, marker_off;
	uint16_t marker_save[44];

	uint8_t  pool[TSR_POOL_SIZE];       /* request area, VDS-locked */
	uint8_t  stack[TSR_STACK_SIZE];     /* private stack for the worker */
} tsrdata_t;

/* Defined in pastetsr.c (resident segments).  The installer sees them as far
 * data; inside the TSR they are ordinary data in the resident group. */
#ifndef IN_TSR
extern tsrdata_t __far tsr;
extern char __far res_end;              /* first byte after the resident part */
#endif

/* Entry stubs and chained vectors, in tsrstub.asm (resident). */
void __far tsr_int08(void);
void __far tsr_int09(void);
extern isr_t __far tsr_old08;
extern isr_t __far tsr_old09;

/* Called by the stubs (pastetsr.c). */
void tsr_tick(void);
uint8_t tsr_kbd_pre(void);
void tsr_kbd_post(uint8_t hit);

#endif
