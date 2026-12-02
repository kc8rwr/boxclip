/*
 * BOXCLIP - code page <-> UTF-16 conversion
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cptab.h"
#include "xlat.h"
#include "translit.h"

#ifndef BOXCLIP_WIN
#include <stdlib.h>
#endif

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

const char *const xl_mode_names[XL_MODES] = { "Convert", "Strip", "Raw" };

int xl_parse_mode(const char *s)
{
	int m;

	for (m = 0; m < XL_MODES; m++) {
		const char *a = s, *b = xl_mode_names[m];

		while (*a && *b && (*a | 0x20) == (*b | 0x20)) {
			a++;
			b++;
		}
		if (!*a && a != s) {
			return m;                   /* the name or a start of it */
		}
	}
	return -1;
}

#ifndef BOXCLIP_WIN
int xl_env_mode(void)
{
	const char *e = getenv("BOXCLIP");

	while (e && *e) {
		if ((e[0] == '/' || e[0] == '-') && (e[1] | 0x20) == 'x' && e[2] == ':') {
			char buf[12];
			unsigned n = 0;

			e += 3;
			while (*e && *e != ' ' && *e != '/' && n < sizeof(buf) - 1) {
				buf[n++] = *e++;
			}
			buf[n] = 0;
			return xl_parse_mode(buf);
		}
		e++;
	}
	return -1;
}
#endif
