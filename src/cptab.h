/*
 * BOXCLIP - DOS code page tables
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef CPTAB_H
#define CPTAB_H

#include <stdint.h>

/** Unicode values for bytes 0x80-0xFF of one DOS code page (0 = unmapped). */
typedef struct {
	uint16_t cp;
	const uint16_t *hi;
} cptab_t;

/** All known code pages, terminated by an entry with cp == 0. */
extern const cptab_t cptabs[];

#endif
