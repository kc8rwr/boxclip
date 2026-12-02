/*
 * VBCLIP - DOS memory helpers and code page <-> UTF-16 conversion
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <i86.h>
#include "cptab.h"
#include "xlat.h"

uint32_t dos_maxfree(void)
{
	union REGS r;

	r.h.ah = 0x48;
	r.w.bx = 0xFFFF;                    /* impossible request: returns max */
	int86(0x21, &r, &r);
	return (uint32_t)r.w.bx << 4;
}

uint32_t dos_alloc(uint32_t bytes)
{
	union REGS r;
	uint32_t paras = (bytes + 15) >> 4;

	if (paras == 0 || paras > 0xFFFFUL) {
		return 0;
	}
	r.h.ah = 0x48;
	r.w.bx = (uint16_t)paras;
	int86(0x21, &r, &r);
	if (r.w.cflag) {
		return 0;
	}
	return (uint32_t)r.w.ax << 4;
}

void dos_free(uint32_t lin)
{
	union REGS r;
	struct SREGS s;

	if (!lin) {
		return;
	}
	segread(&s);
	r.h.ah = 0x49;
	s.es = (uint16_t)(lin >> 4);
	int86x(0x21, &r, &r, &s);
}

void __far *lin_ptr(uint32_t lin)
{
	return MK_FP((uint16_t)(lin >> 4), (uint16_t)(lin & 15));
}

uint16_t dos_codepage(void)
{
	union REGS r;

	r.w.ax = 0x6601;                    /* get global code page */
	int86(0x21, &r, &r);
	if (r.w.cflag || r.w.bx == 0) {
		return 437;
	}
	return r.w.bx;
}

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
