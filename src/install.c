/*
 * BOXCLIP - installer (DOS)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 *   INSTALL            asks where to install and what to set up
 *   INSTALL /Y         everything, with the defaults, no questions
 *   INSTALL /D:C:\DIR  install into C:\DIR
 *   INSTALL /F:C:\DIR  BOXCLIPW's files folder (default C:\CLIPBRD)
 *   INSTALL /U         uninstall (run the INSTALL.EXE in the install folder)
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
 * Copies the programs and docs, then (each one asked first):
 *   - adds the folder to the PATH in AUTOEXEC.BAT,
 *   - loads BOXPASTE from AUTOEXEC.BAT,
 *   - starts BOXCLIPW with Windows (load= in WIN.INI),
 *   - sets and creates BOXCLIPW's files folder (FileDir= in WIN.INI).
 * Edited files are backed up first (AUTOEXEC.BXK, WIN.BXK) unless a backup
 * already exists, lines are never added twice, and an older install's
 * lines are updated rather than duplicated.  New AUTOEXEC.BAT lines go
 * before the line that starts Windows, if there is one.
 */

#include <conio.h>
#include <ctype.h>
#include <direct.h>
#include <dos.h>
#include <fcntl.h>
#include <i86.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VERSION "1.6"

#define MAX_PATH    80
#define MAX_LINES   600
#define MAX_FILE    60000U

static const char *const g_files[] = {
	"BOXCLIP.EXE", "BOXCLIPW.EXE", "BOXPASTE.EXE", "INSTALL.EXE",
	"BOXCLIP.TXT", "COPYING.TXT", 0
};

static int g_yes;                       /* /Y: take every default */
static char g_dest[MAX_PATH];
static char g_filedir[MAX_PATH];        /* BOXCLIPW's files folder (/F:) */
static char g_src[MAX_PATH];
static char g_self[MAX_PATH];           /* this INSTALL.EXE */

static void join(char *out, const char *dir, const char *name);
static int exists(const char *path);
static int copy_file(const char *from, const char *to);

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

static int yes_no(const char *question, int def)
{
	int c;

	printf("%s [%s] ", question, def ? "Y/n" : "y/N");
	if (g_yes) {
		puts(def ? "Y" : "N");
		return def;
	}
	for (;;) {
		c = toupper(getch());
		if (c == '\r') {
			c = def ? 'Y' : 'N';
		}
		if (c == 'Y' || c == 'N') {
			printf("%c\n", c);
			return c == 'Y';
		}
		if (c == 27 || c == 3) {        /* Esc, Ctrl-C */
			puts("\nCancelled.");
			exit(1);
		}
	}
}

static void ask_line(const char *question, char *buf, size_t size)
{
	char line[MAX_PATH + 2];
	size_t n;

	printf("%s [%s]: ", question, buf);
	if (g_yes) {
		puts("");
		return;
	}
	if (!fgets(line, sizeof(line), stdin)) {
		return;
	}
	n = strlen(line);
	while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ')) {
		line[--n] = '\0';
	}
	if (n && n < size) {
		strcpy(buf, line);
	}
}

/* Upper case, forward slashes to backslashes, no trailing backslash
 * (except "C:\"). */
static void norm_path(char *p)
{
	size_t n;

	for (; *p; p++) {
		*p = (char)(*p == '/' ? '\\' : toupper((unsigned char)*p));
	}
	p -= strlen(p);
	n = strlen(p);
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
		printf("%s is too big to edit safely.\n", path);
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
			printf("  (the old one is saved as %s)\n", bak);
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

static void autoexec_path(text_t *t, int add)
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
		e = find_entry(t->line[i] + v, g_dest);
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
	if (last >= 0 && strlen(t->line[last]) + strlen(g_dest) + 2 < sizeof(line)) {
		size_t n;

		strcpy(line, t->line[last]);
		n = strlen(line);
		while (n && (line[n - 1] == ' ' || line[n - 1] == '\t')) {
			line[--n] = '\0';
		}
		if (n && line[n - 1] != ';' && line[n - 1] != '=') {
			strcat(line, ";");
		}
		strcat(line, g_dest);
		text_set(t, last, line);
	} else {
		sprintf(line, "SET PATH=%%PATH%%;%s", g_dest);
		text_insert(t, insert_point(t), line);
	}
}

/* Lines that run BOXPASTE: updates (or removes) them; returns how many. */
static int autoexec_boxpaste(text_t *t, int add)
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
			sprintf(line, "%.*s%s%s", (int)(w - t->line[i]), t->line[i], prog, w + len);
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

/* ---------------------------------------------------------- the steps */

static text_t t;                        /* big: kept off the stack */

static int edit_autoexec(int path, int boxpaste, int add)
{
	char file[MAX_PATH];

	sprintf(file, "%c:\\AUTOEXEC.BAT", boot_drive());
	if (text_load(&t, file) != 0) {
		if (!add || exists(file)) {
			printf("Couldn't read %s.\n", file);
			return -1;
		}
		memset(&t, 0, sizeof(t));       /* none yet: start one */
	}
	if (path) {
		autoexec_path(&t, add);
	}
	if (boxpaste) {
		autoexec_boxpaste(&t, add);
	}
	if (t.changed) {
		if (text_save(&t, file) != 0) {
			printf("Couldn't write %s.\n", file);
			text_free(&t);
			return -1;
		}
		printf("  %s updated.\n", file);
	} else {
		printf("  %s already had it.\n", file);
	}
	text_free(&t);
	return t.changed;
}

/* load: 1 add BOXCLIPW to load=, 0 take it out, -1 leave it; filedir: the
 * folder BOXCLIPW's file dialogs start in (0 = leave it). */
static int edit_winini(const char *windir, int load, const char *filedir)
{
	char file[MAX_PATH];

	join(file, windir, "WIN.INI");
	if (text_load(&t, file) != 0) {
		printf("Couldn't read %s.\n", file);
		return -1;
	}
	if (load >= 0) {
		winini_load_line(&t, load);
	}
	if (filedir) {
		ini_set(&t, "BOXCLIP", "FileDir", filedir);
	}
	if (t.changed) {
		if (text_save(&t, file) != 0) {
			printf("Couldn't write %s.\n", file);
			text_free(&t);
			return -1;
		}
		printf("  %s updated.\n", file);
	} else {
		printf("  %s already had it.\n", file);
	}
	text_free(&t);
	return 0;
}

static int install(void)
{
	char to[MAX_PATH], windir[MAX_PATH];
	int i, reboot = 0, same;

	if (!g_dest[0]) {
		sprintf(g_dest, "%c:\\BOXCLIP", boot_drive());
		while (!g_yes) {
			ask_line("Install into", g_dest, sizeof(g_dest));
			norm_path(g_dest);
			if (is_full_path(g_dest) && !strchr(g_dest, ' ') && strlen(g_dest) < 60) {
				break;
			}
			puts("Please give a full path such as C:\\BOXCLIP (no spaces).");
		}
	}

	/* 1. Files: from the payload, or copied from this folder. */
	same = !strcmp(g_src, g_dest);
	if (!same || g_npak) {
		if (make_dirs(g_dest) != 0) {
			printf("Couldn't create %s.\n", g_dest);
			return 1;
		}
		printf("%s to %s:", g_npak ? "Installing" : "Copying", g_dest);
		for (i = 0; g_files[i]; i++) {
			int missing;

			if (same && !strcmp(g_files[i], "INSTALL.EXE")) {
				continue;               /* that's us, running */
			}
			join(to, g_dest, g_files[i]);
			if (put_file(g_files[i], to, &missing) != 0) {
				if (missing) {
					printf("\n%s is missing from %s.\n", g_files[i],
					       g_npak ? "this INSTALL.EXE" : g_src);
				} else {
					printf("\nCouldn't write %s to %s", g_files[i], g_dest);
					if (!strcmp(g_files[i], "BOXCLIPW.EXE")) {
						printf(" (is it running? Close Windows first)");
					}
					puts(".");
				}
				return 1;
			}
			printf(" %s", g_files[i]);
		}
		puts("");
	} else {
		printf("The files are already in %s.\n", g_dest);
	}

	/* 2. AUTOEXEC.BAT. */
	puts("");
	{
		int path = yes_no("Add it to the PATH in AUTOEXEC.BAT, so BOXCLIP works from any folder?", 1);
		int boxpaste = yes_no("Load BOXPASTE from AUTOEXEC.BAT (paste with Ctrl+Alt+V in DOS programs)?", 1);

		if (path || boxpaste) {
			if (edit_autoexec(path, boxpaste, 1) > 0) {
				reboot = 1;
			}
		}
	}

	/* 3. WIN.INI. */
	find_windows(windir);
	puts("");
	if (!windir[0] && !g_yes) {
		puts("Windows wasn't found on the PATH or in \\WINDOWS.");
		ask_line("Windows folder (leave empty to skip)", windir, sizeof(windir));
		norm_path(windir);
	}
	if (windir[0]) {
		char q[120];
		char ini[MAX_PATH];

		join(ini, windir, "WIN.INI");
		if (!exists(ini)) {
			printf("No WIN.INI in %s; skipping Windows.\n", windir);
		} else {
			int load;

			sprintf(q, "Start BOXCLIPW with Windows (load= in %s)?", ini);
			load = yes_no(q, 1);

			/* Where BOXCLIPW pastes host files and copies files from. */
			if (!g_filedir[0] && text_load(&t, ini) == 0) {
				ini_get(&t, "BOXCLIP", "FileDir", g_filedir, sizeof(g_filedir));
				text_free(&t);
			}
			if (!g_filedir[0]) {
				sprintf(g_filedir, "%c:\\CLIPBRD", boot_drive());
			}
			puts("");
			puts("BOXCLIPW pastes host files into, and copies files from, a files folder");
			puts("by default (you can change it later from its icon's menu).");
			while (!g_yes) {
				ask_line("Files folder", g_filedir, sizeof(g_filedir));
				norm_path(g_filedir);
				if (is_full_path(g_filedir) && strlen(g_filedir) < 60) {
					break;
				}
				puts("Please give a full path such as C:\\CLIPBRD.");
			}
			if (make_dirs(g_filedir) != 0) {
				printf("Couldn't create %s; BOXCLIPW will try again when it starts.\n", g_filedir);
			}
			edit_winini(windir, load ? 1 : -1, g_filedir);
		}
	} else {
		puts("Skipping Windows.");
	}

	puts("");
	printf("BOXCLIP %s is installed in %s.  Read %s\\BOXCLIP.TXT for how to use it.\n",
	       VERSION, g_dest, g_dest);
	if (reboot) {
		puts("Restart the computer for the AUTOEXEC.BAT changes to take effect.");
	}
	if (windows_running()) {
		puts("Restart Windows to start the new BOXCLIPW.");
	}
	return 0;
}

static int uninstall(void)
{
	char file[MAX_PATH], windir[MAX_PATH];
	int i;

	printf("This removes BOXCLIP from %s and takes it out of AUTOEXEC.BAT and WIN.INI.\n", g_dest);
	if (!g_yes && !yes_no("Uninstall?", 0)) {
		return 1;
	}
	edit_autoexec(1, 1, 0);
	find_windows(windir);
	if (windir[0]) {
		join(file, windir, "WIN.INI");
		if (exists(file)) {
			edit_winini(windir, 0, 0);
		}
	}
	for (i = 0; g_files[i]; i++) {
		join(file, g_dest, g_files[i]);
		if (exists(file)) {
			_dos_setfileattr(file, _A_NORMAL);
			remove(file);
		}
	}
	if (rmdir(g_dest) == 0) {
		printf("%s removed.\n", g_dest);
	} else {
		printf("Files removed; %s still holds other files.\n", g_dest);
	}
	puts("Restart the computer to finish.");
	return 0;
}

int main(int argc, char **argv)
{
	int i, un = 0;
	char *slash;

	setvbuf(stdout, NULL, _IONBF, 0);
	printf("BOXCLIP %s setup -- VirtualBox clipboard for DOS and Windows 3.x\n\n", VERSION);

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
		case 'D':
			if (a[2] == ':' && strlen(a + 3) < sizeof(g_dest)) {
				strcpy(g_dest, a + 3);
				norm_path(g_dest);
			}
			break;
		case 'F':
			if (a[2] == ':' && strlen(a + 3) < sizeof(g_filedir)) {
				strcpy(g_filedir, a + 3);
				norm_path(g_filedir);
			}
			break;
		default:
			puts("INSTALL            install, asking about each step\n"
			     "INSTALL /Y         install with the defaults, no questions\n"
			     "INSTALL /D:C:\\DIR  install into C:\\DIR\n"
			     "INSTALL /F:C:\\DIR  BOXCLIPW's files folder (default C:\\CLIPBRD)\n"
			     "INSTALL /U         uninstall (the copy in the install folder)");
			return a[1] == '?' ? 0 : 1;
		}
	}

	if (windows_running()) {
		puts("Windows is running.  It's best to install from plain DOS: BOXCLIPW.EXE\n"
		     "can't be replaced while it runs, and the changes take effect after a\n"
		     "restart anyway.");
		if (!yes_no("Continue anyway?", 0)) {
			return 1;
		}
		puts("");
	}

	if (un) {
		if (!g_dest[0]) {
			strcpy(g_dest, g_src);
		}
		return uninstall();
	}
	if (g_dest[0] && (!is_full_path(g_dest) || strchr(g_dest, ' '))) {
		puts("/D needs a full path such as C:\\BOXCLIP.");
		return 1;
	}
	if (g_filedir[0] && !is_full_path(g_filedir)) {
		puts("/F needs a full path such as C:\\CLIPBRD.");
		return 1;
	}
	return install();
}
