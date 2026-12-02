/*
 * BOXCLIP - Windows 3.x platform helpers
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef PLAT_W16_H
#define PLAT_W16_H

#include <stdint.h>
#include <windows.h>

/** A fixed, page-locked global memory block the host can read or write
 *  through its linear address while a call is in progress. */
typedef struct {
	HGLOBAL h;
	uint8_t __huge *p;
	uint32_t lin;
	uint32_t cb;
	int dpmi_locked;
} wbuf_t;

/** Allocates a zeroed, locked block of cb bytes.  0 on success. */
int wbuf_alloc(wbuf_t *b, uint32_t cb);

/** Unlocks and frees a block (safe on a zeroed or already freed one). */
void wbuf_free(wbuf_t *b);

/** True when Windows runs in 386 enhanced mode. */
int w16_enhanced_mode(void);

#endif
