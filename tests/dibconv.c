/*
 * Test harness: dibconv IN.DIB OUT.DIB -- runs dib_normalize() on a packed
 * DIB (BMP without file header).  Built natively, used by tests/test_dib.py.
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include "dib.h"

int main(int argc, char **argv)
{
	FILE *f;
	long cb;
	uint8_t *in, *out;
	uint32_t outcb;

	if (argc != 3 || !(f = fopen(argv[1], "rb"))) {
		return 2;
	}
	fseek(f, 0, SEEK_END);
	cb = ftell(f);
	fseek(f, 0, SEEK_SET);
	in = malloc(cb ? cb : 1);
	if (fread(in, 1, cb, f) != (size_t)cb) {
		return 2;
	}
	fclose(f);
	if (dib_normalized_size(in, (uint32_t)cb, &outcb)) {
		return 1;                       /* rejected */
	}
	out = malloc(outcb);
	if (dib_normalize(in, (uint32_t)cb, out)) {
		return 3;
	}
	f = fopen(argv[2], "wb");
	fwrite(out, 1, outcb, f);
	fclose(f);
	return 0;
}
