/*
 * BOXCLIP - installer (DOS)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 *   INSTALL            full-screen setup: install, reinstall, move, uninstall
 *   INSTALL /Y         install (or reinstall where found) with the defaults,
 *                      no questions, plain text output
 *   INSTALL /Y /U      uninstall without questions
 *   INSTALL /R         with /Y: reset BOXCLIP's settings to the defaults
 *   INSTALL /D:C:\DIR  install into C:\DIR
 *   INSTALL /F:C:\DIR  BOXCLIPW's files folder (default C:\CLIPBRD)
 *   INSTALL /U         go straight to uninstalling
 *
 * The release INSTALL.EXE carries the files it installs, appended after the
 * program by tools/mkinst.py (DOS loads only the program part of an EXE):
 *
 *   for each file:  name[13] (NUL-padded), size (uint32 LE), data
 *   then:           "BOXPAK1" NUL, count (uint32 LE), offset of the first
 *                   file (uint32 LE)
 *
 * Without that payload (a development build) it copies the files from its
 * own folder instead.  The INSTALL.EXE it leaves in the install folder is
 * the program part only -- enough to uninstall.
 *
 * It finds an existing installation (from WIN.INI's load= line, the
 * BOXPASTE line or PATH in AUTOEXEC.BAT, the PATH, or \BOXCLIP) and offers
 * to reinstall over it, move it, or uninstall it.  Installing copies the
 * programs and docs, then, as chosen:
 *   - adds the folder to the PATH in AUTOEXEC.BAT,
 *   - loads BOXPASTE from AUTOEXEC.BAT,
 *   - starts BOXCLIPW with Windows (load= in WIN.INI),
 *   - sets and creates BOXCLIPW's files folder (FileDir= in WIN.INI),
 *   - keeps BOXCLIP's settings ([BOXCLIP] in WIN.INI, BOXPASTE's switches)
 *     or resets them to the defaults.
 * Unticking a choice on a reinstall takes that line out again.
 * Edited files are backed up first (AUTOEXEC.BXK, WIN.BXK) unless a backup
 * already exists, lines are never added twice, and an older install's
 * lines are updated rather than duplicated.  New AUTOEXEC.BAT lines go
 * before the line that starts Windows, if there is one.
 */

#include <conio.h>
#include <ctype.h>
#include <stdarg.h>
#include <direct.h>
#include <dos.h>
#include <fcntl.h>
#include <i86.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tui.h"

#define VERSION "1.6"

#define MAX_PATH    80
#define MAX_LINES   600
#define MAX_FILE    60000U

static const char *const g_files[] = {
	"BOXCLIP.EXE", "BOXCLIPW.EXE", "BOXPASTE.EXE", "INSTALL.EXE",
	"BOXCLIP.TXT", "COPYING.TXT", 0
};

static int g_yes;                       /* /Y: take every default */
static int g_ui;                        /* the full-screen setup is up */
static char g_dest[MAX_PATH];
static char g_filedir[MAX_PATH];        /* BOXCLIPW's files folder (/F:) */
static char g_src[MAX_PATH];
static char g_self[MAX_PATH];           /* this INSTALL.EXE */

static void join(char *out, const char *dir, const char *name);
static int exists(const char *path);
static int copy_file(const char *from, const char *to);

/* A line of progress: the log window in the full-screen setup, else
 * standard output. */
static void say(const char *fmt, ...)
{
	char line[300];
	va_list ap;

	va_start(ap, fmt);
	vsprintf(line, fmt, ap);
	va_end(ap);
	if (g_ui) {
		tui_log(line);
	} else {
		puts(line);
	}
}

/* Files carried inside INSTALL.EXE. */
#define PAK_MAGIC   "BOXPAK1"
#define MAX_PAK     16
static struct {
	char name[13];
	long off, size;
} g_pak[MAX_PAK];
static int g_npak;
static long g_pak_start;                /* where the program part ends */

static void read_payload(void)
{
	FILE *f = fopen(g_self, "rb");
	unsigned char t[16];
	long count, pos;
	int i;

	if (!f) {
		return;
	}
	if (fseek(f, -16L, SEEK_END) != 0 || fread(t, 1, 16, f) != 16 ||
	    memcmp(t, PAK_MAGIC, 8) != 0) {
		fclose(f);
		return;
	}
	count = t[8] | (long)t[9] << 8 | (long)t[10] << 16 | (long)t[11] << 24;
	pos = t[12] | (long)t[13] << 8 | (long)t[14] << 16 | (long)t[15] << 24;
	if (count < 1 || count > MAX_PAK) {
		fclose(f);
		return;
	}
	g_pak_start = pos;
	for (i = 0; i < (int)count; i++) {
		unsigned char h[17];

		if (fseek(f, pos, SEEK_SET) != 0 || fread(h, 1, 17, f) != 17) {
			g_npak = 0;
			break;
		}
		memcpy(g_pak[i].name, h, 12);
		g_pak[i].name[12] = '\0';
		g_pak[i].size = h[13] | (long)h[14] << 8 | (long)h[15] << 16 | (long)h[16] << 24;
		g_pak[i].off = pos + 17;
		pos = g_pak[i].off + g_pak[i].size;
		g_npak = i + 1;
	}
	fclose(f);
}

/* Writes size bytes of this INSTALL.EXE, from off, to a new file. */
static int extract(long off, long size, const char *to)
{
	static char buf[8192];
	FILE *in = fopen(g_self, "rb"), *out;
	int ok = 1;

	if (!in) {
		return -1;
	}
	_dos_setfileattr(to, _A_NORMAL);
	out = fopen(to, "wb");
	if (!out || fseek(in, off, SEEK_SET) != 0) {
		fclose(in);
		if (out) {
			fclose(out);
		}
		return -1;
	}
	while (size > 0) {
		size_t n = size > (long)sizeof(buf) ? sizeof(buf) : (size_t)size;

		if (fread(buf, 1, n, in) != n || fwrite(buf, 1, n, out) != n) {
			ok = 0;
			break;
		}
		size -= (long)n;
	}
	fclose(in);
	if (fclose(out) != 0) {
		ok = 0;
	}
	if (!ok) {
		remove(to);
	}
	return ok ? 0 : -1;
}

/* Installs one file: from the payload, else from INSTALL.EXE's folder. */
static int put_file(const char *name, const char *to, int *missing)
{
	char from[MAX_PATH];
	int i;

	*missing = 0;
	if (g_npak) {
		if (!strcmp(name, "INSTALL.EXE")) {
			return extract(0, g_pak_start, to);     /* the program part */
		}
		for (i = 0; i < g_npak; i++) {
			if (!stricmp(g_pak[i].name, name)) {
				return extract(g_pak[i].off, g_pak[i].size, to);
			}
		}
		*missing = 1;
		return -1;
	}
	join(from, g_src, name);
	if (!exists(from)) {
		*missing = 1;
		return -1;
	}
	return copy_file(from, to);
}

/* ------------------------------------------------------------- helpers */

/* Upper case, forward slashes to backslashes, no trailing backslash
 * (except "C:\"). */
static void norm_path(char *p)
{
	size_t n;

	char *s;

	for (s = p; *s; s++) {
		*s = (char)(*s == '/' ? '\\' : toupper((unsigned char)*s));
	}
	while (*p == ' ') {
		memmove(p, p + 1, strlen(p));
	}
	n = strlen(p);
	while (n && p[n - 1] == ' ') {
		p[--n] = '\0';
	}
	while (n > 3 && p[n - 1] == '\\') {
		p[--n] = '\0';
	}
}

static int is_full_path(const char *p)
{
	return isalpha((unsigned char)p[0]) && p[1] == ':' && p[2] == '\\';
}

static int exists(const char *path)
{
	struct find_t f;

	return _dos_findfirst(path, _A_NORMAL | _A_RDONLY | _A_HIDDEN | _A_SYSTEM | _A_SUBDIR, &f) == 0;
}

static int is_dir(const char *path)
{
	struct find_t f;

	if (strlen(path) == 3) {
		return 1;                       /* a drive root */
	}
	return _dos_findfirst(path, _A_SUBDIR | _A_HIDDEN | _A_SYSTEM, &f) == 0 &&
	       (f.attrib & _A_SUBDIR);
}

/* Creates a folder and any missing parents. */
static int make_dirs(const char *path)
{
	char p[MAX_PATH];
	size_t i;

	strcpy(p, path);
	for (i = 3; p[i - 1]; i++) {
		if (p[i] == '\\' || p[i] == '\0') {
			char c = p[i];

			p[i] = '\0';
			if (!is_dir(p) && mkdir(p) != 0) {
				return -1;
			}
			p[i] = c;
			if (!c) {
				break;
			}
		}
	}
	return 0;
}

static void join(char *out, const char *dir, const char *name)
{
	strcpy(out, dir);
	if (out[strlen(out) - 1] != '\\') {
		strcat(out, "\\");
	}
	strcat(out, name);
}

/* The last path component of s, up to the first space or end. */
static const char *base_of(const char *s, size_t len, size_t *blen)
{
	const char *b = s;
	size_t i;

	for (i = 0; i < len; i++) {
		if (s[i] == '\\' || s[i] == ':' || s[i] == '/') {
			b = s + i + 1;
		}
	}
	*blen = (size_t)(s + len - b);
	return b;
}

/* Case-insensitive compare of n bytes. */
static int ieq(const char *a, const char *b, size_t n)
{
	while (n--) {
		if (toupper((unsigned char)*a++) != toupper((unsigned char)*b++)) {
			return 0;
		}
	}
	return 1;
}

/* Is word (len bytes) the program name (without or with .EXE/.COM)? */
static int names_program(const char *word, size_t len, const char *prog)
{
	size_t blen, plen = strlen(prog);
	const char *b = base_of(word, len, &blen);

	if (blen == plen && ieq(b, prog, plen)) {
		return 1;
	}
	return blen == plen + 4 && ieq(b, prog, plen) &&
	       (ieq(b + plen, ".EXE", 4) || ieq(b + plen, ".COM", 4));
}

static int boot_drive(void)
{
	union REGS r;

	r.w.ax = 0x3305;
	intdos(&r, &r);
	return r.h.dl >= 1 && r.h.dl <= 26 ? 'A' + r.h.dl - 1 : 'C';
}

static int windows_running(void)
{
	union REGS r;

	r.w.ax = 0x1600;                    /* enhanced mode */
	int86(0x2F, &r, &r);
	if (r.h.al != 0x00 && r.h.al != 0x80) {
		return 1;
	}
	r.w.ax = 0x4680;                    /* standard / real mode */
	int86(0x2F, &r, &r);
	return r.w.ax == 0;
}

/* ------------------------------------------------------- text files */

typedef struct {
	char *line[MAX_LINES];
	int n;
	int changed;
} text_t;

static void text_free(text_t *t)
{
	int i;

	for (i = 0; i < t->n; i++) {
		free(t->line[i]);
	}
	t->n = 0;
}

static int text_load(text_t *t, const char *path)
{
	FILE *f = fopen(path, "rb");
	char *buf, *p, *e;
	size_t n;

	memset(t, 0, sizeof(*t));
	if (!f) {
		return -1;
	}
	buf = (char *)malloc(MAX_FILE + 1);
	if (!buf) {
		fclose(f);
		return -1;
	}
	n = fread(buf, 1, MAX_FILE, f);
	fclose(f);
	if (n == MAX_FILE) {
		say("%s is too big to edit safely.", path);
		free(buf);
		return -1;
	}
	while (n && buf[n - 1] == 0x1A) {   /* DOS end-of-file marks */
		n--;
	}
	buf[n] = '\0';
	for (p = buf; *p && t->n < MAX_LINES; p = e) {
		size_t len;

		e = p + strcspn(p, "\r\n");
		len = (size_t)(e - p);
		t->line[t->n] = (char *)malloc(len + 1);
		memcpy(t->line[t->n], p, len);
		t->line[t->n][len] = '\0';
		t->n++;
		if (*e == '\r') {
			e++;
		}
		if (*e == '\n') {
			e++;
		}
	}
	free(buf);
	return *p ? -1 : 0;                 /* too many lines */
}

static int text_insert(text_t *t, int at, const char *s)
{
	int i;

	if (t->n >= MAX_LINES) {
		return -1;
	}
	for (i = t->n; i > at; i--) {
		t->line[i] = t->line[i - 1];
	}
	t->line[at] = strdup(s);
	t->n++;
	t->changed = 1;
	return 0;
}

static void text_delete(text_t *t, int at)
{
	int i;

	free(t->line[at]);
	for (i = at; i < t->n - 1; i++) {
		t->line[i] = t->line[i + 1];
	}
	t->n--;
	t->changed = 1;
}

static void text_set(text_t *t, int at, const char *s)
{
	free(t->line[at]);
	t->line[at] = strdup(s);
	t->changed = 1;
}

/* Writes the file back through a temporary file, keeping the first
 * backup (NAME.BXK). */
static int text_save(text_t *t, const char *path)
{
	char tmp[MAX_PATH], bak[MAX_PATH], *dot;
	FILE *f;
	int i;

	strcpy(tmp, path);
	dot = strrchr(tmp, '.');
	if (dot && !strchr(dot, '\\')) {
		*dot = '\0';
	}
	strcpy(bak, tmp);
	strcat(tmp, ".$$$");
	strcat(bak, ".BXK");

	f = fopen(tmp, "wb");
	if (!f) {
		return -1;
	}
	for (i = 0; i < t->n; i++) {
		fputs(t->line[i], f);
		fputs("\r\n", f);
	}
	if (fclose(f) != 0) {
		remove(tmp);
		return -1;
	}
	if (exists(path)) {
		if (!exists(bak)) {
			if (rename(path, bak) != 0) {
				remove(tmp);
				return -1;
			}
			say("  (the old one is saved as %s)", bak);
		} else if (remove(path) != 0) {
			remove(tmp);
			return -1;
		}
	}
	return rename(tmp, path);
}

/* First word of a batch line, after "@", "LH"/"LOADHIGH" and "CALL". */
static const char *first_word(const char *s, size_t *len)
{
	for (;;) {
		while (*s == ' ' || *s == '\t' || *s == '@') {
			s++;
		}
		*len = strcspn(s, " \t/");
		if ((*len == 2 && ieq(s, "LH", 2)) || (*len == 8 && ieq(s, "LOADHIGH", 8)) ||
		    (*len == 4 && ieq(s, "CALL", 4))) {
			s += *len;
			continue;
		}
		return s;
	}
}

/* ---------------------------------------------------------- AUTOEXEC */

/* Where new lines go: before the line that starts Windows, else at the
 * end. */
static int insert_point(text_t *t)
{
	int i;

	for (i = 0; i < t->n; i++) {
		size_t len;
		const char *w = first_word(t->line[i], &len);

		if (len && names_program(w, len, "WIN")) {
			return i;
		}
	}
	return t->n;
}

/* Index of the PATH value in a PATH line (after "PATH=", "PATH ", or
 * "SET PATH="), or -1. */
static int path_value(const char *s)
{
	const char *p = s;

	while (*p == ' ' || *p == '\t' || *p == '@') {
		p++;
	}
	if (ieq(p, "SET", 3) && (p[3] == ' ' || p[3] == '\t')) {
		p += 3;
		while (*p == ' ' || *p == '\t') {
			p++;
		}
	}
	if (!ieq(p, "PATH", 4)) {
		return -1;
	}
	p += 4;
	if (*p != '=' && *p != ' ' && *p != '\t') {
		return -1;
	}
	while (*p == ' ' || *p == '\t') {
		p++;
	}
	if (*p == '=') {
		p++;
	}
	return (int)(p - s);
}

/* Finds dir as a whole entry of a PATH value; returns its offset or -1. */
static int find_entry(const char *val, const char *dir)
{
	size_t dl = strlen(dir);
	const char *p = val;

	while (*p) {
		size_t n = strcspn(p, ";");
		size_t m = n;

		while (m > 3 && p[m - 1] == '\\') {
			m--;                        /* C:\BOXCLIP\ = C:\BOXCLIP */
		}
		if (m == dl && ieq(p, dir, dl)) {
			return (int)(p - val);
		}
		p += n;
		if (*p == ';') {
			p++;
		}
	}
	return -1;
}

static void autoexec_path(text_t *t, const char *dir, int add)
{
	char line[600];
	int i, last = -1;

	for (i = 0; i < t->n; i++) {
		int v = path_value(t->line[i]);
		int e;

		if (v < 0) {
			continue;
		}
		last = i;
		e = find_entry(t->line[i] + v, dir);
		if (e >= 0 && !add) {
			/* Uninstall: cut the entry and one ';' next to it. */
			char *s = t->line[i], *at = s + v + e;
			size_t n = strcspn(at, ";");

			strcpy(line, s);
			at = line + (at - s);
			if (at[n] == ';') {
				n++;
			} else if (at > line + v && at[-1] == ';') {
				at--;
				n++;
			}
			memmove(at, at + n, strlen(at + n) + 1);
			/* Our own "SET PATH=%PATH%" line is now empty: drop it. */
			if (!strcmp(line + v, "%PATH%") || !line[v]) {
				text_delete(t, i);
				i--;
			} else {
				text_set(t, i, line);
			}
			continue;
		}
		if (e >= 0) {
			return;                     /* already there */
		}
	}
	if (!add) {
		return;
	}
	if (last >= 0 && strlen(t->line[last]) + strlen(dir) + 2 < sizeof(line)) {
		size_t n;

		strcpy(line, t->line[last]);
		n = strlen(line);
		while (n && (line[n - 1] == ' ' || line[n - 1] == '\t')) {
			line[--n] = '\0';
		}
		if (n && line[n - 1] != ';' && line[n - 1] != '=') {
			strcat(line, ";");
		}
		strcat(line, dir);
		text_set(t, last, line);
	} else {
		sprintf(line, "SET PATH=%%PATH%%;%s", dir);
		text_insert(t, insert_point(t), line);
	}
}

/* Lines that run BOXPASTE: updates (or removes) them; returns how many.
 * reset drops BOXPASTE's switches (its settings). */
static int autoexec_boxpaste(text_t *t, int add, int reset)
{
	char line[300], prog[MAX_PATH];
	int i, found = 0;

	join(prog, g_dest, "BOXPASTE.EXE");
	for (i = 0; i < t->n; i++) {
		size_t len;
		const char *w = first_word(t->line[i], &len);

		if (!len || !names_program(w, len, "BOXPASTE")) {
			continue;
		}
		found++;
		if (!add) {
			text_delete(t, i);
			i--;
			continue;
		}
		/* Same prefix (LH...) and switches, this copy of BOXPASTE. */
		if ((size_t)(w - t->line[i]) + strlen(prog) + strlen(w + len) < sizeof(line)) {
			sprintf(line, "%.*s%s%s", (int)(w - t->line[i]), t->line[i], prog,
			        reset ? "" : w + len);
			if (strcmp(line, t->line[i])) {
				text_set(t, i, line);
			}
		}
	}
	if (add && !found) {
		text_insert(t, insert_point(t), prog);
	}
	return found;
}

/* ----------------------------------------------------------- WIN.INI */

static void winini_load_line(text_t *t, int add)
{
	char line[600], prog[MAX_PATH];
	int i, sec = -1, load = -1;

	join(prog, g_dest, "BOXCLIPW.EXE");
	for (i = 0; i < t->n; i++) {
		const char *s = t->line[i];

		while (*s == ' ' || *s == '\t') {
			s++;
		}
		if (*s == '[') {
			if (sec >= 0) {
				break;                  /* end of [windows] */
			}
			if (ieq(s, "[windows]", 9)) {
				sec = i;
			}
		} else if (sec >= 0 && ieq(s, "load", 4)) {
			const char *p = s + 4;

			while (*p == ' ' || *p == '\t') {
				p++;
			}
			if (*p == '=') {
				load = i;
				break;
			}
		}
	}

	if (load < 0) {
		if (!add) {
			return;
		}
		sprintf(line, "load=%s", prog);
		if (sec < 0) {
			text_insert(t, t->n, "[windows]");
			sec = t->n - 1;
		}
		text_insert(t, sec + 1, line);
		return;
	}

	/* Rebuild the load= list without any BOXCLIPW, then add ours. */
	{
		const char *s = strchr(t->line[load], '=') + 1;
		size_t n = (size_t)(s - t->line[load]);

		memcpy(line, t->line[load], n);
		line[n] = '\0';
		while (*s) {
			size_t w;

			while (*s == ' ' || *s == '\t' || *s == ',') {
				s++;
			}
			w = strcspn(s, " \t,");
			if (!w) {
				break;
			}
			if (!names_program(s, w, "BOXCLIPW") && strlen(line) + w + 2 < sizeof(line)) {
				if (line[strlen(line) - 1] != '=') {
					strcat(line, " ");
				}
				strncat(line, s, w);
			}
			s += w;
		}
		if (add && strlen(line) + strlen(prog) + 2 < sizeof(line)) {
			if (line[strlen(line) - 1] != '=') {
				strcat(line, " ");
			}
			strcat(line, prog);
		}
		if (strcmp(line, t->line[load])) {
			text_set(t, load, line);
		}
	}
}

/* The value of key in [section] (empty if none).  Returns its line or -1. */
static int ini_get(text_t *t, const char *section, const char *key, char *out, size_t size)
{
	size_t sl = strlen(section), kl = strlen(key);
	int i, in = 0;

	out[0] = '\0';
	for (i = 0; i < t->n; i++) {
		const char *s = t->line[i];

		while (*s == ' ' || *s == '\t') {
			s++;
		}
		if (*s == '[') {
			in = ieq(s + 1, section, sl) && s[1 + sl] == ']';
		} else if (in && ieq(s, key, kl)) {
			const char *p = s + kl;

			while (*p == ' ' || *p == '\t') {
				p++;
			}
			if (*p == '=') {
				p++;
				while (*p == ' ' || *p == '\t') {
					p++;
				}
				strncpy(out, p, size - 1);
				out[size - 1] = '\0';
				return i;
			}
		}
	}
	return -1;
}

/* Sets key=value in [section], adding either as needed. */
static void ini_set(text_t *t, const char *section, const char *key, const char *value)
{
	char line[200], old[160];
	size_t sl = strlen(section);
	int i, at = ini_get(t, section, key, old, sizeof(old));

	sprintf(line, "%s=%s", key, value);
	if (at >= 0) {
		if (strcmp(old, value)) {
			text_set(t, at, line);
		}
		return;
	}
	for (i = 0; i < t->n; i++) {
		const char *s = t->line[i];

		while (*s == ' ' || *s == '\t') {
			s++;
		}
		if (*s == '[' && ieq(s + 1, section, sl) && s[1 + sl] == ']') {
			text_insert(t, i + 1, line);
			return;
		}
	}
	sprintf(old, "[%s]", section);
	if (t->n && t->line[t->n - 1][0]) {
		text_insert(t, t->n, "");
	}
	text_insert(t, t->n, old);
	text_insert(t, t->n, line);
}

/* Takes [section] and its keys out. */
static void ini_remove_section(text_t *t, const char *section)
{
	size_t sl = strlen(section);
	int i;

	for (i = 0; i < t->n; i++) {
		const char *s = t->line[i];

		while (*s == ' ' || *s == '\t') {
			s++;
		}
		if (*s == '[' && ieq(s + 1, section, sl) && s[1 + sl] == ']') {
			do {
				text_delete(t, i);
				s = i < t->n ? t->line[i] : "[";
				while (*s == ' ' || *s == '\t') {
					s++;
				}
			} while (*s != '[');
			if (i > 0 && !t->line[i - 1][0] && (i == t->n || !t->line[i][0] || *s == '[')) {
				text_delete(t, i - 1);  /* the blank line before it */
			}
			return;
		}
	}
}

/* Windows folder: the one holding WIN.COM on the PATH, else \WINDOWS on
 * the boot drive. */
static void find_windows(char *out)
{
	const char *path = getenv("PATH");
	char try[MAX_PATH];

	out[0] = '\0';
	while (path && *path) {
		size_t n = strcspn(path, ";");

		if (n && n < MAX_PATH - 10) {
			memcpy(try, path, n);
			try[n] = '\0';
			norm_path(try);
			join(out, try, "WIN.COM");
			if (exists(out)) {
				strcpy(out, try);
				return;
			}
		}
		path += n;
		if (*path) {
			path++;
		}
	}
	sprintf(try, "%c:\\WINDOWS", boot_drive());
	join(out, try, "WIN.COM");
	if (exists(out)) {
		strcpy(out, try);
	} else {
		out[0] = '\0';
	}
}

/* -------------------------------------------------------------- files */

static int copy_file(const char *from, const char *to)
{
	static char buf[8192];
	int in, out, ok = 1;
	unsigned n, w;
	unsigned date, time;

	if (_dos_open(from, O_RDONLY, &in) != 0) {
		return -1;
	}
	_dos_setfileattr(to, _A_NORMAL);
	if (_dos_creat(to, _A_NORMAL, &out) != 0) {
		_dos_close(in);
		return -1;
	}
	for (;;) {
		if (_dos_read(in, buf, sizeof(buf), &n) != 0) {
			ok = 0;
			break;
		}
		if (!n) {
			break;
		}
		if (_dos_write(out, buf, n, &w) != 0 || w != n) {
			ok = 0;
			break;
		}
	}
	if (_dos_getftime(in, &date, &time) == 0) {
		_dos_setftime(out, date, time);
	}
	_dos_close(in);
	if (_dos_close(out) != 0) {
		ok = 0;
	}
	if (!ok) {
		remove(to);
	}
	return ok ? 0 : -1;
}

/* ------------------------------------------------- what is installed */

static char g_windir[MAX_PATH];
static char g_old[MAX_PATH];            /* folder of an existing install */
static char g_oldver[16];               /* its version, if it says */
static char g_oldfiles[MAX_PATH];       /* its FileDir= */
static int g_old_path, g_old_paste, g_old_load;

static text_t t;                        /* big: kept off the stack */

static int has_boxclip(const char *dir)
{
	char f[MAX_PATH];

	if (!dir[0]) {
		return 0;
	}
	join(f, dir, "BOXCLIP.EXE");
	if (exists(f)) {
		return 1;
	}
	join(f, dir, "BOXCLIPW.EXE");
	return exists(f);
}

/* The folder part of a program path (len bytes), or "" without one. */
static void dir_of(const char *s, size_t len, char *out)
{
	size_t i, cut = 0;

	for (i = 0; i < len; i++) {
		if (s[i] == '\\' || s[i] == '/') {
			cut = i;
		}
	}
	if (!cut || cut >= MAX_PATH - 1) {
		out[0] = '\0';
		return;
	}
	if (cut == 2 && s[1] == ':') {
		cut = 3;                        /* C:\BOXCLIP.EXE -> C:\ */
	}
	memcpy(out, s, cut);
	out[cut] = '\0';
	norm_path(out);
}

/* "BOXCLIP 1.5 - DOS <-> ..." inside BOXCLIP.EXE. */
static void exe_version(const char *dir, char *out)
{
	static char buf[4096 + 32];
	char f[MAX_PATH];
	FILE *in;
	size_t n, keep = 0, i;

	out[0] = '\0';
	join(f, dir, "BOXCLIP.EXE");
	in = fopen(f, "rb");
	if (!in) {
		return;
	}
	while ((n = fread(buf + keep, 1, 4096, in)) > 0) {
		n += keep;
		for (i = 0; i + 16 < n; i++) {
			if (!memcmp(buf + i, "BOXCLIP ", 8) && isdigit((unsigned char)buf[i + 8]) &&
			    buf[i + 9] == '.') {
				size_t k = 0;

				while (k < sizeof(g_oldver) - 1 && i + 8 + k < n &&
				       (isdigit((unsigned char)buf[i + 8 + k]) || buf[i + 8 + k] == '.')) {
					out[k] = buf[i + 8 + k];
					k++;
				}
				out[k] = '\0';
				fclose(in);
				return;
			}
		}
		keep = n < 16 ? n : 16;
		memmove(buf, buf + n - keep, keep);
	}
	fclose(in);
}

/* BOXCLIPW on WIN.INI's load= line: sets g_old_load and its folder. */
static void winini_find(text_t *t, char *dir)
{
	int i, sec = 0;

	for (i = 0; i < t->n; i++) {
		const char *s = t->line[i];

		while (*s == ' ' || *s == '\t') {
			s++;
		}
		if (*s == '[') {
			sec = ieq(s, "[windows]", 9);
		} else if (sec && ieq(s, "load", 4)) {
			const char *p = s + 4;

			while (*p == ' ' || *p == '\t') {
				p++;
			}
			if (*p != '=') {
				continue;
			}
			for (p++; *p; ) {
				size_t w;

				while (*p == ' ' || *p == '\t' || *p == ',') {
					p++;
				}
				w = strcspn(p, " \t,");
				if (!w) {
					break;
				}
				if (names_program(p, w, "BOXCLIPW")) {
					g_old_load = 1;
					if (!dir[0]) {
						dir_of(p, w, dir);
					}
				}
				p += w;
			}
		}
	}
}

static void autoexec_name(char *out)
{
	sprintf(out, "%c:\\AUTOEXEC.BAT", boot_drive());
}

static void detect(void)
{
	char file[MAX_PATH], cand[MAX_PATH], d[MAX_PATH];
	const char *env;
	int i;

	cand[0] = '\0';
	find_windows(g_windir);
	if (g_windir[0]) {
		join(file, g_windir, "WIN.INI");
		if (text_load(&t, file) == 0) {
			winini_find(&t, cand);
			ini_get(&t, "BOXCLIP", "FileDir", g_oldfiles, sizeof(g_oldfiles));
		}
		text_free(&t);
		if (!has_boxclip(cand)) {
			cand[0] = '\0';
		}
	}

	autoexec_name(file);
	if (text_load(&t, file) == 0) {
		for (i = 0; i < t.n; i++) {         /* the BOXPASTE line */
			size_t len;
			const char *w = first_word(t.line[i], &len);

			if (len && names_program(w, len, "BOXPASTE")) {
				g_old_paste = 1;
				if (!cand[0]) {
					dir_of(w, len, d);
					if (has_boxclip(d)) {
						strcpy(cand, d);
					}
				}
			}
		}
		for (i = 0; i < t.n && !cand[0]; i++) {     /* a PATH entry */
			int v = path_value(t.line[i]);
			const char *p;

			if (v < 0) {
				continue;
			}
			for (p = t.line[i] + v; *p; ) {
				size_t n = strcspn(p, ";");

				if (n && n < MAX_PATH) {
					memcpy(d, p, n);
					d[n] = '\0';
					norm_path(d);
					if (strcmp(d, "%PATH%") && has_boxclip(d)) {
						strcpy(cand, d);
						break;
					}
				}
				p += n;
				if (*p) {
					p++;
				}
			}
		}
	}
	for (env = getenv("PATH"); env && *env && !cand[0]; ) {     /* the PATH now */
		size_t n = strcspn(env, ";");

		if (n && n < MAX_PATH) {
			memcpy(d, env, n);
			d[n] = '\0';
			norm_path(d);
			if (has_boxclip(d)) {
				strcpy(cand, d);
			}
		}
		env += n;
		if (*env) {
			env++;
		}
	}
	if (!cand[0]) {
		sprintf(d, "%c:\\BOXCLIP", boot_drive());
		if (has_boxclip(d)) {
			strcpy(cand, d);
		}
	}
	if (cand[0]) {
		for (i = 0; i < t.n; i++) {
			int v = path_value(t.line[i]);

			if (v >= 0 && find_entry(t.line[i] + v, cand) >= 0) {
				g_old_path = 1;
			}
		}
		strcpy(g_old, cand);
		exe_version(g_old, g_oldver);
	}
	text_free(&t);
}

/* ---------------------------------------------------------- doing it */

static void progress(int done, int total)
{
	if (g_ui) {
		tui_progress(done, total);
	}
}

static int g_opt_path = 1, g_opt_paste = 1, g_opt_load = 1, g_opt_reset;
static int g_reboot;

#define NFILES  6

static void remove_files(const char *dir)
{
	char f[MAX_PATH];
	int i;

	for (i = 0; g_files[i]; i++) {
		join(f, dir, g_files[i]);
		if (exists(f)) {
			_dos_setfileattr(f, _A_NORMAL);
			remove(f);
		}
	}
}

/* DOS can't remove the current folder: step out of dir first. */
static int remove_dir(const char *dir)
{
	char cwd[MAX_PATH];
	size_t n = strlen(dir);

	if (getcwd(cwd, sizeof(cwd)) && !strnicmp(cwd, dir, n) &&
	    (cwd[n] == '\0' || cwd[n] == '\\')) {
		chdir("\\");
	}
	return rmdir(dir);
}

static int save_text(const char *file)
{
	if (!t.changed) {
		say("  %s didn't need changes.", file);
		return 0;
	}
	if (text_save(&t, file) != 0) {
		say("Couldn't write %s.", file);
		return -1;
	}
	say("  %s updated.", file);
	return 1;
}

static int do_install(void)
{
	char to[MAX_PATH], file[MAX_PATH];
	int i, step = 0, steps = NFILES + 3;
	int same = !strcmp(g_src, g_dest);
	int moving = g_old[0] && strcmp(g_old, g_dest) != 0;

	g_reboot = 0;
	progress(0, steps);

	/* 1. Files: from the payload, or copied from this folder. */
	if (!same || g_npak) {
		if (make_dirs(g_dest) != 0) {
			say("Couldn't create the folder %s.", g_dest);
			return 1;
		}
		say("Copying files to %s:", g_dest);
		for (i = 0; g_files[i]; i++) {
			int missing;

			if (same && !strcmp(g_files[i], "INSTALL.EXE")) {
				continue;               /* that's us, running */
			}
			join(to, g_dest, g_files[i]);
			if (put_file(g_files[i], to, &missing) != 0) {
				if (missing) {
					say("%s is missing from %s.", g_files[i],
					    g_npak ? "this INSTALL.EXE" : g_src);
				} else if (!strcmp(g_files[i], "BOXCLIPW.EXE")) {
					say("Couldn't write %s.  Is BOXCLIPW running?  Close Windows "
					    "and run INSTALL from plain DOS.", to);
				} else {
					say("Couldn't write %s.", to);
				}
				return 1;
			}
			say("  %s", g_files[i]);
			progress(++step, steps);
		}
	} else {
		say("The files are already in %s.", g_dest);
		step = NFILES;
		progress(step, steps);
	}
	if (moving) {
		remove_files(g_old);
		if (remove_dir(g_old) == 0) {
			say("Removed the old copy and its folder, %s.", g_old);
		} else {
			say("Removed the old copy from %s (the folder holds other files).", g_old);
		}
	}

	/* 2. AUTOEXEC.BAT. */
	autoexec_name(file);
	say("");
	say("Checking %s:", file);
	if (text_load(&t, file) != 0) {
		if (exists(file)) {
			say("Couldn't read %s; it was left alone.", file);
			goto winini;
		}
		memset(&t, 0, sizeof(t));           /* none yet: start one */
	}
	if (moving) {
		autoexec_path(&t, g_old, 0);
	}
	autoexec_path(&t, g_dest, g_opt_path);
	autoexec_boxpaste(&t, g_opt_paste, g_opt_reset);
	if (t.changed && !t.n) {
		t.changed = 0;                      /* nothing to write */
	}
	g_reboot = save_text(file) > 0;
	text_free(&t);

winini:
	progress(++step, steps);

	/* 3. WIN.INI. */
	say("");
	if (g_windir[0]) {
		join(file, g_windir, "WIN.INI");
		say("Checking %s:", file);
		if (text_load(&t, file) != 0) {
			say("Couldn't read %s; it was left alone.", file);
		} else {
			winini_load_line(&t, g_opt_load);
			if (g_opt_reset) {
				ini_remove_section(&t, "BOXCLIP");
			}
			if (g_filedir[0]) {
				ini_set(&t, "BOXCLIP", "FileDir", g_filedir);
			}
			save_text(file);
		}
		text_free(&t);
	} else {
		say("No Windows folder given: Windows left alone.");
	}
	progress(++step, steps);

	/* 4. The files folder. */
	if (g_windir[0] && g_filedir[0]) {
		if (make_dirs(g_filedir) == 0) {
			say("Files folder: %s", g_filedir);
		} else {
			say("Couldn't create the files folder %s; BOXCLIPW will try again "
			    "when it starts.", g_filedir);
		}
	}
	progress(++step, steps);
	return 0;
}

static int do_uninstall(int settings)
{
	char file[MAX_PATH];

	strcpy(g_dest, g_old);
	progress(0, 3);
	autoexec_name(file);
	say("Checking %s:", file);
	if (text_load(&t, file) == 0) {
		autoexec_path(&t, g_dest, 0);
		autoexec_boxpaste(&t, 0, 0);
		g_reboot = save_text(file) > 0;
	} else if (exists(file)) {
		say("Couldn't read %s; it was left alone.", file);
	}
	text_free(&t);
	progress(1, 3);

	if (g_windir[0]) {
		join(file, g_windir, "WIN.INI");
		say("Checking %s:", file);
		if (text_load(&t, file) == 0) {
			winini_load_line(&t, 0);
			if (settings) {
				ini_remove_section(&t, "BOXCLIP");
			}
			save_text(file);
		} else if (exists(file)) {
			say("Couldn't read %s; it was left alone.", file);
		}
		text_free(&t);
	}
	progress(2, 3);

	remove_files(g_dest);
	if (remove_dir(g_dest) == 0) {
		say("Removed BOXCLIP and its folder, %s.", g_dest);
	} else {
		say("Removed BOXCLIP's files from %s (the folder holds other files).", g_dest);
	}
	progress(3, 3);
	return 0;
}

/* Paths the user typed: full, no spaces, short enough. */
static int good_path(char *p)
{
	norm_path(p);
	return is_full_path(p) && !strchr(p, ' ') && strlen(p) < 60;
}

static void default_paths(void)
{
	if (!g_filedir[0]) {
		if (g_oldfiles[0]) {
			strcpy(g_filedir, g_oldfiles);
		} else {
			sprintf(g_filedir, "%c:\\CLIPBRD", boot_drive());
		}
	}
	if (g_old[0]) {
		g_opt_path = g_old_path;
		g_opt_paste = g_old_paste;
		g_opt_load = g_old_load;
	}
}

static const char *finish_note(void)
{
	static char s[300];

	s[0] = '\0';
	if (g_reboot) {
		strcat(s, "Restart the computer for the AUTOEXEC.BAT changes to take effect.  ");
	}
	if (windows_running()) {
		strcat(s, "Restart Windows to start the new BOXCLIPW.");
	} else if (g_opt_load && g_windir[0] && !g_reboot) {
		strcat(s, "BOXCLIPW starts the next time Windows does.");
	}
	while (*s && s[strlen(s) - 1] == ' ') {
		s[strlen(s) - 1] = '\0';
	}
	return s;
}

/* -------------------------------------------- plain (/Y) operation */

static int plain_main(int un)
{
	if (un) {
		if (!g_old[0]) {
			puts("BOXCLIP isn't installed (no BOXCLIP.EXE found).");
			return 1;
		}
		printf("Uninstalling BOXCLIP from %s.\n", g_old);
		do_uninstall(g_opt_reset);
		puts("Done.");
		return 0;
	}
	if (!g_dest[0]) {
		if (g_old[0]) {
			strcpy(g_dest, g_old);
		} else {
			sprintf(g_dest, "%c:\\BOXCLIP", boot_drive());
		}
	}
	default_paths();
	if (do_install() != 0) {
		return 1;
	}
	printf("\nBOXCLIP %s is installed in %s.  Read %s\\BOXCLIP.TXT for how to use it.\n",
	       VERSION, g_dest, g_dest);
	puts(finish_note());
	return 0;
}

/* -------------------------------------------- the full-screen setup */

#define ACT_INSTALL     1
#define ACT_REINSTALL   2
#define ACT_MOVE        3
#define ACT_UNINSTALL   4
#define ACT_EXIT        5

#define B_OK        1
#define B_BACK      2
#define B_CANCEL    3

static const char g_keys[] = "Enter=Continue|Esc=Cancel|Tab=Next|Alt+letter=Choose";

static int ui_welcome(void)
{
	static char found[90], items[3][60];
	static const char *list[3];
	static int acts[3];
	static ctl_t c[12];
	int n = 0, k = 0, sel = 0, r, nc = 0;

	memset(c, 0, sizeof(c));
	c[nc].type = C_TEXT; c[nc].x = 3; c[nc].y = 2; c[nc].flags = F_UPPER;
	c[nc++].label = "BOXCLIP shares the VirtualBox host clipboard with DOS and";
	c[nc].type = C_TEXT; c[nc].x = 3; c[nc].y = 3; c[nc].flags = F_UPPER;
	c[nc++].label = "Windows 3.x: text, formatted text, pictures and files.";
	if (g_old[0]) {
		sprintf(found, "BOXCLIP %s%sis installed in %s.", g_oldver, g_oldver[0] ? " " : "", g_old);
		sprintf(items[n], "Reinstall %s over it, in the same folder", VERSION);
		if (g_oldver[0] && strcmp(g_oldver, VERSION)) {
			sprintf(items[n], "Upgrade it to %s, in the same folder", VERSION);
		}
		acts[n++] = ACT_REINSTALL;
		strcpy(items[n], "Move it: install to a different folder");
		acts[n++] = ACT_MOVE;
		strcpy(items[n], "Uninstall BOXCLIP");
		acts[n++] = ACT_UNINSTALL;
	} else {
		strcpy(found, "BOXCLIP isn't installed on this computer yet.");
		sprintf(items[n], "Install BOXCLIP %s", VERSION);
		acts[n++] = ACT_INSTALL;
	}
	for (k = 0; k < n; k++) {
		list[k] = items[k];
	}
	c[nc].type = C_TEXT; c[nc].x = 3; c[nc].y = 5; c[nc].flags = F_UPPER;
	c[nc++].label = found;
	c[nc].type = C_TEXT; c[nc].x = 3; c[nc].y = 7;
	c[nc++].label = "&What would you like to do?";
	c[nc].type = C_LIST; c[nc].x = 4; c[nc].y = 9; c[nc].w = 54; c[nc].h = n;
	c[nc].items = list; c[nc].nitems = n; c[nc].val = &sel; c[nc].flags = F_ACTIVATE;
	nc++;
	c[nc].type = C_BUTTON; c[nc].x = 18; c[nc].y = 11 + n; c[nc].label = "&Continue";
	c[nc].id = B_OK; c[nc++].flags = F_DEFAULT;
	c[nc].type = C_BUTTON; c[nc].x = 34; c[nc].y = 11 + n; c[nc].label = "E&xit";
	c[nc].id = B_CANCEL; c[nc++].flags = F_CANCEL;

	tui_status("Enter=Continue|Esc=Exit|" "\x18\x19" "=Choose|Tab=Next");
	r = tui_dialog("Welcome to BOXCLIP Setup", 62, 13 + n, c, nc, 4, 0);
	return r == B_OK ? acts[sel] : ACT_EXIT;
}

static ctl_t g_oc[20];
static int g_oc_dest, g_oc_files, g_oc_win, g_oc_load;
static int g_keep;                      /* 0 keep settings, 1 reset */

static int check_options(int id)
{
	char ini[MAX_PATH];

	if (id != B_OK) {
		return -1;
	}
	if (!good_path(g_dest)) {
		tui_msg("Install Folder", "Please give a full path for the install folder, "
		        "such as C:\\BOXCLIP, with no spaces.", "OK");
		return g_oc_dest;
	}
	if (g_windir[0]) {
		norm_path(g_windir);
		join(ini, g_windir, "WIN.INI");
		if (!exists(ini)) {
			tui_msg("Windows Folder", "There is no WIN.INI in that folder.  Give the "
			        "folder Windows is installed in, or leave it empty to leave Windows "
			        "alone.", "OK");
			return g_oc_win;
		}
		if (!good_path(g_filedir)) {
			tui_msg("Files Folder", "Please give a full path for the files folder, "
			        "such as C:\\CLIPBRD, with no spaces.", "OK");
			return g_oc_files;
		}
	}
	return -1;
}

static int ui_options(int act)
{
	ctl_t *c = g_oc;
	int n = 0, h, reinstall = g_old[0] != 0;
	const char *title = act == ACT_REINSTALL ? "Reinstall BOXCLIP" :
	                    act == ACT_MOVE ? "Move BOXCLIP" : "Install BOXCLIP";

	memset(g_oc, 0, sizeof(g_oc));
	c[n].type = C_TEXT; c[n].x = 3; c[n].y = 2; c[n++].label = "Install fol&der:";
	g_oc_dest = n;
	c[n].type = C_EDIT; c[n].x = 22; c[n].y = 2; c[n].w = 42; c[n].buf = g_dest;
	c[n].size = 60; c[n].flags = F_UPPER | (act == ACT_REINSTALL ? F_DISABLED : 0);
	n++;
	c[n].type = C_TEXT; c[n].x = 3; c[n].y = 4; c[n++].label = "&Windows folder:";
	g_oc_win = n;
	c[n].type = C_EDIT; c[n].x = 22; c[n].y = 4; c[n].w = 42; c[n].buf = g_windir;
	c[n].size = 60; c[n].flags = F_UPPER;
	n++;
	c[n].type = C_TEXT; c[n].x = 22; c[n].y = 5; c[n].flags = F_UPPER;
	c[n++].label = "(leave it empty to leave Windows alone)";
	c[n].type = C_TEXT; c[n].x = 3; c[n].y = 7; c[n++].label = "&Files folder:";
	g_oc_files = n;
	c[n].type = C_EDIT; c[n].x = 22; c[n].y = 7; c[n].w = 42; c[n].buf = g_filedir;
	c[n].size = 60; c[n].flags = F_UPPER;
	n++;
	c[n].type = C_TEXT; c[n].x = 22; c[n].y = 8; c[n].flags = F_UPPER;
	c[n++].label = "(where BOXCLIPW pastes host files)";

	c[n].type = C_CHECK; c[n].x = 3; c[n].y = 10; c[n].val = &g_opt_path;
	c[n++].label = "Add the install folder to the &PATH in AUTOEXEC.BAT";
	c[n].type = C_CHECK; c[n].x = 3; c[n].y = 11; c[n].val = &g_opt_paste;
	c[n++].label = "Load B&OXPASTE in AUTOEXEC.BAT (Ctrl+Alt+V pastes in DOS)";
	g_oc_load = n;
	c[n].type = C_CHECK; c[n].x = 3; c[n].y = 12; c[n].val = &g_opt_load;
	c[n++].label = "&Start BOXCLIPW with Windows (load= in WIN.INI)";
	h = 17;
	if (reinstall) {
		c[n].type = C_TEXT; c[n].x = 3; c[n].y = 14; c[n++].label = "Settings:";
		c[n].type = C_RADIO; c[n].x = 14; c[n].y = 14; c[n].val = &g_keep; c[n].id = 0;
		c[n++].label = "&Keep my BOXCLIP settings";
		c[n].type = C_RADIO; c[n].x = 14; c[n].y = 15; c[n].val = &g_keep; c[n].id = 1;
		c[n++].label = "&Reset them to the defaults";
		h = 20;
	}
	c[n].type = C_BUTTON; c[n].x = 14; c[n].y = h - 2;
	c[n].label = act == ACT_REINSTALL ? "&Reinstall" : act == ACT_MOVE ? "&Move" : "&Install";
	if (reinstall && act == ACT_REINSTALL) {
		c[n].label = g_oldver[0] && strcmp(g_oldver, VERSION) ? "&Upgrade" : "Rei&nstall";
	}
	c[n].id = B_OK; c[n++].flags = F_DEFAULT;
	c[n].type = C_BUTTON; c[n].x = 31; c[n].y = h - 2; c[n].label = "&Back"; c[n++].id = B_BACK;
	c[n].type = C_BUTTON; c[n].x = 44; c[n].y = h - 2; c[n].label = "Cancel";
	c[n].id = B_CANCEL; c[n++].flags = F_CANCEL;

	tui_status(g_keys);
	return tui_dialog(title, 70, h, c, n, act == ACT_REINSTALL ? n - 3 : g_oc_dest, check_options);
}

static int ui_install(int act)
{
	char done[200];
	int r;

	if (act == ACT_REINSTALL) {
		strcpy(g_dest, g_old);
	} else if (!g_dest[0] || (act == ACT_MOVE && !strcmp(g_dest, g_old))) {
		sprintf(g_dest, "%c:\\BOXCLIP", boot_drive());
		if (act == ACT_MOVE && !strcmp(g_dest, g_old)) {
			sprintf(g_dest, "%c:\\DRIVERS\\BOXCLIP", boot_drive());
		}
	}
	default_paths();
	g_keep = 0;
	r = ui_options(act);
	if (r != B_OK) {
		return r;
	}
	g_opt_reset = g_keep;
	if (!g_windir[0]) {
		g_opt_load = 0;
	}
	tui_status("Installing...");
	tui_log_open(act == ACT_REINSTALL ? "Reinstalling" : act == ACT_MOVE ? "Moving" : "Installing");
	if (do_install() != 0) {
		tui_status("Enter=OK");
		tui_log_wait("Setup stopped; nothing more was changed.");
		return B_CANCEL;
	}
	sprintf(done, "BOXCLIP %s is installed in %s.  %s", VERSION, g_dest, finish_note());
	tui_status("Enter=OK");
	tui_log_wait(done);
	return B_OK;
}

static int ui_uninstall(void)
{
	static char what[100];
	static ctl_t c[10];
	int settings = 1, n = 0, r;

	memset(c, 0, sizeof(c));
	sprintf(what, "This removes BOXCLIP from %s,", g_old);
	c[n].type = C_TEXT; c[n].x = 3; c[n].y = 2; c[n].flags = F_UPPER; c[n++].label = what;
	c[n].type = C_TEXT; c[n].x = 3; c[n].y = 3; c[n].flags = F_UPPER;
	c[n++].label = "and its lines from AUTOEXEC.BAT and WIN.INI.";
	c[n].type = C_TEXT; c[n].x = 3; c[n].y = 4; c[n].flags = F_UPPER;
	c[n++].label = "Files in the files folder are kept.";
	c[n].type = C_CHECK; c[n].x = 3; c[n].y = 6; c[n].val = &settings;
	c[n++].label = "Also remove BOXCLIP's &settings from WIN.INI";
	c[n].type = C_BUTTON; c[n].x = 12; c[n].y = 9; c[n].label = "&Uninstall";
	c[n].id = B_OK; c[n++].flags = F_DEFAULT;
	c[n].type = C_BUTTON; c[n].x = 29; c[n].y = 9; c[n].label = "&Back"; c[n++].id = B_BACK;
	c[n].type = C_BUTTON; c[n].x = 40; c[n].y = 9; c[n].label = "Cancel";
	c[n].id = B_CANCEL; c[n++].flags = F_CANCEL;

	tui_status("Enter=Uninstall|Esc=Cancel|Tab=Next");
	r = tui_dialog("Uninstall BOXCLIP", 56, 11, c, n, 4, 0);
	if (r != B_OK) {
		return r;
	}
	tui_status("Uninstalling...");
	tui_log_open("Uninstalling");
	do_uninstall(settings);
	tui_status("Enter=OK");
	tui_log_wait(g_reboot ? "BOXCLIP is uninstalled.  Restart the computer to finish."
	                      : "BOXCLIP is uninstalled.");
	return B_OK;
}

static int ui_main(int un)
{
	char title[60];
	int r = B_BACK;

	sprintf(title, "BOXCLIP %s Setup", VERSION);
	tui_init(title);
	g_ui = 1;
	if (windows_running()) {
		tui_status("Enter=Continue|Esc=Exit");
		if (tui_msg("Windows Is Running",
		            "It's best to install from plain DOS: BOXCLIPW.EXE can't be replaced "
		            "while it runs, and the changes take effect after a restart anyway.\n\n"
		            "Exit Windows and run INSTALL again, or continue anyway?",
		            "&Continue|E&xit") != 0) {
			r = B_CANCEL;
		}
	}
	if (un && r == B_BACK) {
		if (g_old[0]) {
			r = ui_uninstall();
		} else {
			tui_msg("Uninstall", "BOXCLIP isn't installed: no BOXCLIP.EXE was found.", "OK");
			r = B_CANCEL;
		}
	}
	while (r == B_BACK) {
		int act = ui_welcome();

		if (act == ACT_EXIT) {
			break;
		}
		r = act == ACT_UNINSTALL ? ui_uninstall() : ui_install(act);
	}
	g_ui = 0;
	tui_done();
	return r == B_OK ? 0 : 1;
}

int main(int argc, char **argv)
{
	int i, un = 0;
	char *slash;

	setvbuf(stdout, NULL, _IONBF, 0);

	/* Where this INSTALL.EXE and the files to copy are. */
	_fullpath(g_self, argv[0], sizeof(g_self));
	strcpy(g_src, g_self);
	norm_path(g_src);
	read_payload();
	slash = strrchr(g_src, '\\');
	if (slash) {
		*(slash == g_src + 2 ? slash + 1 : slash) = '\0';
	}

	for (i = 1; i < argc; i++) {
		char *a = argv[i];

		if (a[0] != '/' && a[0] != '-') {
			continue;
		}
		switch (toupper((unsigned char)a[1])) {
		case 'Y':
			g_yes = 1;
			break;
		case 'U':
			un = 1;
			break;
		case 'R':
			g_opt_reset = 1;
			break;
		case 'D':
			if (a[2] == ':' && strlen(a + 3) < 60) {
				strcpy(g_dest, a + 3);
				norm_path(g_dest);
			}
			break;
		case 'F':
			if (a[2] == ':' && strlen(a + 3) < 60) {
				strcpy(g_filedir, a + 3);
				norm_path(g_filedir);
			}
			break;
		default:
			printf("BOXCLIP %s setup -- VirtualBox clipboard for DOS and Windows 3.x\n\n", VERSION);
			puts("INSTALL            full-screen setup (install, reinstall, move, uninstall)\n"
			     "INSTALL /Y         install with the defaults, no questions (reinstalls\n"
			     "                   over an existing copy, keeping its folder)\n"
			     "INSTALL /Y /U      uninstall, no questions\n"
			     "INSTALL /R         with /Y: reset BOXCLIP's settings to the defaults\n"
			     "INSTALL /D:C:\\DIR  install into C:\\DIR\n"
			     "INSTALL /F:C:\\DIR  BOXCLIPW's files folder (default C:\\CLIPBRD)\n"
			     "INSTALL /U         uninstall");
			return a[1] == '?' ? 0 : 1;
		}
	}
	if (g_dest[0] && (!is_full_path(g_dest) || strchr(g_dest, ' '))) {
		puts("/D needs a full path such as C:\\BOXCLIP.");
		return 1;
	}
	if (g_filedir[0] && !is_full_path(g_filedir)) {
		puts("/F needs a full path such as C:\\CLIPBRD.");
		return 1;
	}

	detect();
	if (g_yes) {
		printf("BOXCLIP %s setup -- VirtualBox clipboard for DOS and Windows 3.x\n\n", VERSION);
		if (g_old[0]) {
			printf("Found BOXCLIP %s in %s.\n", g_oldver, g_old);
		}
		return plain_main(un);
	}
	return ui_main(un);
}
