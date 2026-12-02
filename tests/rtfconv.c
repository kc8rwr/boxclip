/*
 * Test harness: rtfconv -r|-h|-t IN OUT -- runs html_to_rtf (-r),
 * rtf_to_html (-h) or html_text_length (-t, writes the count) with code
 * page 1252.  Built natively, used by
 * tests/test_rtf.py.  Also builds as a 16-bit DOS program with Open Watcom
 * (huge buffers), to check the far-pointer code on large input.
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rtf.h"
#include "xlat.h"

#if defined(__WATCOMC__) && defined(_M_I86)
#include <malloc.h>
#define BIG_ALLOC(n) ((uint8_t RTF_HUGE *)halloc((long)(n), 1))
#define BIG_FREE(p) hfree((void __huge *)(p))
#else
#define BIG_ALLOC(n) ((uint8_t *)malloc(n))
#define BIG_FREE(p) free(p)
#endif

/* fread/fwrite in pieces that never cross a 64 KB boundary. */
static int big_io(uint8_t RTF_HUGE *p, uint32_t n, FILE *f, int wr)
{
	while (n) {
		char buf[1024];
		unsigned k = n > sizeof(buf) ? sizeof(buf) : (unsigned)n, j;

		if (wr) {
			for (j = 0; j < k; j++) buf[j] = (char)p[j];
			if (fwrite(buf, 1, k, f) != k) return -1;
		} else {
			if (fread(buf, 1, k, f) != k) return -1;
			for (j = 0; j < k; j++) p[j] = (uint8_t)buf[j];
		}
		p += k;
		n -= k;
	}
	return 0;
}

int main(int argc, char **argv)
{
	FILE *f;
	long cb;
	uint8_t RTF_HUGE *in;
	uint8_t RTF_HUGE *out;
	uint32_t need, got;
	const uint16_t *hi = cp_table(1252);
	int to_rtf;

	if (argc != 4 || !(f = fopen(argv[2], "rb"))) {
		return 2;
	}
	to_rtf = !strcmp(argv[1], "-r");
	if (!strcmp(argv[1], "-t")) {
		long count;

		fseek(f, 0, SEEK_END);
		cb = ftell(f);
		fseek(f, 0, SEEK_SET);
		in = BIG_ALLOC(cb ? cb : 1);
		if (!in || big_io(in, (uint32_t)cb, f, 0)) {
			return 2;
		}
		fclose(f);
		count = (long)html_text_length(in, (uint32_t)cb, hi);
		f = fopen(argv[3], "w");
		fprintf(f, "%ld", count);
		fclose(f);
		BIG_FREE(in);
		return 0;
	}
	fseek(f, 0, SEEK_END);
	cb = ftell(f);
	fseek(f, 0, SEEK_SET);
	in = BIG_ALLOC(cb ? cb : 1);
	if (!in || big_io(in, (uint32_t)cb, f, 0)) {
		return 2;
	}
	fclose(f);
	need = to_rtf ? html_to_rtf(in, (uint32_t)cb, 0, hi, 1252)
	              : rtf_to_html(in, (uint32_t)cb, 0, hi);
	out = BIG_ALLOC(need);
	if (!out) {
		return 4;
	}
	got = to_rtf ? html_to_rtf(in, (uint32_t)cb, out, hi, 1252)
	             : rtf_to_html(in, (uint32_t)cb, out, hi);
	if (got != need || out[got - 1] != 0) {
		fprintf(stderr, "size mismatch %lu %lu\n", (unsigned long)need, (unsigned long)got);
		return 3;
	}
	f = fopen(argv[3], "wb");
	big_io(out, got - 1, f, 1);
	fclose(f);
	BIG_FREE(in);
	BIG_FREE(out);
	return 0;
}
