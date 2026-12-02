/*
 * Native test for translit.c, built twice (DOS and Windows code pages):
 *   gcc tests/test_translit.c src/translit.c src/xlat.c src/cptab.c -Isrc
 *   ... and again with -DBOXCLIP_WIN
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>
#include "translit.h"
#include "xlat.h"

static int fails, runs;

/* Converts a UTF-8 test string the way the programs do (UTF-16 units). */
static void conv(const uint16_t *hi, unsigned mode, const char *in, char *out)
{
	uint16_t u[256];
	unsigned n = 0, i, o = 0;
	const unsigned char *p = (const unsigned char *)in;

	while (*p) {
		unsigned long c;
		if (*p < 0x80) c = *p++;
		else if (*p < 0xE0) { c = (*p & 0x1F) << 6 | (p[1] & 0x3F); p += 2; }
		else if (*p < 0xF0) { c = (*p & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F); p += 3; }
		else { c = (unsigned long)(*p & 7) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F); p += 4; }
		if (c >= 0x10000) {
			c -= 0x10000;
			u[n++] = (uint16_t)(0xD800 + (c >> 10));
			u[n++] = (uint16_t)(0xDC00 + (c & 0x3FF));
		} else {
			u[n++] = (uint16_t)c;
		}
	}
	for (i = 0; i < n; i++) {
		uint16_t lo = i + 1 < n ? u[i + 1] : 0;
		o += xl_char(hi, u[i], lo, mode, (uint8_t *)out + o);
		if (XL_PAIR(u[i], lo)) i++;
	}
	out[o] = 0;
}

/* BOXCLIPW's reduced tables: cp 12520 = 1252 without the post-Windows 3.1
 * additions, 12521 = without all of 0x80-0x9F (BasicChars). */
static uint16_t t_fonts[128], t_basic[128];

static const uint16_t *table(int cp)
{
	const uint16_t *w = cp_table(1252);
	unsigned i;

	if (cp < 10000) {
		return cp_table((uint16_t)cp);
	}
	if (!w) {
		return 0;
	}
	for (i = 0; i < 128; i++) {
		t_fonts[i] = (i == 0x00 || i == 0x0E || i == 0x1E) ? 0 : w[i];
		t_basic[i] = i < 0x20 ? 0 : w[i];
	}
	return cp == 12520 ? t_fonts : t_basic;
}

static void check(int cp, unsigned mode, const char *in, const char *want)
{
	char got[1024];
	const uint16_t *hi = table(cp);

	if (!hi) {
		return;                         /* not in this build's tables */
	}
	runs++;
	conv(hi, mode, in, got);
	if (strcmp(got, want)) {
		printf("FAIL cp%d %s: \"%s\" -> \"%s\", want \"%s\"\n", cp, xl_mode_names[mode], in, got, want);
		fails++;
	}
}

int main(void)
{
	/* Convert, cp437 */
	check(437, XL_CONVERT, "plain ASCII ~!", "plain ASCII ~!");
	check(437, XL_CONVERT, "caf\xc3\xa9", "caf\x82");                       /* é in 437 */
	check(437, XL_CONVERT, "\xc5\x81\xc3\xb3" "d\xc5\xba", "L\xa2" "dz");    /* Łódź: ó in 437 */
	check(437, XL_CONVERT, "\xe2\x80\x9cHi\xe2\x80\x9d \xe2\x80\x94 it\xe2\x80\x99s\xe2\x80\xa6", "\"Hi\" -- it's...");
	check(437, XL_CONVERT, "\xe2\x84\xa2 \xc2\xa9 \xe2\x82\xac" "5", "(TM) (c) EUR5");
	check(437, XL_CONVERT, "\xc3\x9f", "\xe1");                             /* ß is in 437 (as beta) */
	check(437, XL_CONVERT, "\xc5\x93uvre", "oeuvre");
	check(437, XL_CONVERT, "a\xe2\x86\x92" "b", "a->b");
	check(437, XL_CONVERT, "e\xcc\x81", "e");                               /* combining acute */
	check(437, XL_CONVERT, "Vi\xe1\xbb\x87t", "Viet");
	check(437, XL_CONVERT, "\xef\xbc\xa1\xef\xbc\x91", "A1");                /* fullwidth */
	check(437, XL_CONVERT, "hi \xf0\x9f\x99\x82 \xf0\x9f\x98\x89 \xf0\x9f\x98\xa2", "hi :) ;) :'(");
	check(437, XL_CONVERT, "\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd", "(y)");       /* thumbs up + skin tone */
	check(437, XL_CONVERT, "\xe2\x9d\xa4\xef\xb8\x8f", "<3");                /* heart + VS16 */
	check(437, XL_CONVERT, "\xf0\x9f\x9a\x80", "?");                         /* rocket: unknown */
	check(437, XL_CONVERT, "\xe4\xb8\xad", "?");                             /* CJK */
	check(437, XL_CONVERT, "a\xe2\x80\x8b" "b", "ab");                       /* zero-width space */
	/* Convert, cp1252: these exist there */
	check(1252, XL_CONVERT, "\xe2\x80\x9cq\xe2\x80\x9d\xe2\x80\xa6\xe2\x84\xa2\xe2\x82\xac", "\x93q\x94\x85\x99\x80");
	check(1252, XL_CONVERT, "\xc5\x81" "a", "La");
	check(1250, XL_CONVERT, "\xc5\x81" "a", "\xa3" "a");                     /* Ł in 1250 */
	/* BOXCLIPW's Windows 3.1 tables */
	check(12520, XL_CONVERT, "\xe2\x80\x9cq\xe2\x80\x9d \xe2\x82\xac \xc5\xbe\xc5\xa1", "\x93q\x94 EUR z\x9a");
	check(12521, XL_CONVERT, "\xe2\x80\x9cq\xe2\x80\x9d it\xe2\x80\x99s \xe2\x80\x94 \xe2\x80\xa6 \xe2\x84\xa2 \xc5\x93 \xc5\xa1 \xc2\xa9", "\"q\" it's -- ... (TM) oe s \xa9");
	check(12521, XL_STRIP, "\xe2\x80\x9cq\xe2\x80\x9d \xc2\xa9", "q \xa9");
	/* Strip */
	check(437, XL_STRIP, "caf\xc3\xa9 \xe2\x80\x9cq\xe2\x80\x9d \xf0\x9f\x99\x82!", "caf\x82 q !");
	/* Raw */
	check(437, XL_RAW, "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x99\x82", "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x99\x82");
	check(437, XL_RAW, "\xf4\x8f\xbf\xbf", "\xf4\x8f\xbf\xbf");              /* U+10FFFF */
	if (xl_parse_mode("strip") != XL_STRIP || xl_parse_mode("RAW") != XL_RAW ||
	    xl_parse_mode("Convert") != XL_CONVERT || xl_parse_mode("x") != -1) {
		puts("FAIL parse");
		fails++;
	}
	printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "all passed", runs, fails);
	return fails != 0;
}
