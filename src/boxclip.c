/*
 * BOXCLIP - copy and paste text between DOS and the VirtualBox host clipboard
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 *   dir | BOXCLIP          copy command output to the host clipboard
 *   BOXCLIP < FILE.TXT     copy a file to the host clipboard
 *   BOXCLIP /P > FILE.TXT  paste the host clipboard into a file
 *   BOXCLIP /P             show the host clipboard
 *   BOXCLIP /F             save files copied on the host here (/L lists them)
 *   BOXCLIP /F FILES...    put DOS files on the host clipboard
 *
 * Under the hood this is the guest half of VirtualBox's Shared Clipboard
 * service, reached over HGCM like the official Guest Additions do.
 */

#include <bios.h>
#include <ctype.h>
#include <dos.h>
#include <i86.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shcl.h"
#include "xlat.h"
#include "translit.h"
#include "dosmem.h"
#include "xms.h"
#include "winclip.h"
#include "vbfiles.h"

/* Test builds for shells without 2> (e.g. DOSBox): send messages to stdout. */
#ifdef BOXCLIP_MSG_STDOUT
#undef stderr
#define stderr stdout
#endif

#define BOXCLIP_VERSION "1.7"

#define EXIT_OK         0
#define EXIT_NOTEXT     1
#define EXIT_ERROR      2

static const uint16_t *g_cp;
static unsigned g_xlmode = XL_CONVERT; /* /X: characters outside the code page */
static uint16_t g_cpnum;
static int g_quiet;
static int g_force_windows;             /* /W: use the Windows clipboard */

/* Ctrl-C / Ctrl-Break must not kill us while connected: the host would keep
 * our connection open and refuse every later clipboard client until reboot. */
static volatile int g_break;

static void on_break(int sig)
{
	g_break = 1;
	signal(sig, on_break);
}

static void say(const char *msg)
{
	if (!g_quiet) {
		fputs(msg, stderr);
	}
}

static void usage(void)
{
	fputs(
		"BOXCLIP " BOXCLIP_VERSION " - DOS <-> VirtualBox host clipboard\n"
		"\n"
		"  command | BOXCLIP     Copy the command's output to the host clipboard\n"
		"  BOXCLIP < file        Copy a text file to the host clipboard\n"
		"  BOXCLIP /P            Paste the host clipboard to the screen\n"
		"  BOXCLIP /P > file     Paste the host clipboard into a file\n"
		"  BOXCLIP /F            Save files copied on the host into this directory\n"
		"  BOXCLIP /F /L         List the files copied on the host\n"
		"  BOXCLIP /F files...   Put DOS files/folders on the host clipboard\n"
		"\n"
		"  /O      With /F: replace existing files without asking\n"
		"  /W      Use the Windows clipboard instead of the host's (DOS box)\n"
		"  /C:nnn  Use code page nnn instead of the active one\n"
		"  /X:mode Pasting, characters the code page lacks: CONVERT to look-alikes\n"
		"          (default), STRIP them, or RAW (UTF-8).  SET BOXCLIP=/X:mode\n"
		"          sets your default.\n"
		"  /Q      Quiet: no status messages\n"
		"\n"
		"Exit codes: 0 done, 1 host clipboard has no text (/F: no files), 2 error.\n"
		"\n"
		"When copying, BOXCLIP stays until you press a key, because the host\n"
		"fetches the text from the guest at the moment you paste it there.\n",
		stderr);
}

static int stdin_is_console(void)
{
	union REGS r;

	r.w.ax = 0x4400;                    /* IOCTL: get device information */
	r.w.bx = 0;
	int86(0x21, &r, &r);
	if (r.w.cflag) {
		return 0;
	}
	return (r.w.dx & 0x80) && (r.w.dx & 0x01);
}

static void fail(const char *step, int32_t rc)
{
	fprintf(stderr, "BOXCLIP: %s: %s\n", step, shcl_strerror(rc));
}

/* Connects to the host clipboard.  Returns 0 when connected, 1 when BOXCLIP
 * should use the Windows clipboard instead (a Windows DOS box where the
 * BOXCLIPW agent holds the host connection), -1 on error (already reported). */
static int open_clipboard(shcl_t *s)
{
	int32_t rc;

	if (g_force_windows) {
		if (winclip_available()) {
			return 1;
		}
		fputs("BOXCLIP: /W needs a DOS box under Windows 3.x in 386 enhanced mode\n",
		      stderr);
		return -1;
	}
	rc = shcl_open(s);

	if (rc == VERR_RESOURCE_BUSY && winclip_available()) {
		return 1;
	}
	if (rc < 0) {
		fail("connecting to the shared clipboard", rc);
		return -1;
	}
	return 0;
}

/* Paste through the Windows clipboard (the agent keeps it in sync). */
static int paste_via_windows(void)
{
	uint32_t size = winclip_text_size(), buf, i;
	unsigned written;

	if (size == 0) {
		say("BOXCLIP: the clipboard has no text\n");
		return EXIT_NOTEXT;
	}
	buf = dos_alloc(size + 1);
	if (!buf) {
		fprintf(stderr,
		        "BOXCLIP: Windows clipboard text is too big for DOS memory\n"
		        "        (about %lu characters; up to about %lu fit here)\n",
		        (unsigned long)size, (unsigned long)dos_maxfree());
		return EXIT_ERROR;
	}
	if (winclip_get_text(buf)) {
		dos_free(buf);
		fputs("BOXCLIP: couldn't read the Windows clipboard\n", stderr);
		return EXIT_ERROR;
	}
	/* Write up to the terminating NUL, in chunks. */
	for (i = 0; i < size; ) {
		unsigned n = (size - i > 16384) ? 16384 : (unsigned)(size - i);
		const char __far *p = (const char __far *)lin_ptr(buf + i);
		unsigned k;

		for (k = 0; k < n && p[k]; k++) {
		}
		_dos_write(1, (void __far *)p, k, &written);
		if (k < n || g_break) {
			break;
		}
		i += n;
	}
	dos_free(buf);
	return EXIT_OK;
}

/* Copy through the Windows clipboard.  The text at lin is in the DOS code
 * page; Windows converts it for Windows programs. */
static int copy_via_windows(uint32_t lin, uint32_t len)
{
	uint32_t i;

	for (i = 0; i < len; i++) {
		if (*(uint8_t __far *)lin_ptr(lin + i) == 0x1A) {
			break;                      /* Ctrl-Z: DOS end of text */
		}
	}
	len = i;
	*(uint8_t __far *)lin_ptr(lin + len) = 0;
	if (winclip_put_text(lin, len)) {
		fputs("BOXCLIP: couldn't write the Windows clipboard\n", stderr);
		return EXIT_ERROR;
	}
	if (!g_quiet) {
		fprintf(stderr, "BOXCLIP: %lu characters copied to the Windows clipboard%s\n",
		        (unsigned long)len,
		        g_force_windows ? "." : "\n        (the BOXCLIPW agent passes them to the host).");
	}
	return EXIT_OK;
}

static uint32_t bios_ticks(void)
{
	return *(volatile uint32_t __far *)MK_FP(0x40, 0x6C);
}

/* How long to keep retrying when the host says it's busy (18.2 ticks/s). */
#define BUSY_RETRY_TICKS 55

static void pause_ticks(unsigned n)
{
	uint32_t start = bios_ticks();

	while (bios_ticks() - start < n) {
		vbox_idle();
	}
}

/* ------------------------------------------------------------------ paste */

static char g_out[1024];
static unsigned g_outlen;

static void out_flush(void)
{
	unsigned written;

	if (g_outlen) {
		_dos_write(1, (void __far *)g_out, g_outlen, &written);
		g_outlen = 0;
	}
}

static void out_byte(char c)
{
	if (g_outlen == sizeof(g_out)) {
		out_flush();
	}
	g_out[g_outlen++] = c;
}

/* UTF-16 to code page, fed one chunk at a time. */
typedef struct {
	uint16_t prev;
	uint16_t high;                  /* high surrogate waiting for its pair */
	int      done;                  /* saw the terminating NUL */
} u16out_t;

static void emit_char(uint16_t u, uint16_t lo)
{
	uint8_t b[XL_MAX];
	unsigned k, n = xl_char(g_cp, u, lo, g_xlmode, b);

	for (k = 0; k < n; k++) {
		out_byte((char)b[k]);
	}
}

static void emit_units(u16out_t *st, const uint16_t __far *p, unsigned n)
{
	unsigned i;

	for (i = 0; i < n && !st->done; i++) {
		uint16_t u = p[i];

		if (st->high) {
			uint16_t h = st->high;

			st->high = 0;
			emit_char(h, u);
			st->prev = h;
			if (XL_PAIR(h, u)) {
				continue;
			}
		}
		if (u == 0) {
			st->done = 1;               /* terminating NUL */
			break;
		}
		if (u >= 0xD800 && u <= 0xDBFF) {
			st->high = u;               /* may pair with the next chunk */
			continue;
		}
		if (u == 0x0A && st->prev != 0x0D) {
			out_byte('\r');             /* Unix line endings -> DOS */
		}
		emit_char(u, 0);
		st->prev = u;
	}
}

/* Flushes a high surrogate left at the very end. */
static void emit_end(u16out_t *st)
{
	if (st->high) {
		emit_char(st->high, 0);
		st->high = 0;
	}
	out_flush();
}

/* Reads host text into conventional memory (phys == 0) or into a physically
 * addressed buffer, retrying while the host reports it is busy. */
static int32_t read_text(shcl_t *s, uint32_t lin, uint32_t phys, uint32_t cb, uint32_t *needed)
{
	uint32_t start = bios_ticks();
	int32_t rc;

	/* A Linux host turns reads away with VERR_TRY_AGAIN while its X11 side
	 * is still busy -- typically right after we connect. */
	for (;;) {
		rc = phys ? shcl_read_phys(s, SHCL_FMT_UNICODETEXT, phys, cb, needed)
		          : shcl_read(s, SHCL_FMT_UNICODETEXT, lin, cb, needed);
		if (rc != VERR_TRY_AGAIN || bios_ticks() - start > BUSY_RETRY_TICKS) {
			return rc;
		}
		pause_ticks(2);
	}
}

static void too_big(uint32_t cb, const char *why)
{
	fprintf(stderr,
	        "BOXCLIP: host clipboard text is too big for DOS memory\n"
	        "        (about %lu characters; up to about %lu fit here)\n",
	        (unsigned long)(cb / 2), (unsigned long)(dos_maxfree() / 2));
	if (why) {
		fprintf(stderr, "        Big pastes use XMS, but not here: %s.\n", why);
	}
}

static int report_read_error(int32_t rc, uint32_t needed)
{
	if (rc < 0 && rc != VERR_NO_DATA && rc != VERR_SHCLPB_NO_DATA) {
		fail("reading the host clipboard", rc);
		return EXIT_ERROR;
	}
	if (rc == VINF_BUFFER_OVERFLOW) {
		fputs("BOXCLIP: host clipboard kept changing size; try again\n", stderr);
		return EXIT_ERROR;
	}
	(void)needed;
	say("BOXCLIP: the host clipboard has no text\n");
	return EXIT_NOTEXT;
}

/* Text too big for conventional memory: have the host write it into a
 * locked XMS block by physical address, then convert it in chunks. */
static int paste_via_xms(shcl_t *s, uint32_t cb)
{
	const char *why = xms_unusable_reason();
	uint16_t handle = 0;
	uint32_t phys = 0, needed = 0, chunk, off, units;
	u16out_t st;
	int32_t rc = 0;
	int tries;

	if (why) {
		shcl_close(s);
		too_big(cb, why);
		return EXIT_ERROR;
	}

	for (tries = 0; tries < 3; tries++) {
		if (cb > 0xFFFFUL * 1024UL) {
			shcl_close(s);
			too_big(cb, "more than 64 MB");
			return EXIT_ERROR;
		}
		if (xms_alloc_locked(cb, &handle, &phys)) {
			uint32_t avail = xms_largest_free();

			shcl_close(s);
			fprintf(stderr,
			        "BOXCLIP: not enough free XMS for the host clipboard text\n"
			        "        (need %lu KB, largest free block %lu KB)\n",
			        (unsigned long)((cb + 1023) / 1024), (unsigned long)(avail / 1024));
			return EXIT_ERROR;
		}
		rc = read_text(s, 0, phys, cb, &needed);
		if (rc != VINF_BUFFER_OVERFLOW) {
			break;
		}
		xms_release(handle);            /* it grew; try again with the new size */
		handle = 0;
		cb = needed + 2;
	}
	shcl_close(s);

	if (rc < 0 || rc == VINF_BUFFER_OVERFLOW || needed < 2) {
		if (handle) {
			xms_release(handle);
		}
		return report_read_error(rc, needed);
	}

	chunk = dos_alloc(16384);
	if (!chunk) {
		xms_release(handle);
		fputs("BOXCLIP: not enough memory\n", stderr);
		return EXIT_ERROR;
	}

	memset(&st, 0, sizeof(st));
	units = needed / 2;
	for (off = 0; off < units && !st.done && !g_break; ) {
		unsigned n = (units - off > 8192) ? 8192 : (unsigned)(units - off);

		if (xms_copy_down(handle, off * 2, lin_ptr(chunk), (uint32_t)n * 2)) {
			fputs("BOXCLIP: XMS copy failed\n", stderr);
			break;
		}
		emit_units(&st, (const uint16_t __far *)lin_ptr(chunk), n);
		off += n;
	}
	emit_end(&st);
	dos_free(chunk);
	xms_release(handle);
	return EXIT_OK;
}

static int do_paste(void)
{
	shcl_t s;
	uint32_t buf = 0, cb = 4096, needed = 0;
	u16out_t st;
	int32_t rc = 0;
	int tries;

	switch (open_clipboard(&s)) {
	case 0:
		break;
	case 1:
		return paste_via_windows();
	default:
		return EXIT_ERROR;
	}

	/* On connect the host (re)starts its clipboard backend and asks the host
	 * desktop what's on the clipboard; reads before that's done get
	 * VERR_TRY_AGAIN.  The Linux backend first sends an *empty* format
	 * report as a placeholder, then the real one once X11 answers.  So wait
	 * for a non-empty report; if none comes, just try reading anyway. */
	{
		uint32_t start = bios_ticks(), msg, arg, formats = 0;
		int have_report = 0;

		while (!have_report && bios_ticks() - start < 27) {
			if (shcl_wait_start(&s) < 0) {
				break;
			}
			while (!shcl_wait_done(&s) && bios_ticks() - start < 27) {
				vbox_idle();
			}
			if (!shcl_wait_done(&s)) {
				shcl_wait_cancel(&s);
				while (!shcl_wait_done(&s)) {
					vbox_idle();
				}
			}
			msg = arg = 0;
			if (shcl_wait_result(&s, &msg, &arg) < 0 || msg == SHCL_MSG_CANCELED) {
				break;
			}
			if (msg == SHCL_MSG_FORMATS_REPORT) {
				if (s.legacy) {
					formats = arg;
				} else if (shcl_get_formats(&s, &formats) < 0) {
					formats = 0;
				}
				have_report = formats != 0;     /* empty = placeholder */
			} else if (!s.legacy) {
				shcl_skip(&s, msg, arg);
			}
		}
		if (have_report && !(formats & SHCL_FMT_UNICODETEXT)) {
			shcl_close(&s);
			say("BOXCLIP: the host clipboard has no text\n");
			return EXIT_NOTEXT;
		}
	}

	/* Start small; the host tells us the real size if it doesn't fit.  The
	 * host hands over the whole clipboard at once, as UTF-16. */
	for (tries = 0; tries < 3; tries++) {
		buf = dos_alloc(cb);
		if (!buf) {
			return paste_via_xms(&s, cb);
		}
		rc = read_text(&s, buf, 0, cb, &needed);
		if (rc != VINF_BUFFER_OVERFLOW) {
			break;
		}
		dos_free(buf);
		buf = 0;
		cb = needed + 2;
		/* Keep a little conventional memory spare for DOS and our output. */
		if (cb + 2048 > dos_maxfree()) {
			return paste_via_xms(&s, cb);
		}
	}
	shcl_close(&s);

	if (rc < 0 || rc == VINF_BUFFER_OVERFLOW || needed < 2) {
		dos_free(buf);
		return report_read_error(rc, needed);
	}

	memset(&st, 0, sizeof(st));
	{
		uint32_t units = needed / 2, off;

		for (off = 0; off < units && !st.done && !g_break; ) {
			unsigned n = (units - off > 8192) ? 8192 : (unsigned)(units - off);

			emit_units(&st, (const uint16_t __far *)lin_ptr(buf + off * 2), n);
			off += n;
		}
	}
	emit_end(&st);
	dos_free(buf);
	return EXIT_OK;
}

/* ------------------------------------------------------------------- copy */

/* Discards messages the host queued before we offered anything, chiefly the
 * report of the host's own clipboard that it sends on every connect. */
static void drain_stale(shcl_t *s)
{
	uint32_t msg, cparms, dummy;
	int n;

	if (s->legacy) {
		return;
	}
	for (n = 0; n < 16; n++) {
		if (shcl_peek(s, &msg, &cparms) < 0) {
			return;                     /* VERR_TRY_AGAIN: queue empty */
		}
		if (msg == SHCL_MSG_FORMATS_REPORT) {
			shcl_get_formats(s, &dummy);
		} else if (shcl_skip(s, msg, cparms) < 0) {
			return;
		}
	}
}

static int key_pressed(void)
{
	if (g_break) {
		return 1;
	}
	if (_bios_keybrd(_KEYBRD_READY)) {
		_bios_keybrd(_KEYBRD_READ);
		return 1;
	}
	return 0;
}

static int serve_host(shcl_t *s, uint32_t text, uint32_t textcb)
{
	unsigned served = 0;
	uint32_t offered = bios_ticks();
	int32_t rc;

	for (;;) {
		uint32_t msg, arg, fmt;

		rc = shcl_wait_start(s);
		if (rc < 0) {
			fail("waiting for the host", rc);
			return EXIT_ERROR;
		}
		while (!shcl_wait_done(s)) {
			if (key_pressed()) {
				shcl_wait_cancel(s);
				/* the wait completes with CANCELED; handled below */
				while (!shcl_wait_done(s)) {
					vbox_idle();
				}
				shcl_wait_result(s, &msg, &arg);
				goto finished;
			}
			vbox_idle();
		}
		rc = shcl_wait_result(s, &msg, &arg);
		if (rc == VERR_TRY_AGAIN) {
			pause_ticks(1);             /* spurious wake-up; just wait again */
			continue;
		}
		if (rc < 0) {
			fail("waiting for the host", rc);
			return EXIT_ERROR;
		}

		switch (msg) {
		case SHCL_MSG_READ_DATA_CID:
			if (shcl_get_read_data(s, &fmt) < 0) {
				break;
			}
			/* fall through */
		case SHCL_MSG_READ_DATA:
			if (msg == SHCL_MSG_READ_DATA) {
				fmt = arg;              /* legacy: format comes with the wait */
			}
			if (fmt & SHCL_FMT_UNICODETEXT) {
				rc = shcl_write(s, SHCL_FMT_UNICODETEXT, text, textcb);
			} else {
				rc = shcl_write(s, fmt, text, 0);
			}
			if (rc >= 0) {
				served++;
			}
			break;

		case SHCL_MSG_FORMATS_REPORT:
			if (!s->legacy) {
				uint32_t formats;
				shcl_get_formats(s, &formats);
			}
			/* Ignore reports in the first second or so: they can be stale
			 * or the host reacting to our own offer. */
			if (bios_ticks() - offered < 18) {
				break;
			}
			/* Someone copied something else on the host: our text is no
			 * longer what the host clipboard holds, so we're done. */
			say("BOXCLIP: host clipboard changed\n");
			goto finished;

		case SHCL_MSG_QUIT:
			goto finished;

		case SHCL_MSG_CANCELED:
			break;

		default:
			if (!s->legacy) {
				shcl_skip(s, msg, arg);
			}
			break;
		}
	}

finished:
	if (!g_quiet) {
		fprintf(stderr, "BOXCLIP: done (host fetched the text %u time%s)\n",
		        served, served == 1 ? "" : "s");
	}
	return EXIT_OK;
}

static int do_copy(void)
{
	shcl_t s;
	uint32_t block, blockcb, cap, len = 0, i, units = 0, utf;
	uint8_t prev = 0;
	int status;

	if (stdin_is_console()) {
		usage();
		return EXIT_ERROR;
	}

	/* One block: the input bytes, then the UTF-16 version after them.
	 * Worst case every byte becomes a CR LF pair (4 bytes), plus the NUL. */
	blockcb = dos_maxfree();
	if (blockcb > 4096) {
		blockcb -= 4096;                /* leave DOS a little */
	}
	if (blockcb > 0xFFF00UL) {
		blockcb = 0xFFF00UL;
	}
	block = dos_alloc(blockcb);
	if (!block) {
		fputs("BOXCLIP: not enough memory\n", stderr);
		return EXIT_ERROR;
	}
	cap = (blockcb - 2) / 5;

	for (;;) {
		unsigned want = (cap - len > 0x4000) ? 0x4000 : (unsigned)(cap - len);
		unsigned got = 0;

		if (want == 0) {
			fputs("BOXCLIP: input too large, truncated\n", stderr);
			break;
		}
		if (_dos_read(0, lin_ptr(block + len), want, &got) || got == 0) {
			break;
		}
		len += got;
	}

	utf = (block + cap + 1) & ~1UL;
	for (i = 0; i < len; i++) {
		uint8_t b = *(uint8_t __far *)lin_ptr(block + i);

		if (b == 0x1A) {
			break;                      /* Ctrl-Z: DOS end of text */
		}
		if (b == '\n' && prev != '\r') {
			*(uint16_t __far *)lin_ptr(utf + units++ * 2) = 0x0D;
		}
		*(uint16_t __far *)lin_ptr(utf + units++ * 2) = cp_to_uni(g_cp, b);
		prev = b;
	}
	*(uint16_t __far *)lin_ptr(utf + units++ * 2) = 0;

	switch (open_clipboard(&s)) {
	case 0:
		break;
	case 1:
		status = copy_via_windows(block, len);
		dos_free(block);
		return status;
	default:
		dos_free(block);
		return EXIT_ERROR;
	}
	drain_stale(&s);

	{
		uint32_t start = bios_ticks();
		int32_t rc;

		for (;;) {
			rc = shcl_report_formats(&s, SHCL_FMT_UNICODETEXT);
			if (rc != VERR_TRY_AGAIN || bios_ticks() - start > BUSY_RETRY_TICKS) {
				break;
			}
			pause_ticks(2);
		}
		status = rc < 0 ? -1 : 0;
		if (rc < 0) {
			fail("offering text to the host", rc);
		}
	}
	if (status < 0) {
		shcl_close(&s);
		dos_free(block);
		return EXIT_ERROR;
	}
	if (!g_quiet) {
		fprintf(stderr, "BOXCLIP: %lu characters offered to the host clipboard.\n"
		                "        Paste on the host, then press any key here.\n",
		        (unsigned long)(units - 1));
	}

	status = serve_host(&s, utf, units * 2);
	shcl_close(&s);
	dos_free(block);
	return status;
}

/* /F without /O: a file that is already there.  Asks on the screen and
 * reads the keyboard through the BIOS, so it works with output redirected.
 * Returns 1 replace, 0 skip, -1 stop. */
static int g_replace_all;

static int confirm_replace(const char *dospath)
{
	int c;

	if (g_replace_all) {
		return 1;
	}
	fprintf(stderr, "%s already exists.  Replace it?  "
	        "(R)eplace, (S)kip, replace (A)ll, (C)ancel: ", dospath);
	while (_bios_keybrd(_KEYBRD_READY)) {
		_bios_keybrd(_KEYBRD_READ);     /* keys pressed before the question */
	}
	for (;;) {
		c = toupper(_bios_keybrd(_KEYBRD_READ) & 0xFF);
		switch (c) {
		case 'Y':
		case 'R':
			fputs("Replace\n", stderr);
			return 1;
		case 'A':
			fputs("All\n", stderr);
			g_replace_all = 1;
			return 1;
		case 'N':
		case 'S':
			fputs("Skip\n", stderr);
			return 0;
		case 'C':
		case 27:
		case 3:
			fputs("Cancel\n", stderr);
			return -1;
		}
	}
}

/* ------------------------------------------------------------------- main */

int main(int argc, char **argv)
{
	int paste = 0, files = 0, list = 0, overwrite = 0, verbose = 0;
	int i, nnames = 0, xlmode = -1;
	char **names = (char **)malloc(sizeof(char *) * (argc + 1));

	g_cpnum = 0;
	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (a[0] != '/' && a[0] != '-') {
			if (names) {
				names[nnames++] = argv[i];  /* file names for /F */
				continue;
			}
			usage();
			return EXIT_ERROR;
		}
		switch (toupper((unsigned char)a[1])) {
		case 'P':
			paste = 1;
			break;
		case 'F':
			files = 1;
			break;
		case 'L':
			list = 1;
			break;
		case 'O':
			overwrite = 1;
			break;
		case 'V':
			verbose = 1;
			break;
		case 'Q':
			g_quiet = 1;
			break;
		case 'W':
			g_force_windows = 1;
			break;
		case 'C':
			g_cpnum = (uint16_t)atoi(a[2] == ':' ? a + 3 : a + 2);
			break;
		case 'X':
			xlmode = xl_parse_mode(a[2] == ':' ? a + 3 : a + 2);
			if (xlmode < 0) {
				fputs("BOXCLIP: /X must be CONVERT, STRIP or RAW\n", stderr);
				return EXIT_ERROR;
			}
			break;
		default:
			usage();
			return a[1] == '?' ? EXIT_OK : EXIT_ERROR;
		}
	}

	if (xlmode < 0) {
		xlmode = xl_env_mode();
	}
	if (xlmode >= 0) {
		g_xlmode = (unsigned)xlmode;
	}

	signal(SIGINT, on_break);
	signal(SIGBREAK, on_break);

	if (!g_cpnum) {
		g_cpnum = dos_codepage();
	}
	g_cp = cp_table(g_cpnum);
	if (!g_cp) {
		fprintf(stderr, "BOXCLIP: code page %u not supported, using 437\n", g_cpnum);
		g_cp = cp_table(437);
	}

	if (nnames && !files) {
		usage();
		return EXIT_ERROR;
	}
	if (files || list) {
		vbfiles_opts_t o;

		memset(&o, 0, sizeof(o));
		o.cp = g_cp;
		o.list_only = list;
		o.overwrite = overwrite;
		o.confirm = confirm_replace;
		o.quiet = g_quiet;
		o.brk = &g_break;
		o.verbose = verbose;
		return nnames ? files_send(&o, nnames, names) : files_receive(&o);
	}
	return paste ? do_paste() : do_copy();
}
