/*
 * BOXCLIP - file transfers with the host clipboard (DOS and Windows 3.x)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Receiving saves the files and folders copied on the host into a DOS
 * folder (BOXCLIP /F, BOXCLIPW's "Paste host files here").  Long or non-DOS
 * names get a DOS 8.3 name (LONGFI~1.TXT style); the host's modification
 * times are kept.
 *
 * Sending offers DOS files and folders on the host clipboard and answers
 * the host's requests for them (BOXCLIP /F FILES, BOXCLIPW's drop target and
 * "Copy files to host").
 *
 * The same code serves both programs.  The host connection is the
 * caller's; messages, memory for host-visible buffers and polling go
 * through the small platform part at the end of this file (DOS) or in
 * boxclipw.c (Windows).  All names and paths here are in the DOS code page.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dos.h>
#include <direct.h>
#include <fcntl.h>
#include <i86.h>

#ifdef BOXCLIP_WIN
#include <windows.h>
#include "plat_w16.h"
#else
#include <bios.h>
#include "dosmem.h"
#endif

#include "shcltx.h"
#include "xlat.h"
#include "translit.h"
#include "vbfiles.h"


#define NAME_MAX_UTF8   512             /* host names, UTF-8 */
#define PATH_MAX_UTF8   1024            /* transfer-relative path */
#define DOS_PATH_MAX    80
#define MAX_DEPTH       12
#define DATA_CHUNK      32768U

#define TICKS_WAIT      91              /* 5 s for the host to set up */

typedef struct {
	shcl_t *s;
	uint64_t ctx;
	const uint16_t *cp;
	int list_only, overwrite, quiet, no_parent;
	volatile int *brk;
	int (*confirm)(const char *dospath);
	vbf_item_fn item;
	const uint16_t *item_cp;

	/* Buffers in one DOS block, by linear address. */
	uint32_t blk, name_lin, info_lin, path_lin, data_lin;
	char __far *name;
	uint8_t __far *info;
	char __far *path;                   /* current transfer-relative path */
	uint8_t __far *data;

	unsigned long files, dirs, skipped, failed;
	int cancelled;                      /* "Cancel" at a replace question */
	uint64_t bytes;
	uint32_t data_ticks;                /* time spent moving file data */
	uint32_t formats_seen;              /* last format report on the way */
} rx_t;

/* Timer ticks, 18.2 a second. */
static uint32_t ticks(void)
{
#ifdef BOXCLIP_WIN
	return GetTickCount() / 55;
#else
	return *(volatile uint32_t __far *)MK_FP(0x40, 0x6C);
#endif
}

static int stopped(volatile int *brk)
{
	vbf_poll();
	return brk && *brk;
}

/* Prints " in 12.3 s (456 KB/s)" for a byte count and BIOS ticks. */
static int halted(rx_t *x)
{
	return x->cancelled || stopped(x->brk);
}

/* "512 bytes", "48.13 KB", "3.40 MB", "1.25 GB" (1 KB = 1024 bytes). */
void vbf_size(char *out, uint64_t n)
{
	static const char *const unit[] = { "KB", "MB", "GB" };
	uint64_t u = 1024;
	unsigned long h;
	int i = 0;

	if (n < 1024) {
		sprintf(out, "%lu byte%s", (unsigned long)n, n == 1 ? "" : "s");
		return;
	}
	while (i < 2 && n >= u * 1024) {
		u *= 1024;
		i++;
	}
	h = (unsigned long)((n * 100 + u / 2) / u);     /* hundredths */
	if (h >= 102400UL && i < 2) {               /* 1023.999 KB rounds to 1.00 MB */
		u *= 1024;
		i++;
		h = (unsigned long)((n * 100 + u / 2) / u);
	}
	sprintf(out, "%lu.%02lu %s", h / 100, h % 100, unit[i]);
}

static void print_rate(uint64_t bytes, uint32_t t)
{
	unsigned long tenths;
	char rate[24];

	if (!bytes || !t) {
		return;
	}
	tenths = (unsigned long)t * 100UL / 182UL;
	vbf_print(VBF_OUT, " in %lu.%lu s", tenths / 10, tenths % 10);
	vbf_size(rate, bytes * 182 / ((uint64_t)t * 10));
	vbf_print(VBF_OUT, " (%s/s)", rate);
}

static int32_t err_out(const char *what, int32_t rc)
{
	if (rc == VERR_ACCESS_DENIED) {
		vbf_print(VBF_ERR, "BOXCLIP: %s: file transfers are switched off.\n"
		        "  Enable them with the VM off:\n"
		        "    VBoxManage modifyvm \"VM name\" --clipboard-file-transfers enabled\n"
		        "  and in the VM window: Devices > Shared Clipboard > File Transfers.\n", what);
	} else {
		vbf_print(VBF_ERR, "BOXCLIP: %s: %s\n", what, shcl_strerror(rc));
	}
	return rc;
}

/* --- names --- */

/* Decodes one UTF-8 character from *p (far string). */
static uint16_t utf8_next(const char __far **p)
{
	const unsigned char __far *s = (const unsigned char __far *)*p;
	uint32_t c = *s++;
	int extra = 0;

	if (c >= 0xF0) {
		c &= 0x07;
		extra = 3;
	} else if (c >= 0xE0) {
		c &= 0x0F;
		extra = 2;
	} else if (c >= 0xC0) {
		c &= 0x1F;
		extra = 1;
	} else if (c >= 0x80) {
		c = '?';
	}
	while (extra-- && (*s & 0xC0) == 0x80) {
		c = (c << 6) | (*s++ & 0x3F);
	}
	*p = (const char __far *)s;
	return c > 0xFFFF ? '?' : (uint16_t)c;
}

/* One character of a host name as a DOS file name character, or 0 to drop
 * it.  *changed is set if the result isn't the same character. */
static char dos_char(const uint16_t *cp, uint16_t u, int *changed)
{
	uint8_t b;

	if (u >= 'a' && u <= 'z') {
		return (char)(u - 32);
	}
	if ((u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9')) {
		return (char)u;
	}
	if (u < 0x80) {
		if (strchr("!#$%&'()-@^_`{}~", (char)u) && u) {
			return (char)u;
		}
		*changed = 1;
		return u == ' ' ? 0 : '_';
	}
	/* Accented letters: upper case, as DOS keeps names. */
	if ((u >= 0xE0 && u <= 0xFE && u != 0xF7)) {
		u -= 0x20;
	}
	b = uni_to_cp(cp, u);
	if (b < 0x80 || cp_to_uni(cp, b) != u) {
		/* Not in the code page: the plain letter (e -> E for e acute). */
		static const char fold[] = "AAAAAAACEEEEIIIIDNOOOOO_OUUUUY_S"
		                           "AAAAAAACEEEEIIIIDNOOOOO_OUUUUY_Y";

		*changed = 1;
		if (u >= 0xC0 && u <= 0xFF && fold[u - 0xC0] != '_') {
			return fold[u - 0xC0];
		}
		return '_';
	}
	return (char)b;
}

static int exists(const char *path)
{
	struct find_t f;

	return _dos_findfirst(path, _A_NORMAL | _A_SUBDIR | _A_HIDDEN | _A_SYSTEM | _A_RDONLY, &f) == 0;
}

/* Makes a DOS 8.3 name for a host name.  dir is the DOS directory ("" or
 * ending in '\').  Returns 1 if the name fit unchanged, 0 if it was
 * shortened, -1 if no free short name was found. */
static int short_name(const uint16_t *cp, const char __far *host, const char *dir, char *out)
{
	char base[9], ext[4], full[DOS_PATH_MAX + 14];
	const char __far *p = host, __far *dot = 0, __far *q;
	int nb = 0, ne = 0, changed = 0, n;

	for (q = host; *q; q++) {
		if (*q == '.' && q != host) {
			dot = q;
		}
	}
	/* Base: up to the last dot. */
	while (*p && p != dot) {
		uint16_t u = utf8_next(&p);
		char c = u == '.' ? (changed = 1, (char)0) : dos_char(cp, u, &changed);

		if (c) {
			if (nb < 8) {
				base[nb++] = c;
			} else {
				changed = 1;
			}
		}
	}
	if (dot) {
		p = dot + 1;
		while (*p) {
			uint16_t u = utf8_next(&p);
			char c = u == '.' ? (changed = 1, (char)0) : dos_char(cp, u, &changed);

			if (c) {
				if (ne < 3) {
					ext[ne++] = c;
				} else {
					changed = 1;
				}
			}
		}
	}
	if (!nb) {
		strcpy(base, "FILE");
		nb = 4;
		changed = 1;
	}
	base[nb] = ext[ne] = '\0';

	if (!changed) {
		sprintf(out, ne ? "%s.%s" : "%s", base, ext);
		return 1;
	}
	for (n = 1; n < 1000; n++) {
		char tail[6];
		int keep;

		sprintf(tail, "~%d", n);
		keep = 8 - (int)strlen(tail);
		if (keep > nb) {
			keep = nb;
		}
		sprintf(out, ne ? "%.*s%s.%s" : "%.*s%s", keep, base, tail, ext);
		sprintf(full, "%s%s", dir, out);
		if (!exists(full)) {
			return 0;
		}
	}
	return -1;
}

/* Prints a host name in the DOS code page. */
static void print_host(int kind, const uint16_t *cp, const char __far *s)
{
	char buf[80];
	unsigned n = 0;

	while (*s) {
		uint16_t u = utf8_next(&s);

		buf[n++] = (char)(u < 0x20 ? '?' : uni_to_cp(cp, u));
		if (n == sizeof(buf) - 1 || !*s) {
			buf[n] = '\0';
			vbf_print(kind, "%s", buf);
			n = 0;
		}
	}
}

/* --- DOS file times --- */

static void set_time(int fd, const uint8_t __far *info)
{
	int64_t ns = *(const int64_t __far *)(info + SHCL_FSINFO_MTIME_OFF);
	long secs, days, rem;
	int y = 1970, m, mdays;
	static const unsigned char dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	if (ns <= 0) {
		return;
	}
	secs = (long)(ns / 1000000000LL);
	days = secs / 86400L;
	rem = secs % 86400L;
	for (;;) {
		int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;

		if (days < 365 + leap) {
			break;
		}
		days -= 365 + leap;
		y++;
	}
	if (y < 1980 || y > 2107) {
		return;
	}
	for (m = 0; m < 12; m++) {
		mdays = dm[m] + (m == 1 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0));
		if (days < mdays) {
			break;
		}
		days -= mdays;
	}
	/* The host gives UTC; DOS has no time zone, so it's stored as is. */
	_dos_setftime(fd, (unsigned)(((y - 1980) << 9) | ((m + 1) << 5) | (days + 1)),
	              (unsigned)(((rem / 3600) << 11) | (((rem / 60) % 60) << 5) | ((rem % 60) / 2)));
}

/* --- transfer --- */

static size_t far_strlen(const char __far *s)
{
	size_t n = 0;

	while (s[n]) {
		n++;
	}
	return n;
}

static void far_strcpy(char __far *d, const char __far *s)
{
	while ((*d++ = *s++) != 0) {
	}
}

static uint64_t info_size(const uint8_t __far *info)
{
	return *(const uint64_t __far *)(info + SHCL_FSINFO_SIZE_OFF);
}

static int info_is_dir(const uint8_t __far *info)
{
	uint32_t mode = *(const uint32_t __far *)(info + SHCL_FSINFO_MODE_OFF);

	return (mode & SHCL_FS_TYPE_MASK) == SHCL_FS_TYPE_DIR;
}

static void indent(int depth)
{
	while (depth-- > 0) {
		vbf_print(VBF_OUT, "  ");
	}
}

static int do_item(rx_t *x, const char *dosdir, int depth);

/* Copies the file x->path into dospath. */
static int save_file(rx_t *x, const char *dospath, const uint8_t *info)
{
	uint64_t h;
	int32_t rc;
	int fd, ok = 1;
	unsigned written;
	uint32_t got, t0;

	rc = shcltx_obj_open(x->s, x->ctx, x->path_lin, (uint32_t)far_strlen(x->path) + 1, &h);
	if (rc < 0) {
		vbf_print(VBF_ERR, "BOXCLIP: can't open on host: %s\n", shcl_strerror(rc));
		return 0;
	}
	if (_dos_creat(dospath, _A_NORMAL, &fd) != 0) {
		vbf_print(VBF_ERR, "BOXCLIP: can't create %s\n", dospath);
		shcltx_obj_close(x->s, x->ctx, h);
		return 0;
	}
	t0 = ticks();
	for (;;) {
		if (halted(x)) {
			ok = 0;
			break;
		}
		rc = shcltx_obj_read(x->s, x->ctx, h, x->data_lin, DATA_CHUNK, &got);
		if (rc < 0) {
			vbf_print(VBF_ERR, "BOXCLIP: reading from host: %s\n", shcl_strerror(rc));
			ok = 0;
			break;
		}
		if (!got) {
			break;
		}
		if (_dos_write(fd, x->data, (unsigned)got, &written) != 0 || written != got) {
			vbf_print(VBF_ERR, "BOXCLIP: writing %s failed (disk full?)\n", dospath);
			ok = 0;
			break;
		}
		x->bytes += got;
	}
	x->data_ticks += ticks() - t0;
	if (ok) {
		set_time(fd, info);
	}
	_dos_close(fd);
	shcltx_obj_close(x->s, x->ctx, h);
	if (!ok) {
		remove(dospath);
	}
	return ok;
}

/* Handles the item whose name is in x->name and information in x->info,
 * inside DOS directory dosdir ("" or ending in '\'). */
static int do_item(rx_t *x, const char *dosdir, int depth)
{
	uint8_t info[SHCL_FSINFO_SIZE];
	char shortn[13], dospath[DOS_PATH_MAX + 14];
	size_t plen = far_strlen(x->path), nlen = far_strlen(x->name);
	int is_dir, fit, k;

	if (halted(x)) {
		return 0;
	}
	for (k = 0; k < SHCL_FSINFO_SIZE; k++) {
		info[k] = x->info[k];
	}
	is_dir = info_is_dir(info);

	/* Extend the transfer path with this name. */
	if (plen + nlen + 2 > PATH_MAX_UTF8) {
		vbf_print(VBF_ERR, "%s", "BOXCLIP: path too long, skipped: ");
		print_host(VBF_ERR, x->cp, x->name);
		vbf_print(VBF_ERR, "\n");
		x->skipped++;
		return 1;
	}
	if (plen) {
		x->path[plen] = '/';
		far_strcpy(x->path + plen + 1, x->name);
	} else {
		far_strcpy(x->path, x->name);
	}

	fit = short_name(x->cp, x->name, dosdir, shortn);
	if (fit < 0 || strlen(dosdir) + strlen(shortn) > DOS_PATH_MAX) {
		vbf_print(VBF_ERR, "%s", "BOXCLIP: no DOS name for ");
		print_host(VBF_ERR, x->cp, x->name);
		vbf_print(VBF_ERR, "%s", ", skipped\n");
		x->skipped++;
		x->path[plen] = '\0';
		return 1;
	}
	sprintf(dospath, "%s%s", dosdir, shortn);

	if (x->item) {
		char disp[80];
		const char __far *p = x->name;
		unsigned n = 0;

		/* The host name in the item_cp code page, for showing. */
		while (*p && n < sizeof(disp) - XL_MAX - 1) {
			uint16_t u = utf8_next(&p);
			uint8_t b[XL_MAX];
			unsigned k, m = xl_char(x->item_cp, u < 0x20 ? '?' : u, 0, XL_CONVERT, b);

			for (k = 0; k < m; k++) {
				disp[n++] = (char)b[k];
			}
		}
		disp[n] = '\0';
		x->item(disp, shortn, fit, depth, is_dir, is_dir ? 0 : (uint32_t)info_size(info));
	}

	if ((!x->quiet || x->list_only) && !(x->item && x->quiet)) {
		indent(depth);
		if (x->list_only) {
			print_host(VBF_OUT, x->cp, x->name);
			if (is_dir) {
				vbf_print(VBF_OUT, "%s", "\\");
			} else {
				char sz[24];

				vbf_size(sz, info_size(info));
				vbf_print(VBF_OUT, "  (%s)", sz);
			}
			if (!fit) {
				vbf_print(VBF_OUT, "  -> %s", shortn);
			}
		} else {
			print_host(VBF_OUT, x->cp, x->name);
			if (!fit) {
				vbf_print(VBF_OUT, " -> %s", shortn);
			}
			if (is_dir) {
				vbf_print(VBF_OUT, "%s", "\\");
			}
		}
		vbf_print(VBF_OUT, "\n");
	}

	if (is_dir) {
		uint64_t h;
		uint32_t count = 0, i;
		int32_t rc;
		char sub[DOS_PATH_MAX + 14];

		x->dirs++;
		if (depth >= MAX_DEPTH) {
			vbf_print(VBF_ERR, "%s", "BOXCLIP: folders nested too deep, skipped\n");
			x->skipped++;
			x->path[plen] = '\0';
			return 1;
		}
		if (depth == 0 && x->no_parent) {
			strcpy(sub, dosdir);        /* its contents go straight into dest */
		} else if (!x->list_only && !exists(dospath) && mkdir(dospath) != 0) {
			vbf_print(VBF_ERR, "BOXCLIP: can't create folder %s\n", dospath);
			x->failed++;
			x->path[plen] = '\0';
			return 1;
		} else {
			sprintf(sub, "%s\\", dospath);
		}
		rc = shcltx_list_open(x->s, x->ctx, x->path_lin, (uint32_t)far_strlen(x->path) + 1, &h);
		if (rc < 0) {
			err_out("listing a host folder", rc);
			x->failed++;
			x->path[plen] = '\0';
			return 1;
		}
		shcltx_list_count(x->s, x->ctx, h, &count);
		for (i = 0; i < count; i++) {
			x->name[0] = '\0';
			rc = shcltx_list_entry(x->s, x->ctx, h, x->name_lin, NAME_MAX_UTF8, x->info_lin);
			if (rc < 0) {
				break;                  /* VERR_NO_MORE_FILES at the end */
			}
			x->name[NAME_MAX_UTF8 - 1] = '\0';
			if (!x->name[0]) {
				continue;
			}
			if (!do_item(x, sub, depth + 1)) {
				break;
			}
		}
		shcltx_list_close(x->s, x->ctx, h);
	} else if (!x->list_only) {
		int ask = fit && exists(dospath) && !x->overwrite;

		if (ask && x->confirm) {
			ask = x->confirm(dospath);  /* 1 replace, 0 skip, -1 stop */
			if (ask < 0) {
				x->cancelled = 1;
				x->path[plen] = '\0';
				return 0;
			}
			ask = !ask;
			if (ask) {
				x->skipped++;
			}
		} else if (ask) {
			vbf_print(VBF_ERR, "BOXCLIP: %s exists, skipped (/O overwrites)\n", dospath);
			x->skipped++;
		}
		if (ask) {
			/* skipped */
		} else if (save_file(x, dospath, info)) {
			x->files++;
		} else {
			x->failed++;
		}
	} else {
		x->files++;
		x->bytes += info_size(info);
	}
	x->path[plen] = '\0';
	return !(halted(x));
}

/* Waits for the host's format report; returns the formats, or 0. */
static uint32_t wait_formats(rx_t *x)
{
	uint32_t start = ticks(), msg, cparms, formats = 0;

	while (ticks() - start < 27) {
		if (shcl_peek(x->s, &msg, &cparms) < 0) {
			vbox_idle();
			continue;
		}
		if (msg == SHCL_MSG_FORMATS_REPORT) {
			if (shcl_get_formats(x->s, &formats) >= 0 && formats) {
				return formats;         /* empty ones are placeholders */
			}
		} else {
			shcl_skip(x->s, msg, cparms);
		}
	}
	return formats;
}

/* Agrees on a host -> guest transfer.  Returns 0 when it has started. */
/* Leftovers from an earlier transfer on this connection (BOXCLIPW stays
 * connected): after a failure the host sends ERROR and then UNINITIALIZED,
 * and a finished transfer is announced as UNINITIALIZED too.  A new
 * transfer must not take them for its own answer. */
static void drain(rx_t *x)
{
	uint32_t msg, cparms;
	unsigned k;

	for (k = 0; k < 32 && shcl_peek(x->s, &msg, &cparms) >= 0; k++) {
		if (msg == SHCL_MSG_FORMATS_REPORT) {
			uint32_t f = 0;

			shcl_get_formats(x->s, &f);
			x->formats_seen = f;
		} else {
			shcl_skip(x->s, msg, cparms);
		}
	}
}

#define TRANSFER_ID(ctx) ((uint16_t)((ctx) >> 32))

static int32_t start_transfer(rx_t *x)
{
	uint32_t start, msg, cparms, dir, status;
	int32_t rc, trc;
	int have_id = 0;
	uint16_t id = 0;

	drain(x);
	rc = shcltx_reply_status(x->s, 0, SHCL_TX_REQUESTED, 0);
	if (rc < 0) {
		return err_out("asking the host for its files", rc);
	}
	start = ticks();
	while (ticks() - start < TICKS_WAIT) {
		if (halted(x)) {
			return VERR_CANCELLED;
		}
		if (shcl_peek(x->s, &msg, &cparms) < 0) {
			vbox_idle();
			continue;
		}
		if (msg != SHCL_MSG_TRANSFER_STATUS) {
			if (msg == SHCL_MSG_FORMATS_REPORT) {
				uint32_t f = 0;

				shcl_get_formats(x->s, &f);
				x->formats_seen = f;
			} else {
				shcl_skip(x->s, msg, cparms);
			}
			continue;
		}
		{
			uint64_t ctx;

			rc = shcltx_get_status(x->s, &ctx, &dir, &status, &trc);
			if (rc < 0) {
				return err_out("reading the transfer status", rc);
			}
			/* The host's REQUESTED names our transfer; anything about
			 * another one is a leftover. */
			if (status == SHCL_TX_REQUESTED && !have_id) {
				have_id = 1;
				id = TRANSFER_ID(ctx);
			} else if (!have_id || TRANSFER_ID(ctx) != id) {
				continue;
			}
			x->ctx = ctx;
		}
		switch (status) {
		case SHCL_TX_REQUESTED:
			rc = shcltx_reply_status(x->s, x->ctx, SHCL_TX_INITIALIZED, 0);
			break;
		case SHCL_TX_INITIALIZED:
			rc = shcltx_reply_status(x->s, x->ctx, SHCL_TX_STARTED, 0);
			break;
		case SHCL_TX_STARTED:
			return 0;
		case SHCL_TX_ERROR:
			vbf_print(VBF_ERR, "BOXCLIP: the host couldn't start the transfer (%s)\n",
			        shcl_strerror(trc));
			if (trc == VERR_FILE_NOT_FOUND || trc == VERR_PATH_NOT_FOUND) {
				/* VirtualBox 7.2 on Linux hosts garbles lists of more than
				 * one copied item (clipboard-x11.cpp). */
				vbf_print(VBF_ERR, "%s", "  VirtualBox 7.2 on Linux hosts can only send one copied item at a\n"
				      "  time.  Copy a single file, or put the files in one folder and\n"
				      "  copy that folder.\n");
			}
			return trc < 0 ? trc : VERR_GENERAL_FAILURE;
		case SHCL_TX_CANCELED:
		case SHCL_TX_KILLED:
		case SHCL_TX_UNINITIALIZED:
			vbf_print(VBF_ERR, "%s", "BOXCLIP: the host cancelled the transfer\n"
			      "  If you copied more than one item: VirtualBox 7.2 on Linux hosts\n"
			      "  can only send one at a time.  Copy a single file, or put the\n"
			      "  files in one folder and copy that folder.\n");
			return VERR_CANCELLED;
		}
		if (rc < 0) {
			return err_out("setting up the transfer", rc);
		}
	}
	vbf_print(VBF_ERR, "%s", "BOXCLIP: the host didn't start the transfer\n");
	return VERR_TIMEOUT;
}

/* Checks that the connection can do file transfers. */
static int can_transfer(shcl_t *s)
{
	if (s->legacy || !(s->host_features & SHCL_HF_TRANSFERS)) {
		vbf_print(VBF_ERR, "BOXCLIP: this VirtualBox can't transfer files (needs 7.1 or later)\n");
		return 0;
	}
	return 1;
}

int files_receive_on(shcl_t *s, const vbfiles_opts_t *o)
{
	static rx_t x;
	uint32_t formats, count = 0, i;
	int32_t rc;
	int result = FILES_OK;

	memset(&x, 0, sizeof(x));
	x.s = s;
	x.cp = o->cp;
	x.list_only = o->list_only;
	x.overwrite = o->overwrite;
	x.quiet = o->quiet;
	x.no_parent = o->no_parent;
	x.brk = o->brk;
	x.confirm = o->confirm;
	x.item = o->item;
	x.item_cp = o->item_cp ? o->item_cp : o->cp;

	if (!can_transfer(s)) {
		return FILES_ERROR;
	}
	x.blk = vbf_mem_alloc(NAME_MAX_UTF8 + SHCL_FSINFO_SIZE + PATH_MAX_UTF8 + DATA_CHUNK);
	if (!x.blk) {
		vbf_print(VBF_ERR, "BOXCLIP: not enough memory\n");
		return FILES_ERROR;
	}
	x.name_lin = x.blk;
	x.info_lin = x.name_lin + NAME_MAX_UTF8;
	x.path_lin = x.info_lin + SHCL_FSINFO_SIZE;
	x.data_lin = x.path_lin + PATH_MAX_UTF8;
	x.name = (char __far *)vbf_mem_ptr(x.blk, 0);
	x.info = (uint8_t __far *)vbf_mem_ptr(x.blk, NAME_MAX_UTF8);
	x.path = (char __far *)vbf_mem_ptr(x.blk, NAME_MAX_UTF8 + SHCL_FSINFO_SIZE);
	x.data = (uint8_t __far *)vbf_mem_ptr(x.blk, NAME_MAX_UTF8 + SHCL_FSINFO_SIZE + PATH_MAX_UTF8);
	x.path[0] = '\0';

	formats = (o->formats && *o->formats) ? *o->formats : wait_formats(&x);
	if (!(formats & SHCL_FMT_URI_LIST)) {
		vbf_print(VBF_ERR, "%s", "BOXCLIP: no files on the host clipboard.\n"
		      "  Copy files in the host's file manager first.  If you did, check that\n"
		      "  file transfers are on: Devices > Shared Clipboard > File Transfers,\n"
		      "  and with the VM off:\n"
		      "    VBoxManage modifyvm \"VM name\" --clipboard-file-transfers enabled\n");
		result = FILES_NONE;
		goto out;
	}

	rc = start_transfer(&x);
	if (rc < 0) {
		result = FILES_ERROR;
		goto out;
	}

	rc = shcltx_root_count(x.s, x.ctx, &count);
	if (rc < 0) {
		err_out("reading the file list", rc);
		result = FILES_ERROR;
		goto done;
	}
	for (i = 0; i < count; i++) {
		x.name[0] = '\0';
		rc = shcltx_root_entry(x.s, x.ctx, i, x.name_lin, NAME_MAX_UTF8, x.info_lin);
		if (rc < 0) {
			err_out("reading the file list", rc);
			result = FILES_ERROR;
			break;
		}
		x.name[NAME_MAX_UTF8 - 1] = '\0';
		x.path[0] = '\0';
		if (!do_item(&x, o->dest ? o->dest : "", 0)) {
			break;
		}
	}

done:
	shcltx_reply_status(x.s, x.ctx, halted(&x) ? SHCL_TX_CANCELED : SHCL_TX_COMPLETED, 0);
	if (halted(&x)) {
		vbf_print(VBF_ERR, "BOXCLIP: stopped\n");
		result = FILES_ERROR;
	} else if (x.list_only) {
		char sz[24];

		vbf_size(sz, x.bytes);
		vbf_print(VBF_OUT, "%lu file(s), %lu folder(s), %s\n", x.files, x.dirs, sz);
	} else if (!x.quiet) {
		char sz[24];

		vbf_size(sz, x.bytes);
		vbf_print(VBF_OUT, "%lu file(s) and %lu folder(s) saved, %s", x.files, x.dirs, sz);
		if (x.skipped) {
			vbf_print(VBF_OUT, ", %lu skipped", x.skipped);
		}
		if (x.failed) {
			vbf_print(VBF_OUT, ", %lu failed", x.failed);
		}
		print_rate(x.bytes, x.data_ticks);
		vbf_print(VBF_OUT, "\n");
	}
	if (x.failed && result == FILES_OK) {
		result = FILES_ERROR;
	}

out:
	if (o->formats) {
		*o->formats = x.formats_seen ? x.formats_seen : formats;
	}
	vbf_mem_free(x.blk);
	return result;
}

/* ======================================================= guest -> host */

#define MAX_ROOTS       32
#define MAX_OBJS        16
#define MAX_LISTS       4
#define ROOT_NAME_MAX   40              /* UTF-8 of an 8.3 name */

typedef struct {
	char dos[DOS_PATH_MAX + 14];        /* DOS path */
	char name[ROOT_NAME_MAX];           /* UTF-8 name the host sees */
	uint8_t is_dir;
	uint32_t size;
	unsigned date, time;
} root_t;

/* An open file as the host sees it.  The DOS file is only opened while a
 * chunk is read: VirtualBox's HTTP server opens the file for every request
 * that asks about it and closes it only after a download, so handles leak;
 * the oldest are reused when the table is full. */
typedef struct {
	uint32_t handle;                    /* 0 = free */
	uint32_t pos;
	uint32_t stamp;
	char dos[DOS_PATH_MAX + 14];
} obj_t;

typedef struct {
	int used;
	char pattern[DOS_PATH_MAX + 18];    /* "DIR\*.*" */
	struct find_t f;
	int started;
	uint32_t count;
} list_t;

struct vbf_tx {
	shcl_t *s;
	const uint16_t *cp;
	int quiet, verbose;

	root_t roots[MAX_ROOTS];
	unsigned nroots;
	obj_t objs[MAX_OBJS];
	uint32_t next_handle, stamp;
	int cache_fd;                       /* DOS file kept open between reads */
	uint32_t cache_handle;              /* ... for this host handle, 0 = none */
	list_t lists[MAX_LISTS];

	uint32_t blk, name_lin, info_lin, path_lin, filter_lin, data_lin;
	char __far *name;
	uint8_t __far *info;
	char __far *path;
	uint8_t __far *data;

	unsigned long files_sent;
	uint64_t bytes_sent;
	uint32_t first_read, last_read;     /* ticks of the first/last data read */
	unsigned long reads;
};
typedef struct vbf_tx tx_t;

/* A DOS name (code page) as UTF-8. */
static void dos_to_utf8(const uint16_t *cp, const char *in, char *out, size_t cb)
{
	size_t n = 0;

	for (; *in && n + 4 < cb; in++) {
		uint16_t u = cp_to_uni(cp, (uint8_t)*in);

		if (u < 0x80) {
			out[n++] = (char)u;
		} else if (u < 0x800) {
			out[n++] = (char)(0xC0 | (u >> 6));
			out[n++] = (char)(0x80 | (u & 0x3F));
		} else {
			out[n++] = (char)(0xE0 | (u >> 12));
			out[n++] = (char)(0x80 | ((u >> 6) & 0x3F));
			out[n++] = (char)(0x80 | (u & 0x3F));
		}
	}
	out[n] = '\0';
}

/* DOS date/time (local, taken as UTC) as nanoseconds since 1970. */
static int64_t dos_time_ns(unsigned date, unsigned time)
{
	static const unsigned short before[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
	int y = 1980 + (date >> 9), m = (date >> 5) & 15, d = date & 31;
	long days;

	if (m < 1 || m > 12 || d < 1) {
		return 0;
	}
	days = (long)(y - 1970) * 365 + (y - 1969) / 4 + before[m - 1] + d - 1;
	if (m > 2 && y % 4 == 0) {
		days++;
	}
	return ((int64_t)days * 86400L + (time >> 11) * 3600L + ((time >> 5) & 63) * 60L + (time & 31) * 2)
	       * 1000000000LL;
}

static void fill_info(tx_t *t, int is_dir, uint32_t size, unsigned date, unsigned time)
{
	int64_t ns = dos_time_ns(date, time);
	unsigned k;

	for (k = 0; k < SHCL_FSINFO_SIZE; k++) {
		t->info[k] = 0;
	}
	if (is_dir) {
		size = 0;
	}
	*(uint64_t __far *)(t->info + 0) = size;
	*(uint64_t __far *)(t->info + 8) = size;
	for (k = 16; k <= 40; k += 8) {     /* access, modification, change, birth */
		*(int64_t __far *)(t->info + k) = ns;
	}
	*(uint32_t __far *)(t->info + SHCL_FSINFO_MODE_OFF) =
	    is_dir ? (SHCL_FS_TYPE_DIR | 0755) : (SHCL_FS_TYPE_FILE | 0644);
}

/* Puts a near UTF-8 string into the name buffer; returns its size with NUL. */
static uint32_t set_name(tx_t *t, const char *s)
{
	uint32_t n = 0;

	while (s[n] && n < NAME_MAX_UTF8 - 1) {
		t->name[n] = s[n];
		n++;
	}
	t->name[n] = '\0';
	return n + 1;
}

/* Maps a transfer path ("NAME/SUB/FILE.TXT", in path buffer) to a DOS path.
 * Returns 0, or a VERR_ status. */
static int32_t map_path(tx_t *t, char *dos)
{
	char comp[NAME_MAX_UTF8];
	const char __far *p = t->path;
	unsigned i, n;
	int first = 1;

	dos[0] = '\0';
	while (*p) {
		n = 0;
		while (*p && *p != '/' && *p != '\\') {
			if (n < sizeof(comp) - 1) {
				comp[n++] = *p;
			}
			p++;
		}
		comp[n] = '\0';
		if (*p) {
			p++;
		}
		if (!n) {
			continue;
		}
		if (!strcmp(comp, ".") || !strcmp(comp, "..")) {
			return VERR_ACCESS_DENIED;
		}
		if (first) {
			for (i = 0; i < t->nroots && strcmp(t->roots[i].name, comp); i++) {
			}
			if (i == t->nroots) {
				return VERR_PATH_NOT_FOUND;
			}
			strcpy(dos, t->roots[i].dos);
			first = 0;
		} else {
			/* Back to the code page; these names came from DOS. */
			char part[13];
			const char __far *q = (const char __far *)comp;
			unsigned m = 0;

			while (*q && m < 12) {
				uint16_t u = utf8_next(&q);
				uint8_t b = uni_to_cp(t->cp, u);

				if (cp_to_uni(t->cp, b) != u || b < 0x20) {
					return VERR_PATH_NOT_FOUND;
				}
				part[m++] = (char)b;
			}
			part[m] = '\0';
			if (*q || strlen(dos) + m + 2 > DOS_PATH_MAX) {
				return VERR_PATH_NOT_FOUND;
			}
			strcat(dos, "\\");
			strcat(dos, part);
		}
	}
	return first ? VERR_PATH_NOT_FOUND : 0;
}

static int is_dot(const char *n)
{
	return !strcmp(n, ".") || !strcmp(n, "..");
}

#define FIND_ATTRS (_A_NORMAL | _A_RDONLY | _A_HIDDEN | _A_SYSTEM | _A_SUBDIR | _A_ARCH)

/* Adds the files named by one argument (wildcards allowed). */
static int add_roots(tx_t *t, const char *arg)
{
	struct find_t f;
	char dir[DOS_PATH_MAX + 1];
	const char *slash = 0, *c;
	unsigned found = 0;

	for (c = arg; *c; c++) {
		if (*c == '\\' || *c == '/' || *c == ':') {
			slash = c;
		}
	}
	if (slash && (size_t)(slash - arg + 1) > DOS_PATH_MAX) {
		return -1;
	}
	if (slash) {
		memcpy(dir, arg, (size_t)(slash - arg + 1));
		dir[slash - arg + 1] = '\0';
	} else {
		dir[0] = '\0';
	}
	if (_dos_findfirst(arg, FIND_ATTRS, &f) != 0) {
		vbf_print(VBF_ERR, "BOXCLIP: %s not found\n", arg);
		return -1;
	}
	do {
		root_t *r;
		unsigned k;

		if (is_dot(f.name)) {
			continue;
		}
		if (t->nroots == MAX_ROOTS) {
			vbf_print(VBF_ERR, "BOXCLIP: more than %u items; the rest are left out\n", MAX_ROOTS);
			break;
		}
		r = &t->roots[t->nroots];
		dos_to_utf8(t->cp, f.name, r->name, sizeof(r->name));
		for (k = 0; k < t->nroots && strcmp(t->roots[k].name, r->name); k++) {
		}
		if (k < t->nroots) {
			continue;                   /* same name twice */
		}
		if (strlen(dir) + strlen(f.name) > DOS_PATH_MAX) {
			continue;
		}
		sprintf(r->dos, "%s%s", dir, f.name);
		r->is_dir = (f.attrib & _A_SUBDIR) != 0;
		r->size = f.size;
		r->date = f.wr_date;
		r->time = f.wr_time;
		t->nroots++;
		found++;
	} while (_dos_findnext(&f) == 0);
	return found ? 0 : -1;
}

static void cache_close(tx_t *t)
{
	if (t->cache_handle) {
		_dos_close(t->cache_fd);
		t->cache_handle = 0;
	}
}

static void close_all(tx_t *t)
{
	unsigned k;

	for (k = 0; k < MAX_OBJS; k++) {
		t->objs[k].handle = 0;
	}
	cache_close(t);
	for (k = 0; k < MAX_LISTS; k++) {
		t->lists[k].used = 0;
	}
}

/* INT 21h AH=42h: moves to an absolute position. */
static int dos_seek(int fd, uint32_t pos)
{
	union REGS r;

	r.x.ax = 0x4200;
	r.x.bx = (unsigned)fd;
	r.x.cx = (unsigned)(pos >> 16);
	r.x.dx = (unsigned)(pos & 0xFFFF);
	intdos(&r, &r);
	return r.x.cflag ? -1 : 0;
}

static obj_t *find_obj(tx_t *t, uint64_t h)
{
	unsigned k;

	for (k = 0; h && k < MAX_OBJS; k++) {
		if (t->objs[k].handle == (uint32_t)h) {
			return &t->objs[k];
		}
	}
	return 0;
}

/* A free slot, or the least recently used one. */
static obj_t *new_obj(tx_t *t)
{
	obj_t *o = &t->objs[0];
	unsigned k;

	for (k = 0; k < MAX_OBJS; k++) {
		if (!t->objs[k].handle) {
			return &t->objs[k];
		}
		if (t->objs[k].stamp < o->stamp) {
			o = &t->objs[k];
		}
	}
	if (t->cache_handle == o->handle) {
		cache_close(t);
	}
	return o;
}

/* Next entry of a folder listing (skipping . and ..); 0 when none left. */
static int list_next(list_t *l)
{
	int rc;

	do {
		if (!l->started) {
			rc = _dos_findfirst(l->pattern, FIND_ATTRS, &l->f);
			l->started = 1;
		} else {
			rc = _dos_findnext(&l->f);
		}
		if (rc != 0) {
			return 0;
		}
	} while (is_dot(l->f.name));
	return 1;
}

static int serve_msg2(tx_t *t, uint32_t msg);

static const char *msg_name(uint32_t msg)
{
	switch (msg) {
	case SHCL_MSG_QUIT: return "quit";
	case SHCL_MSG_FORMATS_REPORT: return "formats report";
	case SHCL_MSG_READ_DATA_CID: return "read data";
	case SHCL_MSG_TRANSFER_STATUS: return "transfer status";
	case SHCL_MSG_ROOT_LIST_HDR_READ: return "root list header";
	case SHCL_MSG_ROOT_LIST_ENTRY_READ: return "root list entry";
	case SHCL_MSG_LIST_OPEN: return "folder open";
	case SHCL_MSG_LIST_CLOSE: return "folder close";
	case SHCL_MSG_LIST_HDR_READ: return "folder header";
	case SHCL_MSG_LIST_ENTRY_READ: return "folder entry";
	case SHCL_MSG_OBJ_OPEN: return "file open";
	case SHCL_MSG_OBJ_CLOSE: return "file close";
	case SHCL_MSG_OBJ_READ: return "file read";
	case SHCL_MSG_TRANSFER_CANCEL: return "transfer cancel";
	case SHCL_MSG_TRANSFER_ERROR: return "transfer error";
	}
	return "?";
}

/* /V: what the host asked and how we answered. */
static void trace(tx_t *t, const char *what, int32_t rc)
{
	if (t->verbose) {
		vbf_print(VBF_OUT, "    %s: %ld\n", what, (long)rc);
	}
}

int files_serve(tx_t *t, uint32_t msg, uint32_t cparms)
{
	if (t->verbose) {
		vbf_print(VBF_OUT, "host: %s (%lu, %lu parms)\n", msg_name(msg), (unsigned long)msg, (unsigned long)cparms);
	}
	return serve_msg2(t, msg);
}

/* Handles one transfer message: 0, or VBF_OTHER if it isn't one. */
static int serve_msg2(tx_t *t, uint32_t msg)
{
	uint64_t ctx = 0, h = 0;
	int32_t rc;
	char dos[DOS_PATH_MAX + 14];
	unsigned k;

	switch (msg) {
	case SHCL_MSG_READ_DATA_CID: {
		uint32_t fmt = 0, n = 0;

		if (shcl_get_read_data(t->s, &fmt) < 0) {
			return 0;
		}
		if (fmt & SHCL_FMT_URI_LIST) {
			/* The host wants the list itself first; any non-empty text
			 * does.  Names, one per line. */
			char __far *d = (char __far *)t->data;

			for (k = 0; k < t->nroots; k++) {
				const char *s = t->roots[k].name;

				while (*s && n < DATA_CHUNK - 4) {
					d[n++] = *s++;
				}
				d[n++] = '\r';
				d[n++] = '\n';
			}
			d[n++] = '\0';
			trace(t, "sent the list", shcl_write(t->s, SHCL_FMT_URI_LIST, t->data_lin, n));
		} else {
			trace(t, "no data in that format", shcl_write(t->s, fmt, 0, 0));
		}
		return 0;
	}

	case SHCL_MSG_TRANSFER_STATUS: {
		uint32_t dir, status;
		int32_t trc;

		rc = shcltx_get_status(t->s, &ctx, &dir, &status, &trc);
		if (t->verbose) {
			vbf_print(VBF_OUT, "    status %lu, direction %lu, result %ld, context %08lx%08lx: %ld\n",
			       (unsigned long)status, (unsigned long)dir, (long)trc,
			       (unsigned long)(ctx >> 32), (unsigned long)ctx, (long)rc);
		}
		if (rc < 0) {
			return 0;
		}
		switch (status) {
		case SHCL_TX_INITIALIZED:
			close_all(t);
			trace(t, "replied initialized", shcltx_reply_status(t->s, ctx, SHCL_TX_INITIALIZED, 0));
			break;
		case SHCL_TX_STARTED:
			trace(t, "replied started", shcltx_reply_status(t->s, ctx, SHCL_TX_STARTED, 0));
			break;
		case SHCL_TX_ERROR:
			if (!t->quiet) {
				vbf_print(VBF_OUT, "The host reported an error: %s\n", shcl_strerror(trc));
			}
			close_all(t);
			break;
		default:                        /* completed, cancelled ... */
			close_all(t);
			break;
		}
		return 0;
	}

	case SHCL_MSG_ROOT_LIST_HDR_READ:
		rc = shcltx_get_root_hdr_req(t->s, &ctx);
		trace(t, "got request", rc);
		if (rc >= 0) {
			trace(t, "sent count", shcltx_root_count_write(t->s, ctx, t->nroots));
		}
		return 0;

	case SHCL_MSG_ROOT_LIST_ENTRY_READ: {
		uint32_t idx;
		root_t *r;

		rc = shcltx_get_root_entry_req(t->s, &ctx, &idx);
		trace(t, "got request", rc);
		if (rc < 0) {
			return 0;
		}
		if (idx >= t->nroots) {
			idx = 0;                    /* shouldn't happen */
		}
		r = &t->roots[idx];
		fill_info(t, r->is_dir, r->size, r->date, r->time);
		trace(t, r->name, shcltx_root_entry_write(t->s, ctx, idx, t->name_lin, set_name(t, r->name), t->info_lin));
		return 0;
	}

	case SHCL_MSG_LIST_OPEN:
		t->path[0] = '\0';
		if (shcltx_get_list_open(t->s, &ctx, t->path_lin, PATH_MAX_UTF8, t->filter_lin, 256) < 0) {
			return 0;
		}
		t->path[PATH_MAX_UTF8 - 1] = '\0';
		rc = map_path(t, dos);
		for (k = 0; k < MAX_LISTS && t->lists[k].used; k++) {
		}
		if (rc >= 0 && k == MAX_LISTS) {
			rc = VERR_RESOURCE_BUSY;
		}
		if (rc >= 0) {
			list_t *l = &t->lists[k];

			sprintf(l->pattern, "%s\\*.*", dos);
			l->used = 1;
			l->started = 0;
			l->count = 0;
			while (list_next(l)) {
				l->count++;
			}
			l->started = 0;
			h = k + 1;
		}
		trace(t, "folder open result", rc);
		trace(t, "replied", shcltx_reply_handle(t->s, ctx, SHCL_REPLY_LIST_OPEN, rc, h));
		return 0;

	case SHCL_MSG_LIST_HDR_READ:
		if (shcltx_get_handle_req(t->s, msg, &ctx, &h) >= 0) {
			uint32_t count = (h >= 1 && h <= MAX_LISTS && t->lists[h - 1].used) ? t->lists[h - 1].count : 0;

			shcltx_list_hdr_write(t->s, ctx, h, count, 0);
		}
		return 0;

	case SHCL_MSG_LIST_ENTRY_READ:
		if (shcltx_get_handle_req(t->s, msg, &ctx, &h) >= 0) {
			list_t *l = (h >= 1 && h <= MAX_LISTS && t->lists[h - 1].used) ? &t->lists[h - 1] : 0;
			char un[ROOT_NAME_MAX];

			if (l && list_next(l)) {
				dos_to_utf8(t->cp, l->f.name, un, sizeof(un));
				fill_info(t, (l->f.attrib & _A_SUBDIR) != 0, l->f.size, l->f.wr_date, l->f.wr_time);
				shcltx_list_entry_write(t->s, ctx, h, t->name_lin, set_name(t, un), t->info_lin);
			} else {
				shcltx_reply_status(t->s, ctx, SHCL_TX_ERROR, VERR_NO_MORE_FILES);
			}
		}
		return 0;

	case SHCL_MSG_LIST_CLOSE:
		if (shcltx_get_handle_req(t->s, msg, &ctx, &h) >= 0) {
			if (h >= 1 && h <= MAX_LISTS) {
				t->lists[h - 1].used = 0;
			}
			shcltx_reply_handle(t->s, ctx, SHCL_REPLY_LIST_CLOSE, 0, h);
		}
		return 0;

	case SHCL_MSG_OBJ_OPEN:
		t->path[0] = '\0';
		if (shcltx_get_obj_open(t->s, &ctx, t->path_lin, PATH_MAX_UTF8) < 0) {
			return 0;
		}
		t->path[PATH_MAX_UTF8 - 1] = '\0';
		rc = map_path(t, dos);
		if (rc >= 0) {
			struct find_t f;

			if (_dos_findfirst(dos, _A_NORMAL | _A_RDONLY | _A_HIDDEN | _A_SYSTEM | _A_ARCH, &f) != 0) {
				rc = VERR_FILE_NOT_FOUND;
			} else {
				obj_t *o = new_obj(t);

				o->handle = ++t->next_handle;
				o->pos = 0;
				o->stamp = ++t->stamp;
				strcpy(o->dos, dos);
				h = o->handle;
			}
		}
		trace(t, "file open result", rc);
		trace(t, "replied", shcltx_reply_handle(t->s, ctx, SHCL_REPLY_OBJ_OPEN, rc, h));
		return 0;

	case SHCL_MSG_OBJ_READ: {
		uint32_t cb = 0;
		unsigned got = 0;

		if (shcltx_get_obj_read(t->s, &ctx, &h, &cb) < 0) {
			return 0;
		}
		if (cb > DATA_CHUNK) {
			cb = DATA_CHUNK;
		}
		{
			obj_t *o = find_obj(t, h);

			if (o && cb) {
				/* Reading on where the last read of the same file ended:
				 * the file is still open.  Otherwise (re)open and seek. */
				if (t->cache_handle != o->handle) {
					int fd;

					cache_close(t);
					if (_dos_open(o->dos, O_RDONLY, &fd) == 0) {
						if (dos_seek(fd, o->pos) == 0) {
							t->cache_fd = fd;
							t->cache_handle = o->handle;
						} else {
							_dos_close(fd);
						}
					}
				}
				if (t->cache_handle == o->handle) {
					if (o->pos == 0 && !t->quiet) {
						vbf_print(VBF_OUT, "  sending %s\n", o->dos);
						t->files_sent++;
					}
					if (_dos_read(t->cache_fd, t->data, (unsigned)cb, &got) != 0) {
						got = 0;
						cache_close(t);
					}
					o->pos += got;
					o->stamp = ++t->stamp;
				}
			}
		}
		t->bytes_sent += got;
		rc = shcltx_obj_write(t->s, ctx, h, t->data_lin, got);
		if (!t->reads++) {
			t->first_read = ticks();
		}
		t->last_read = ticks();
		if (t->verbose) {
			vbf_print(VBF_OUT, "    asked %lu, sent %u: %ld\n", (unsigned long)cb, got, (long)rc);
		}
		return 0;
	}

	case SHCL_MSG_OBJ_CLOSE:
		if (shcltx_get_handle_req(t->s, msg, &ctx, &h) >= 0) {
			obj_t *o = find_obj(t, h);

			if (o) {
				if (t->cache_handle == o->handle) {
					cache_close(t);
				}
				o->handle = 0;
			}
			shcltx_reply_handle(t->s, ctx, SHCL_REPLY_OBJ_CLOSE, 0, h);
		}
		return 0;

	default:
		return VBF_OTHER;               /* not consumed: the caller's */
	}
}

tx_t *files_offer(shcl_t *s, const vbfiles_opts_t *o, int argc, const char *const *argv)
{
	tx_t *t;
	int32_t rc;
	int i;

	if (!can_transfer(s)) {
		return 0;
	}
	t = (tx_t *)calloc(1, sizeof(*t));
	if (!t) {
		vbf_print(VBF_ERR, "BOXCLIP: not enough memory\n");
		return 0;
	}
	t->s = s;
	t->cp = o->cp;
	t->quiet = o->quiet;
	t->verbose = o->verbose;
	for (i = 0; i < argc; i++) {
		if (add_roots(t, argv[i]) < 0) {
			free(t);
			return 0;
		}
	}
	if (!t->nroots) {
		vbf_print(VBF_ERR, "BOXCLIP: nothing to send\n");
		free(t);
		return 0;
	}

	t->blk = vbf_mem_alloc(NAME_MAX_UTF8 + SHCL_FSINFO_SIZE + PATH_MAX_UTF8 + 256 + DATA_CHUNK);
	if (!t->blk) {
		vbf_print(VBF_ERR, "BOXCLIP: not enough memory\n");
		free(t);
		return 0;
	}
	t->name_lin = t->blk;
	t->info_lin = t->name_lin + NAME_MAX_UTF8;
	t->path_lin = t->info_lin + SHCL_FSINFO_SIZE;
	t->filter_lin = t->path_lin + PATH_MAX_UTF8;
	t->data_lin = t->filter_lin + 256;
	t->name = (char __far *)vbf_mem_ptr(t->blk, 0);
	t->info = (uint8_t __far *)vbf_mem_ptr(t->blk, NAME_MAX_UTF8);
	t->path = (char __far *)vbf_mem_ptr(t->blk, NAME_MAX_UTF8 + SHCL_FSINFO_SIZE);
	t->data = (uint8_t __far *)vbf_mem_ptr(t->blk, NAME_MAX_UTF8 + SHCL_FSINFO_SIZE + PATH_MAX_UTF8 + 256);

	rc = shcl_report_formats(s, SHCL_FMT_URI_LIST);
	if (t->verbose) {
		vbf_print(VBF_OUT, "offered files to the host: %ld (host features %08lx)\n", (long)rc,
		          (unsigned long)s->host_features);
	}
	if (rc < 0) {
		err_out("offering the files", rc);
		files_offer_end(t, 0);
		return 0;
	}
	return t;
}

unsigned files_offer_count(const tx_t *t)
{
	return t->nroots;
}

void files_offer_end(tx_t *t, int report)
{
	close_all(t);
	if (report && !t->quiet) {
		char sz[24];

		vbf_size(sz, t->bytes_sent);
		vbf_print(VBF_OUT, "%lu file(s) sent, %s", t->files_sent, sz);
		print_rate(t->bytes_sent, t->last_read - t->first_read);
		vbf_print(VBF_OUT, "\n");
		if (t->verbose) {
			vbf_print(VBF_OUT, "%lu data requests from the host\n", t->reads);
		}
	}
	vbf_mem_free(t->blk);
	free(t);
}

/* ============================================================ DOS part */

#ifndef BOXCLIP_WIN

static int key_hit(volatile int *brk)
{
	if (brk && *brk) {
		return 1;
	}
	if (_bios_keybrd(_KEYBRD_READY)) {
		_bios_keybrd(_KEYBRD_READ);     /* eat the key */
		return 1;
	}
	return 0;
}

static int32_t files_connect(shcl_t *s)
{
	int32_t rc = shcl_open_ex(s, SHCL_GF_CONTEXT_ID | SHCL_GF_TRANSFERS);

	if (rc < 0) {
		err_out("connecting", rc);
	}
	return rc;
}

int files_receive(const vbfiles_opts_t *o)
{
	shcl_t s;
	int result;

	if (files_connect(&s) < 0) {
		return FILES_ERROR;
	}
	result = files_receive_on(&s, o);
	shcl_close(&s);
	return result;
}

int files_send(const vbfiles_opts_t *o, int argc, char **argv)
{
	shcl_t s;
	tx_t *t;
	uint32_t start, last, msg, cparms;
	unsigned k;

	if (files_connect(&s) < 0) {
		return FILES_ERROR;
	}
	/* Drop what the host queued on connect (its own clipboard report). */
	for (k = 0; k < 16 && shcl_peek(&s, &msg, &cparms) >= 0; k++) {
		if (msg == SHCL_MSG_FORMATS_REPORT) {
			uint32_t f;

			shcl_get_formats(&s, &f);
		} else {
			shcl_skip(&s, msg, cparms);
		}
	}

	t = files_offer(&s, o, argc, (const char *const *)argv);
	if (!t) {
		shcl_close(&s);
		return FILES_ERROR;
	}
	if (!o->quiet) {
		vbf_print(VBF_OUT, "%u item(s) on the host clipboard.  Paste them in the host's file\n"
		          "manager, then press a key here when it has finished.\n", files_offer_count(t));
	}

	start = last = ticks();
	while (!key_hit(o->brk)) {
		if (shcl_peek(&s, &msg, &cparms) < 0) {
			/* Requests come back to back while the host is copying:
			 * only yield the CPU once it has been quiet for a while. */
			if (ticks() - last > 9) {
				vbox_idle();
			}
			continue;
		}
		last = ticks();
		if (files_serve(t, msg, cparms) != VBF_OTHER) {
			continue;
		}
		if (msg == SHCL_MSG_FORMATS_REPORT) {
			uint32_t f = 0;

			shcl_get_formats(&s, &f);
			/* Right after our offer the host may echo it back. */
			if (f && ticks() - start >= 18) {
				if (!o->quiet) {
					vbf_print(VBF_OUT, "Something else was copied on the host.\n");
				}
				break;
			}
		} else if (msg == SHCL_MSG_QUIT) {
			break;
		} else {
			shcl_skip(&s, msg, cparms);
		}
	}
	files_offer_end(t, 1);
	shcl_close(&s);
	return FILES_OK;
}

/* --- platform hooks --- */

/* Test builds for shells without 2> (e.g. DOSBox): messages to stdout. */
void vbf_print(int kind, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
#ifdef BOXCLIP_MSG_STDOUT
	(void)kind;
	vfprintf(stdout, fmt, ap);
#else
	vfprintf(kind == VBF_ERR ? stderr : stdout, fmt, ap);
#endif
	va_end(ap);
}

void vbf_poll(void)
{
}

uint32_t vbf_mem_alloc(uint32_t cb)
{
	return dos_alloc(cb);
}

void __far *vbf_mem_ptr(uint32_t blk, uint32_t off)
{
	return lin_ptr(blk + off);
}

void vbf_mem_free(uint32_t blk)
{
	if (blk) {
		dos_free(blk);
	}
}

#endif /* !BOXCLIP_WIN */
