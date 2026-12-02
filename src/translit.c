/*
 * BOXCLIP - Unicode to guest code page, with look-alikes
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Shared by BOXCLIP, BOXCLIPW and BOXPASTE's resident part, which builds this
 * file a second time into its own segments: no runtime calls, no long
 * arithmetic, and no pointers to locals (its ss != ds).
 *
 * Characters in the code page always come through as themselves.  For the
 * rest, XL_CONVERT tries in turn: dropping combining accents, a table of
 * look-alikes (punctuation, symbols, ligatures, common emoji as emoticons),
 * and the base letter of accented Latin letters; anything left is '?'.
 */

#include "translit.h"

typedef struct {
	uint16_t u;
	char     s[4];                      /* not NUL-terminated when 4 long */
} xl_spec_t;

/* U+00C0-U+024F: base letter, or . for none (see the specials) */
static const char fold_latin[] =
	"AAAAAA.CEEEEIIIIDNOOOOO.OUUUUY..aaaaaa.ceeeeiiiidnooooo.ouuuuy.y"
	"AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIi..JjKkkLlLlLlL"
	"lLlNnNnNn.NnOoOoOo..RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs"
	"bB.....CcDD......FfG...IKkl..Nn.Oo..Pp.....tTtTUu.VYyZz........."
	".............AaIiOoUuUuUuUuUu.AaAa..GgGgKkOoOo..j...Gg..NnAa...."
	"AaAaEeEeIiIiOoOoRrRrUuUuSsTt..Hh......AaEeOoOoOoOoYy......ACcLT."
	"...B..EeJj..RrYy"
;
/* U+1E00-U+1EFF: base letter, or . for none (see the specials) */
static const char fold_latin_add[] =
	"AaBbBbBbCcDdDdDdDdDdEeEeEeEeEeFfGgHhHhHhHhHhIiIiKkKkKkLlLlLlLlMm"
	"MmMmNnNnNnNnOoOoOoOoPpPpRrRrRrRrSsSsSsSsSsTtTtTtTtUuUuUuUuUuVvVv"
	"WwWwWwWwWwXxXxYyZzZzZzhtwy.s....AaAaAaAaAaAaAaAaAaAaAaAaEeEeEeEe"
	"EeEeEeEeIiIiOoOoOoOoOoOoOoOoOoOoOoOoUuUuUuUuUuUuUuYyYyYyYy......"
;

/* Look-alikes for characters outside the code page, sorted. */
static const xl_spec_t spec_bmp[] = {
	{ 0x00A0, " " },
	{ 0x00A9, "(c)" },
	{ 0x00AB, "<<" },
	{ 0x00AE, "(R)" },
	{ 0x00B1, "+/-" },
	{ 0x00B2, "2" },
	{ 0x00B3, "3" },
	{ 0x00B7, "." },
	{ 0x00B9, "1" },
	{ 0x00BB, ">>" },
	{ 0x00BC, "1/4" },
	{ 0x00BD, "1/2" },
	{ 0x00BE, "3/4" },
	{ 0x00C6, "AE" },
	{ 0x00D7, "x" },
	{ 0x00DE, "Th" },
	{ 0x00DF, "ss" },
	{ 0x00E6, "ae" },
	{ 0x00F7, "/" },
	{ 0x00FE, "th" },
	{ 0x0132, "IJ" },
	{ 0x0133, "ij" },
	{ 0x0149, "'n" },
	{ 0x0152, "OE" },
	{ 0x0153, "oe" },
	{ 0x01C4, "DZ" },
	{ 0x01C5, "Dz" },
	{ 0x01C6, "dz" },
	{ 0x01C7, "LJ" },
	{ 0x01C8, "Lj" },
	{ 0x01C9, "lj" },
	{ 0x01CA, "NJ" },
	{ 0x01CB, "Nj" },
	{ 0x01CC, "nj" },
	{ 0x01E2, "AE" },
	{ 0x01E3, "ae" },
	{ 0x01F1, "DZ" },
	{ 0x01F2, "Dz" },
	{ 0x01F3, "dz" },
	{ 0x01FC, "AE" },
	{ 0x01FD, "ae" },
	{ 0x02B9, "'" },
	{ 0x02BA, "\"" },
	{ 0x02BB, "'" },
	{ 0x02BC, "'" },
	{ 0x02C6, "^" },
	{ 0x02C8, "'" },
	{ 0x02DC, "~" },
	{ 0x2000, " " },
	{ 0x2001, " " },
	{ 0x2002, " " },
	{ 0x2003, " " },
	{ 0x2004, " " },
	{ 0x2005, " " },
	{ 0x2006, " " },
	{ 0x2007, " " },
	{ 0x2008, " " },
	{ 0x2009, " " },
	{ 0x200A, " " },
	{ 0x200B, "" },
	{ 0x200C, "" },
	{ 0x200D, "" },
	{ 0x200E, "" },
	{ 0x200F, "" },
	{ 0x2010, "-" },
	{ 0x2011, "-" },
	{ 0x2012, "-" },
	{ 0x2013, "-" },
	{ 0x2014, "--" },
	{ 0x2015, "--" },
	{ 0x2016, "||" },
	{ 0x2017, "_" },
	{ 0x2018, "'" },
	{ 0x2019, "'" },
	{ 0x201A, "'" },
	{ 0x201B, "'" },
	{ 0x201C, "\"" },
	{ 0x201D, "\"" },
	{ 0x201E, "\"" },
	{ 0x201F, "\"" },
	{ 0x2020, "+" },
	{ 0x2021, "+" },
	{ 0x2022, "*" },
	{ 0x2023, ">" },
	{ 0x2024, "." },
	{ 0x2025, ".." },
	{ 0x2026, "..." },
	{ 0x2027, "-" },
	{ 0x2028, "\n" },
	{ 0x2029, "\n" },
	{ 0x202F, " " },
	{ 0x2030, "o/oo" },
	{ 0x2032, "'" },
	{ 0x2033, "\"" },
	{ 0x2035, "`" },
	{ 0x2039, "<" },
	{ 0x203A, ">" },
	{ 0x203C, "!!" },
	{ 0x2043, "-" },
	{ 0x2044, "/" },
	{ 0x2047, "??" },
	{ 0x2048, "?!" },
	{ 0x2049, "!?" },
	{ 0x205F, " " },
	{ 0x2060, "" },
	{ 0x2070, "0" },
	{ 0x2071, "i" },
	{ 0x2074, "4" },
	{ 0x2075, "5" },
	{ 0x2076, "6" },
	{ 0x2077, "7" },
	{ 0x2078, "8" },
	{ 0x2079, "9" },
	{ 0x207A, "+" },
	{ 0x207B, "-" },
	{ 0x207F, "n" },
	{ 0x2080, "0" },
	{ 0x2081, "1" },
	{ 0x2082, "2" },
	{ 0x2083, "3" },
	{ 0x2084, "4" },
	{ 0x2085, "5" },
	{ 0x2086, "6" },
	{ 0x2087, "7" },
	{ 0x2088, "8" },
	{ 0x2089, "9" },
	{ 0x20A3, "F" },
	{ 0x20A4, "L" },
	{ 0x20A7, "Pts" },
	{ 0x20A9, "W" },
	{ 0x20AA, "NIS" },
	{ 0x20AC, "EUR" },
	{ 0x20B9, "Rs" },
	{ 0x20BD, "RUB" },
	{ 0x2100, "a/c" },
	{ 0x2103, "C" },
	{ 0x2105, "c/o" },
	{ 0x2109, "F" },
	{ 0x2116, "No." },
	{ 0x2117, "(P)" },
	{ 0x2120, "SM" },
	{ 0x2122, "(TM)" },
	{ 0x2126, "Ohm" },
	{ 0x212E, "e" },
	{ 0x2153, "1/3" },
	{ 0x2154, "2/3" },
	{ 0x2155, "1/5" },
	{ 0x2156, "2/5" },
	{ 0x2157, "3/5" },
	{ 0x2158, "4/5" },
	{ 0x2159, "1/6" },
	{ 0x215A, "5/6" },
	{ 0x215B, "1/8" },
	{ 0x215C, "3/8" },
	{ 0x215D, "5/8" },
	{ 0x215E, "7/8" },
	{ 0x2190, "<-" },
	{ 0x2191, "^" },
	{ 0x2192, "->" },
	{ 0x2193, "v" },
	{ 0x2194, "<->" },
	{ 0x21D0, "<=" },
	{ 0x21D2, "=>" },
	{ 0x21D4, "<=>" },
	{ 0x2212, "-" },
	{ 0x2215, "/" },
	{ 0x2217, "*" },
	{ 0x2219, "." },
	{ 0x221E, "inf" },
	{ 0x2223, "|" },
	{ 0x2236, ":" },
	{ 0x223C, "~" },
	{ 0x2248, "~=" },
	{ 0x2260, "!=" },
	{ 0x2261, "==" },
	{ 0x2264, "<=" },
	{ 0x2265, ">=" },
	{ 0x226A, "<<" },
	{ 0x226B, ">>" },
	{ 0x22C5, "." },
	{ 0x2303, "^" },
	{ 0x2423, "_" },
	{ 0x2500, "-" },
	{ 0x2502, "|" },
	{ 0x250C, "+" },
	{ 0x2510, "+" },
	{ 0x2514, "+" },
	{ 0x2518, "+" },
	{ 0x251C, "+" },
	{ 0x2524, "+" },
	{ 0x252C, "+" },
	{ 0x2534, "+" },
	{ 0x253C, "+" },
	{ 0x25A0, "#" },
	{ 0x25A1, "[]" },
	{ 0x25AA, "*" },
	{ 0x25B2, "^" },
	{ 0x25B6, ">" },
	{ 0x25BA, ">" },
	{ 0x25BC, "v" },
	{ 0x25C0, "<" },
	{ 0x25C4, "<" },
	{ 0x25CB, "o" },
	{ 0x25CF, "*" },
	{ 0x25E6, "o" },
	{ 0x2605, "*" },
	{ 0x2606, "*" },
	{ 0x260E, "TEL" },
	{ 0x2610, "[ ]" },
	{ 0x2611, "[x]" },
	{ 0x2612, "[x]" },
	{ 0x2639, ":(" },
	{ 0x263A, ":)" },
	{ 0x263B, ":)" },
	{ 0x2661, "<3" },
	{ 0x2665, "<3" },
	{ 0x2713, "v" },
	{ 0x2714, "v" },
	{ 0x2715, "x" },
	{ 0x2716, "x" },
	{ 0x2717, "x" },
	{ 0x2718, "x" },
	{ 0x2764, "<3" },
	{ 0x2795, "+" },
	{ 0x2796, "-" },
	{ 0x27A1, "->" },
	{ 0x3000, " " },
	{ 0x3001, "," },
	{ 0x3002, "." },
	{ 0xFB00, "ff" },
	{ 0xFB01, "fi" },
	{ 0xFB02, "fl" },
	{ 0xFB03, "ffi" },
	{ 0xFB04, "ffl" },
	{ 0xFB05, "st" },
	{ 0xFB06, "st" },
	{ 0xFE0E, "" },
	{ 0xFE0F, "" },
	{ 0xFEFF, "" },
};

/* Plane 1 (emoji): code point - 0x10000, sorted. */
static const xl_spec_t spec_plane1[] = {
	{ 0xF3FB, "" },  /* U+1F3FB */
	{ 0xF3FC, "" },  /* U+1F3FC */
	{ 0xF3FD, "" },  /* U+1F3FD */
	{ 0xF3FE, "" },  /* U+1F3FE */
	{ 0xF3FF, "" },  /* U+1F3FF */
	{ 0xF44B, "o/" },  /* U+1F44B */
	{ 0xF44C, "(ok)" },  /* U+1F44C */
	{ 0xF44D, "(y)" },  /* U+1F44D */
	{ 0xF44E, "(n)" },  /* U+1F44E */
	{ 0xF494, "</3" },  /* U+1F494 */
	{ 0xF495, "<3" },  /* U+1F495 */
	{ 0xF496, "<3" },  /* U+1F496 */
	{ 0xF497, "<3" },  /* U+1F497 */
	{ 0xF498, "<3" },  /* U+1F498 */
	{ 0xF499, "<3" },  /* U+1F499 */
	{ 0xF49A, "<3" },  /* U+1F49A */
	{ 0xF49B, "<3" },  /* U+1F49B */
	{ 0xF49C, "<3" },  /* U+1F49C */
	{ 0xF49D, "<3" },  /* U+1F49D */
	{ 0xF49E, "<3" },  /* U+1F49E */
	{ 0xF49F, "<3" },  /* U+1F49F */
	{ 0xF5A4, "<3" },  /* U+1F5A4 */
	{ 0xF600, ":-D" },  /* U+1F600 */
	{ 0xF601, ":D" },  /* U+1F601 */
	{ 0xF602, ":'D" },  /* U+1F602 */
	{ 0xF603, ":D" },  /* U+1F603 */
	{ 0xF604, ":D" },  /* U+1F604 */
	{ 0xF605, "^^;" },  /* U+1F605 */
	{ 0xF606, "XD" },  /* U+1F606 */
	{ 0xF607, "O:)" },  /* U+1F607 */
	{ 0xF608, ">:)" },  /* U+1F608 */
	{ 0xF609, ";)" },  /* U+1F609 */
	{ 0xF60A, ":)" },  /* U+1F60A */
	{ 0xF60B, ":P" },  /* U+1F60B */
	{ 0xF60C, ":)" },  /* U+1F60C */
	{ 0xF60D, "<3" },  /* U+1F60D */
	{ 0xF60E, "B)" },  /* U+1F60E */
	{ 0xF60F, ";)" },  /* U+1F60F */
	{ 0xF610, ":|" },  /* U+1F610 */
	{ 0xF611, "-_-" },  /* U+1F611 */
	{ 0xF612, ":/" },  /* U+1F612 */
	{ 0xF613, "^^;" },  /* U+1F613 */
	{ 0xF614, ":(" },  /* U+1F614 */
	{ 0xF615, ":/" },  /* U+1F615 */
	{ 0xF616, ":S" },  /* U+1F616 */
	{ 0xF617, ":*" },  /* U+1F617 */
	{ 0xF618, ":*" },  /* U+1F618 */
	{ 0xF619, ":*" },  /* U+1F619 */
	{ 0xF61A, ":*" },  /* U+1F61A */
	{ 0xF61B, ":P" },  /* U+1F61B */
	{ 0xF61C, ";P" },  /* U+1F61C */
	{ 0xF61D, "XP" },  /* U+1F61D */
	{ 0xF61E, ":(" },  /* U+1F61E */
	{ 0xF61F, ":(" },  /* U+1F61F */
	{ 0xF620, ">:(" },  /* U+1F620 */
	{ 0xF621, ">:(" },  /* U+1F621 */
	{ 0xF622, ":'(" },  /* U+1F622 */
	{ 0xF623, ">_<" },  /* U+1F623 */
	{ 0xF624, ">:(" },  /* U+1F624 */
	{ 0xF625, ":'(" },  /* U+1F625 */
	{ 0xF626, ":O" },  /* U+1F626 */
	{ 0xF627, ":O" },  /* U+1F627 */
	{ 0xF628, ":O" },  /* U+1F628 */
	{ 0xF629, "D:" },  /* U+1F629 */
	{ 0xF62A, ":'(" },  /* U+1F62A */
	{ 0xF62B, "D:" },  /* U+1F62B */
	{ 0xF62C, ":S" },  /* U+1F62C */
	{ 0xF62D, ":'(" },  /* U+1F62D */
	{ 0xF62E, ":O" },  /* U+1F62E */
	{ 0xF62F, ":O" },  /* U+1F62F */
	{ 0xF630, ":O" },  /* U+1F630 */
	{ 0xF631, ":O" },  /* U+1F631 */
	{ 0xF632, ":O" },  /* U+1F632 */
	{ 0xF633, "O_O" },  /* U+1F633 */
	{ 0xF634, "-_-" },  /* U+1F634 */
	{ 0xF635, "X_X" },  /* U+1F635 */
	{ 0xF636, ":X" },  /* U+1F636 */
	{ 0xF637, ":X" },  /* U+1F637 */
	{ 0xF641, ":(" },  /* U+1F641 */
	{ 0xF642, ":)" },  /* U+1F642 */
	{ 0xF643, "(:" },  /* U+1F643 */
	{ 0xF644, "-_-" },  /* U+1F644 */
	{ 0xF90D, "<3" },  /* U+1F90D */
	{ 0xF90E, "<3" },  /* U+1F90E */
	{ 0xF914, ":-?" },  /* U+1F914 */
	{ 0xF917, "^_^" },  /* U+1F917 */
	{ 0xF923, "XD" },  /* U+1F923 */
	{ 0xF929, "*_*" },  /* U+1F929 */
	{ 0xF92A, ";P" },  /* U+1F92A */
	{ 0xF970, "<3" },  /* U+1F970 */
	{ 0xF972, ":')" },  /* U+1F972 */
	{ 0xF97A, ":(" },  /* U+1F97A */
	{ 0xF9E1, "<3" },  /* U+1F9E1 */
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const xl_spec_t *find(const xl_spec_t *t, unsigned n, uint16_t u)
{
	unsigned lo = 0, hi = n;

	while (lo < hi) {
		unsigned m = (lo + hi) >> 1;

		if (t[m].u < u) {
			lo = m + 1;
		} else {
			hi = m;
		}
	}
	return (lo < n && t[lo].u == u) ? &t[lo] : 0;
}

static unsigned put_spec(const xl_spec_t *e, uint8_t *out)
{
	unsigned n = 0;

	while (n < 4 && e->s[n]) {
		out[n] = (uint8_t)e->s[n];
		n++;
	}
	return n;
}

unsigned xl_char(const uint16_t *hi, uint16_t u, uint16_t lo, unsigned mode, uint8_t *out)
{
	const xl_spec_t *e;
	unsigned i;
	char f;

	if (u < 0x80) {
		out[0] = (uint8_t)u;
		return 1;
	}
	if (u >= 0xD800 && u <= 0xDFFF) {
		if (!XL_PAIR(u, lo)) {
			goto unknown;               /* a lone half */
		}
		if (mode == XL_RAW) {
			/* Code point bits 20..10 and 9..0, in 16-bit arithmetic. */
			uint16_t w = u - 0xD800 + 0x40, l = lo - 0xDC00;

			out[0] = (uint8_t)(0xF0 | (w >> 8));
			out[1] = (uint8_t)(0x80 | ((w >> 2) & 0x3F));
			out[2] = (uint8_t)(0x80 | ((w & 3) << 4) | (l >> 6));
			out[3] = (uint8_t)(0x80 | (l & 0x3F));
			return 4;
		}
		if (mode == XL_CONVERT && u < 0xD840) {     /* plane 1 */
			e = find(spec_plane1, COUNT(spec_plane1),
			         (uint16_t)(((u - 0xD800) << 10) | (lo - 0xDC00)));
			if (e) {
				return put_spec(e, out);
			}
		}
		goto unknown;
	}
	if (mode == XL_RAW) {
		if (u < 0x800) {
			out[0] = (uint8_t)(0xC0 | (u >> 6));
			out[1] = (uint8_t)(0x80 | (u & 0x3F));
			return 2;
		}
		out[0] = (uint8_t)(0xE0 | (u >> 12));
		out[1] = (uint8_t)(0x80 | ((u >> 6) & 0x3F));
		out[2] = (uint8_t)(0x80 | (u & 0x3F));
		return 3;
	}
	for (i = 0; i < 128; i++) {
		if (hi[i] == u) {
			out[0] = (uint8_t)(0x80 + i);
			return 1;
		}
	}
	if (mode == XL_STRIP) {
		return 0;
	}
	if (u >= 0x0300 && u <= 0x036F) {
		return 0;                       /* combining accent: keep the letter */
	}
	e = find(spec_bmp, COUNT(spec_bmp), u);
	if (e) {
		return put_spec(e, out);
	}
	f = 0;
	if (u >= 0x00C0 && u <= 0x024F) {
		f = fold_latin[u - 0x00C0];
	} else if (u >= 0x1E00 && u <= 0x1EFF) {
		f = fold_latin_add[u - 0x1E00];
	} else if (u >= 0xFF01 && u <= 0xFF5E) {
		f = (char)(u - 0xFEE0);         /* fullwidth ASCII */
	}
	if (f && f != '.') {
		out[0] = (uint8_t)f;
		return 1;
	}
unknown:
	if (mode == XL_STRIP) {
		return 0;
	}
	out[0] = '?';
	return 1;
}
