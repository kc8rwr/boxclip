/*
 * MKINST - builds the complete INSTALL.EXE: the installer program with the
 * files it installs appended (format described at the top of
 * src/install.c).  A host tool, built and run by the makefile:
 *
 *   mkinst STUB.EXE OUT.EXE NAME=path [NAME=path...]
 *
 * A name ending in .TXT gets DOS (CR LF) line endings.
 *
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *slurp(const char *path, long *len)
{
	FILE *f = fopen(path, "rb");
	unsigned char *buf;

	if (!f) {
		perror(path);
		exit(1);
	}
	fseek(f, 0, SEEK_END);
	*len = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = (unsigned char *)malloc((size_t)*len + 1);
	if (!buf || fread(buf, 1, (size_t)*len, f) != (size_t)*len) {
		fprintf(stderr, "%s: can't read\n", path);
		exit(1);
	}
	fclose(f);
	return buf;
}

static void put32(FILE *f, unsigned long v)
{
	fputc((int)(v & 0xFF), f);
	fputc((int)((v >> 8) & 0xFF), f);
	fputc((int)((v >> 16) & 0xFF), f);
	fputc((int)((v >> 24) & 0xFF), f);
}

/* Size after LF -> CR LF (lone LFs only). */
static unsigned long crlf_size(const unsigned char *p, long n)
{
	unsigned long out = 0;
	long i;

	for (i = 0; i < n; i++) {
		if (p[i] == '\n' && (i == 0 || p[i - 1] != '\r')) {
			out++;
		}
		out++;
	}
	return out;
}

int main(int argc, char **argv)
{
	unsigned char *prog;
	long plen;
	FILE *out;
	int i;

	if (argc < 4) {
		fputs("usage: mkinst STUB.EXE OUT.EXE NAME=path [NAME=path...]\n", stderr);
		return 1;
	}
	prog = slurp(argv[1], &plen);
	if (plen >= 16 && !memcmp(prog + plen - 16, "BOXPAK1", 8)) {
		fprintf(stderr, "%s already carries files\n", argv[1]);
		return 1;
	}
	out = fopen(argv[2], "wb");
	if (!out) {
		perror(argv[2]);
		return 1;
	}
	fwrite(prog, 1, (size_t)plen, out);

	for (i = 3; i < argc; i++) {
		char name[13];
		const char *eq = strchr(argv[i], '=');
		unsigned char *data;
		long n, k;
		size_t nl;
		int text;

		if (!eq || (nl = (size_t)(eq - argv[i])) == 0 || nl > 12) {
			fprintf(stderr, "%s: want NAME=path with a DOS 8.3 name\n", argv[i]);
			return 1;
		}
		memset(name, 0, sizeof(name));
		for (k = 0; k < (long)nl; k++) {
			name[k] = (char)toupper((unsigned char)argv[i][k]);
		}
		text = nl > 4 && !strcmp(name + nl - 4, ".TXT");
		data = slurp(eq + 1, &n);

		fwrite(name, 1, 13, out);
		put32(out, text ? crlf_size(data, n) : (unsigned long)n);
		for (k = 0; k < n; k++) {
			if (text && data[k] == '\n' && (k == 0 || data[k - 1] != '\r')) {
				fputc('\r', out);
			}
			fputc(data[k], out);
		}
		free(data);
	}
	fwrite("BOXPAK1", 1, 8, out);           /* with its NUL */
	put32(out, (unsigned long)(argc - 3));
	put32(out, (unsigned long)plen);
	if (fclose(out) != 0) {
		perror(argv[2]);
		return 1;
	}
	return 0;
}
