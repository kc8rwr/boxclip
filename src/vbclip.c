/*
 * VBCLIP - copy and paste text between DOS and the VirtualBox host clipboard
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 *   dir | VBCLIP          copy command output to the host clipboard
 *   VBCLIP < FILE.TXT     copy a file to the host clipboard
 *   VBCLIP /P > FILE.TXT  paste the host clipboard into a file
 *   VBCLIP /P             show the host clipboard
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

/* Test builds for shells without 2> (e.g. DOSBox): send messages to stdout. */
#ifdef VBCLIP_MSG_STDOUT
#undef stderr
#define stderr stdout
#endif

#define VBCLIP_VERSION "0.5"

#define EXIT_OK         0
#define EXIT_NOTEXT     1
#define EXIT_ERROR      2

static const uint16_t *g_cp;
static uint16_t g_cpnum;
static int g_quiet;

static void say(const char *msg)
{
	if (!g_quiet) {
		fputs(msg, stderr);
	}
}

static void usage(void)
{
	fputs(
		"VBCLIP " VBCLIP_VERSION " - DOS <-> VirtualBox host clipboard\n"
		"\n"
		"  command | VBCLIP     Copy the command's output to the host clipboard\n"
		"  VBCLIP < file        Copy a text file to the host clipboard\n"
		"  VBCLIP /P            Paste the host clipboard to the screen\n"
		"  VBCLIP /P > file     Paste the host clipboard into a file\n"
		"\n"
		"  /C:nnn  Use code page nnn instead of the active one\n"
		"  /Q      Quiet: no status messages\n"
		"\n"
		"When copying, VBCLIP stays until you press a key, because the host\n"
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
	fprintf(stderr, "VBCLIP: %s: %s\n", step, shcl_strerror(rc));
}

static int open_clipboard(shcl_t *s)
{
	int32_t rc = shcl_open(s);

	if (rc < 0) {
		fail("connecting to the shared clipboard", rc);
		return -1;
	}
	return 0;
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

static int do_paste(void)
{
	shcl_t s;
	uint32_t buf = 0, cb = 4096, needed = 0, i, units;
	uint16_t prev = 0;
	int32_t rc = 0;
	int tries;

	if (open_clipboard(&s)) {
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
			say("VBCLIP: the host clipboard has no text\n");
			return EXIT_NOTEXT;
		}
	}

	for (tries = 0; tries < 3; tries++) {
		buf = dos_alloc(cb);
		if (!buf) {
			/* The host only hands over the whole clipboard at once, and it
			 * arrives as UTF-16, so it needs twice its length in characters. */
			fprintf(stderr,
			        "VBCLIP: host clipboard text is too big for DOS memory\n"
			        "        (about %lu characters; this session can paste up to about %lu)\n",
			        (unsigned long)(cb / 2), (unsigned long)(dos_maxfree() / 2));
			shcl_close(&s);
			return EXIT_ERROR;
		}
		/* A Linux host turns reads away with VERR_TRY_AGAIN while its X11
		 * side is still busy -- typically right after we connect, when it
		 * is syncing its own clipboard state. */
		{
			uint32_t start = bios_ticks();

			for (;;) {
				rc = shcl_read(&s, SHCL_FMT_UNICODETEXT, buf, cb, &needed);
				if (rc != VERR_TRY_AGAIN || bios_ticks() - start > BUSY_RETRY_TICKS) {
					break;
				}
				pause_ticks(2);
			}
		}
		if (rc != VINF_BUFFER_OVERFLOW) {
			break;
		}
		/* Host told us the real size; try again with that much room. */
		dos_free(buf);
		buf = 0;
		cb = needed + 2;
	}
	shcl_close(&s);

	if (rc < 0 || rc == VINF_BUFFER_OVERFLOW || needed < 2) {
		dos_free(buf);
		if (rc < 0 && rc != VERR_NO_DATA && rc != VERR_SHCLPB_NO_DATA) {
			fail("reading the host clipboard", rc);
			return EXIT_ERROR;
		}
		say("VBCLIP: the host clipboard has no text\n");
		return EXIT_NOTEXT;
	}

	units = needed / 2;
	for (i = 0; i < units; i++) {
		uint16_t u = *(uint16_t __far *)lin_ptr(buf + i * 2);

		if (u == 0) {
			break;                      /* terminating NUL */
		}
		if (u >= 0xD800 && u <= 0xDBFF) {
			out_byte('?');              /* astral plane character */
			i++;                        /* skip the low surrogate */
			prev = u;
			continue;
		}
		if (u == 0x0A && prev != 0x0D) {
			out_byte('\r');             /* Unix line endings -> DOS */
		}
		out_byte((char)uni_to_cp(g_cp, u));
		prev = u;
	}
	out_flush();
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

/* Ctrl-C / Ctrl-Break must not kill us while connected: the host would keep
 * our connection open and refuse every later clipboard client until reboot. */
static volatile int g_break;

static void on_break(int sig)
{
	g_break = 1;
	signal(sig, on_break);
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
			say("VBCLIP: host clipboard changed\n");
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
		fprintf(stderr, "VBCLIP: done (host fetched the text %u time%s)\n",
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
		fputs("VBCLIP: not enough memory\n", stderr);
		return EXIT_ERROR;
	}
	cap = (blockcb - 2) / 5;

	for (;;) {
		unsigned want = (cap - len > 0x4000) ? 0x4000 : (unsigned)(cap - len);
		unsigned got = 0;

		if (want == 0) {
			fputs("VBCLIP: input too large, truncated\n", stderr);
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

	if (open_clipboard(&s)) {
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
		fprintf(stderr, "VBCLIP: %lu characters offered to the host clipboard.\n"
		                "        Paste on the host, then press any key here.\n",
		        (unsigned long)(units - 1));
	}

	status = serve_host(&s, utf, units * 2);
	shcl_close(&s);
	dos_free(block);
	return status;
}

/* ------------------------------------------------------------------- main */

int main(int argc, char **argv)
{
	int paste = 0;
	int i;

	g_cpnum = 0;
	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (a[0] != '/' && a[0] != '-') {
			usage();
			return EXIT_ERROR;
		}
		switch (toupper((unsigned char)a[1])) {
		case 'P':
			paste = 1;
			break;
		case 'Q':
			g_quiet = 1;
			break;
		case 'C':
			g_cpnum = (uint16_t)atoi(a[2] == ':' ? a + 3 : a + 2);
			break;
		default:
			usage();
			return a[1] == '?' ? EXIT_OK : EXIT_ERROR;
		}
	}

	signal(SIGINT, on_break);
	signal(SIGBREAK, on_break);

	if (!g_cpnum) {
		g_cpnum = dos_codepage();
	}
	g_cp = cp_table(g_cpnum);
	if (!g_cp) {
		fprintf(stderr, "VBCLIP: code page %u not supported, using 437\n", g_cpnum);
		g_cp = cp_table(437);
	}

	return paste ? do_paste() : do_copy();
}
