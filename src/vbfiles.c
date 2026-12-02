/*
 * VBCLIP - receive files from the host clipboard (DOS)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * VBCLIP /F saves the files and folders copied on the host into the current
 * directory; VBCLIP /F /L only lists them.  Long or non-DOS names get a DOS
 * 8.3 name (LONGFI~1.TXT style); the host's modification times are kept.
 */

#include <stdio.h>
#include <string.h>
#include <dos.h>
#include <direct.h>
#include <fcntl.h>
#include <i86.h>

#include "shcltx.h"
#include "xlat.h"
#include "dosmem.h"
#include "vbfiles.h"

/* Test builds for shells without 2> (e.g. DOSBox): send messages to stdout. */
#ifdef VBCLIP_MSG_STDOUT
#undef stderr
#define stderr stdout
#endif

#define NAME_MAX_UTF8   512             /* host names, UTF-8 */
#define PATH_MAX_UTF8   1024            /* transfer-relative path */
#define DOS_PATH_MAX    80
#define MAX_DEPTH       12
#define DATA_CHUNK      16384U

#define TICKS_WAIT      91              /* 5 s for the host to set up */

typedef struct {
	shcl_t s;
	uint64_t ctx;
	const uint16_t *cp;
	int list_only, overwrite, quiet;
	volatile int *brk;

	/* Buffers in one DOS block, by linear address. */
	uint32_t blk, name_lin, info_lin, path_lin, data_lin;
	char __far *name;
	uint8_t __far *info;
	char __far *path;                   /* current transfer-relative path */

	unsigned long files, dirs, skipped, failed;
	uint64_t bytes;
} rx_t;

static uint32_t ticks(void)
{
	return *(volatile uint32_t __far *)MK_FP(0x40, 0x6C);
}

static int32_t err_out(const char *what, int32_t rc)
{
	if (rc == VERR_ACCESS_DENIED) {
		fprintf(stderr, "VBCLIP: %s: file transfers are switched off.\n"
		        "  Enable them with the VM off:\n"
		        "    VBoxManage modifyvm \"VM name\" --clipboard-file-transfers enabled\n"
		        "  and in the VM window: Devices > Shared Clipboard > File Transfers.\n", what);
	} else {
		fprintf(stderr, "VBCLIP: %s: %s\n", what, shcl_strerror(rc));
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
static void print_host(FILE *f, const uint16_t *cp, const char __far *s)
{
	while (*s) {
		uint16_t u = utf8_next(&s);

		fputc(u < 0x20 ? '?' : uni_to_cp(cp, u), f);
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
		fputs("  ", stdout);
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
	uint32_t got;

	rc = shcltx_obj_open(&x->s, x->ctx, x->path_lin, (uint32_t)far_strlen(x->path) + 1, &h);
	if (rc < 0) {
		fprintf(stderr, "VBCLIP: can't open on host: %s\n", shcl_strerror(rc));
		return 0;
	}
	if (_dos_creat(dospath, _A_NORMAL, &fd) != 0) {
		fprintf(stderr, "VBCLIP: can't create %s\n", dospath);
		shcltx_obj_close(&x->s, x->ctx, h);
		return 0;
	}
	for (;;) {
		if (x->brk && *x->brk) {
			ok = 0;
			break;
		}
		rc = shcltx_obj_read(&x->s, x->ctx, h, x->data_lin, DATA_CHUNK, &got);
		if (rc < 0) {
			fprintf(stderr, "VBCLIP: reading from host: %s\n", shcl_strerror(rc));
			ok = 0;
			break;
		}
		if (!got) {
			break;
		}
		if (_dos_write(fd, lin_ptr(x->data_lin), (unsigned)got, &written) != 0 || written != got) {
			fprintf(stderr, "VBCLIP: writing %s failed (disk full?)\n", dospath);
			ok = 0;
			break;
		}
		x->bytes += got;
	}
	if (ok) {
		set_time(fd, info);
	}
	_dos_close(fd);
	shcltx_obj_close(&x->s, x->ctx, h);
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

	if (x->brk && *x->brk) {
		return 0;
	}
	for (k = 0; k < SHCL_FSINFO_SIZE; k++) {
		info[k] = x->info[k];
	}
	is_dir = info_is_dir(info);

	/* Extend the transfer path with this name. */
	if (plen + nlen + 2 > PATH_MAX_UTF8) {
		fputs("VBCLIP: path too long, skipped: ", stderr);
		print_host(stderr, x->cp, x->name);
		fputc('\n', stderr);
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
		fputs("VBCLIP: no DOS name for ", stderr);
		print_host(stderr, x->cp, x->name);
		fputs(", skipped\n", stderr);
		x->skipped++;
		x->path[plen] = '\0';
		return 1;
	}
	sprintf(dospath, "%s%s", dosdir, shortn);

	if (!x->quiet || x->list_only) {
		indent(depth);
		if (x->list_only) {
			print_host(stdout, x->cp, x->name);
			if (is_dir) {
				fputs("\\", stdout);
			} else {
				printf("  (%lu bytes)", (unsigned long)info_size(info));
			}
			if (!fit) {
				printf("  -> %s", shortn);
			}
		} else {
			print_host(stdout, x->cp, x->name);
			if (!fit) {
				printf(" -> %s", shortn);
			}
			if (is_dir) {
				fputs("\\", stdout);
			}
		}
		putchar('\n');
	}

	if (is_dir) {
		uint64_t h;
		uint32_t count = 0, i;
		int32_t rc;
		char sub[DOS_PATH_MAX + 14];

		x->dirs++;
		if (depth >= MAX_DEPTH) {
			fputs("VBCLIP: folders nested too deep, skipped\n", stderr);
			x->skipped++;
			x->path[plen] = '\0';
			return 1;
		}
		if (!x->list_only && !exists(dospath) && mkdir(dospath) != 0) {
			fprintf(stderr, "VBCLIP: can't create folder %s\n", dospath);
			x->failed++;
			x->path[plen] = '\0';
			return 1;
		}
		sprintf(sub, "%s\\", dospath);
		rc = shcltx_list_open(&x->s, x->ctx, x->path_lin, (uint32_t)far_strlen(x->path) + 1, &h);
		if (rc < 0) {
			err_out("listing a host folder", rc);
			x->failed++;
			x->path[plen] = '\0';
			return 1;
		}
		shcltx_list_count(&x->s, x->ctx, h, &count);
		for (i = 0; i < count; i++) {
			x->name[0] = '\0';
			rc = shcltx_list_entry(&x->s, x->ctx, h, x->name_lin, NAME_MAX_UTF8, x->info_lin);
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
		shcltx_list_close(&x->s, x->ctx, h);
	} else if (!x->list_only) {
		if (fit && exists(dospath) && !x->overwrite) {
			fprintf(stderr, "VBCLIP: %s exists, skipped (/O overwrites)\n", dospath);
			x->skipped++;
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
	return !(x->brk && *x->brk);
}

/* Waits for the host's format report; returns the formats, or 0. */
static uint32_t wait_formats(rx_t *x)
{
	uint32_t start = ticks(), msg, cparms, formats = 0;

	while (ticks() - start < 27) {
		if (shcl_peek(&x->s, &msg, &cparms) < 0) {
			vbox_idle();
			continue;
		}
		if (msg == SHCL_MSG_FORMATS_REPORT) {
			if (shcl_get_formats(&x->s, &formats) >= 0 && formats) {
				return formats;         /* empty ones are placeholders */
			}
		} else {
			shcl_skip(&x->s, msg, cparms);
		}
	}
	return formats;
}

/* Agrees on a host -> guest transfer.  Returns 0 when it has started. */
static int32_t start_transfer(rx_t *x)
{
	uint32_t start, msg, cparms, dir, status;
	int32_t rc, trc;

	rc = shcltx_reply_status(&x->s, 0, SHCL_TX_REQUESTED, 0);
	if (rc < 0) {
		return err_out("asking the host for its files", rc);
	}
	start = ticks();
	while (ticks() - start < TICKS_WAIT) {
		if (x->brk && *x->brk) {
			return VERR_CANCELLED;
		}
		if (shcl_peek(&x->s, &msg, &cparms) < 0) {
			vbox_idle();
			continue;
		}
		if (msg != SHCL_MSG_TRANSFER_STATUS) {
			if (msg == SHCL_MSG_FORMATS_REPORT) {
				uint32_t f;

				shcl_get_formats(&x->s, &f);
			} else {
				shcl_skip(&x->s, msg, cparms);
			}
			continue;
		}
		rc = shcltx_get_status(&x->s, &x->ctx, &dir, &status, &trc);
		if (rc < 0) {
			return err_out("reading the transfer status", rc);
		}
		switch (status) {
		case SHCL_TX_REQUESTED:
			rc = shcltx_reply_status(&x->s, x->ctx, SHCL_TX_INITIALIZED, 0);
			break;
		case SHCL_TX_INITIALIZED:
			rc = shcltx_reply_status(&x->s, x->ctx, SHCL_TX_STARTED, 0);
			break;
		case SHCL_TX_STARTED:
			return 0;
		case SHCL_TX_ERROR:
			fprintf(stderr, "VBCLIP: the host couldn't start the transfer (%s)\n",
			        shcl_strerror(trc));
			if (trc == VERR_FILE_NOT_FOUND || trc == VERR_PATH_NOT_FOUND) {
				/* VirtualBox 7.2 on Linux hosts garbles lists of more than
				 * one copied item (clipboard-x11.cpp). */
				fputs("  VirtualBox on Linux hosts can only send one copied item at a\n"
				      "  time.  Copy a single file, or put the files in one folder and\n"
				      "  copy that folder.\n", stderr);
			}
			return trc < 0 ? trc : VERR_GENERAL_FAILURE;
		case SHCL_TX_CANCELED:
		case SHCL_TX_KILLED:
		case SHCL_TX_UNINITIALIZED:
			fputs("VBCLIP: the host cancelled the transfer\n", stderr);
			return VERR_CANCELLED;
		}
		if (rc < 0) {
			return err_out("setting up the transfer", rc);
		}
	}
	fputs("VBCLIP: the host didn't start the transfer\n", stderr);
	return VERR_TIMEOUT;
}

int files_receive(const vbfiles_opts_t *o)
{
	static rx_t x;
	uint32_t formats, count = 0, i;
	int32_t rc;
	int result = FILES_OK;

	memset(&x, 0, sizeof(x));
	x.cp = o->cp;
	x.list_only = o->list_only;
	x.overwrite = o->overwrite;
	x.quiet = o->quiet;
	x.brk = o->brk;

	x.blk = dos_alloc(NAME_MAX_UTF8 + SHCL_FSINFO_SIZE + PATH_MAX_UTF8 + DATA_CHUNK);
	if (!x.blk) {
		fputs("VBCLIP: not enough memory\n", stderr);
		return FILES_ERROR;
	}
	x.name_lin = x.blk;
	x.info_lin = x.name_lin + NAME_MAX_UTF8;
	x.path_lin = x.info_lin + SHCL_FSINFO_SIZE;
	x.data_lin = x.path_lin + PATH_MAX_UTF8;
	x.name = (char __far *)lin_ptr(x.name_lin);
	x.info = (uint8_t __far *)lin_ptr(x.info_lin);
	x.path = (char __far *)lin_ptr(x.path_lin);
	x.path[0] = '\0';

	rc = shcl_open_ex(&x.s, SHCL_GF_CONTEXT_ID | SHCL_GF_TRANSFERS);
	if (rc < 0) {
		err_out("connecting", rc);
		dos_free(x.blk);
		return FILES_ERROR;
	}
	if (x.s.legacy || !(x.s.host_features & SHCL_HF_TRANSFERS)) {
		fputs("VBCLIP: this VirtualBox can't transfer files (needs 7.1 or later)\n", stderr);
		result = FILES_ERROR;
		goto out;
	}

	formats = wait_formats(&x);
	if (!(formats & SHCL_FMT_URI_LIST)) {
		fputs("VBCLIP: no files on the host clipboard.\n"
		      "  Copy files in the host's file manager first.  If you did, check that\n"
		      "  file transfers are on: Devices > Shared Clipboard > File Transfers,\n"
		      "  and with the VM off:\n"
		      "    VBoxManage modifyvm \"VM name\" --clipboard-file-transfers enabled\n",
		      stderr);
		result = FILES_NONE;
		goto out;
	}

	rc = start_transfer(&x);
	if (rc < 0) {
		result = FILES_ERROR;
		goto out;
	}

	rc = shcltx_root_count(&x.s, x.ctx, &count);
	if (rc < 0) {
		err_out("reading the file list", rc);
		result = FILES_ERROR;
		goto done;
	}
	for (i = 0; i < count; i++) {
		x.name[0] = '\0';
		rc = shcltx_root_entry(&x.s, x.ctx, i, x.name_lin, NAME_MAX_UTF8, x.info_lin);
		if (rc < 0) {
			err_out("reading the file list", rc);
			result = FILES_ERROR;
			break;
		}
		x.name[NAME_MAX_UTF8 - 1] = '\0';
		x.path[0] = '\0';
		if (!do_item(&x, "", 0)) {
			break;
		}
	}

done:
	shcltx_reply_status(&x.s, x.ctx, (x.brk && *x.brk) ? SHCL_TX_CANCELED : SHCL_TX_COMPLETED, 0);
	if (x.brk && *x.brk) {
		fputs("VBCLIP: stopped\n", stderr);
		result = FILES_ERROR;
	} else if (x.list_only) {
		printf("%lu file(s), %lu folder(s), %lu bytes\n", x.files, x.dirs, (unsigned long)x.bytes);
	} else if (!x.quiet) {
		printf("%lu file(s) and %lu folder(s) saved, %lu bytes", x.files, x.dirs, (unsigned long)x.bytes);
		if (x.skipped) {
			printf(", %lu skipped", x.skipped);
		}
		if (x.failed) {
			printf(", %lu failed", x.failed);
		}
		putchar('\n');
	}
	if (x.failed && result == FILES_OK) {
		result = FILES_ERROR;
	}

out:
	shcl_close(&x.s);
	dos_free(x.blk);
	return result;
}
