/*
 * VBCLIP - code page <-> UTF-16 conversion
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cptab.h"
#include "xlat.h"

const uint16_t *cp_table(uint16_t cp)
{
	const cptab_t *t;

	for (t = cptabs; t->cp; t++) {
		if (t->cp == cp) {
			return t->hi;
		}
	}
	return 0;
}

uint16_t cp_to_uni(const uint16_t *hi, uint8_t b)
{
	uint16_t u;

	if (b < 0x80) {
		return b;
	}
	u = hi[b - 0x80];
	return u ? u : 0xFFFD;
}

uint8_t uni_to_cp(const uint16_t *hi, uint16_t u)
{
	unsigned i;

	if (u < 0x80) {
		return (uint8_t)u;
	}
	for (i = 0; i < 128; i++) {
		if (hi[i] == u) {
			return (uint8_t)(0x80 + i);
		}
	}
	/* Common characters in text copied from web pages and word processors. */
	switch (u) {
	case 0x00A0:                        /* no-break space */
	case 0x2002: case 0x2003: case 0x2009:
		return ' ';
	case 0x2018: case 0x2019: case 0x201A: case 0x2032:
		return '\'';
	case 0x201C: case 0x201D: case 0x201E: case 0x2033:
		return '"';
	case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2212:
		return '-';
	case 0x2022: case 0x2027:
		return '*';
	case 0x2039:
		return '<';
	case 0x203A:
		return '>';
	}
	return '?';
}
