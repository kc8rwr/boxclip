/*
 * BOXPASTE - resident part: paste the VirtualBox host clipboard as keystrokes
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Compiled into its own segments (RES_TEXT / RES, group RES_GROUP) that the
 * linker puts first, so the installer can keep just this part in memory.
 * Nothing here may call the C runtime: no library functions, no compiler
 * helpers, no stack checks.
 *
 * The interrupt entry points are small stubs in tsrstub.asm that set DS from
 * CS (so the code keeps working after being moved into upper memory) and
 * call in here:
 *   INT 09h  watches for the hotkey and swallows it.
 *   INT 08h  after the BIOS tick: fetches the host text when the hotkey was
 *            pressed (on a private stack, interrupts enabled), then feeds it
 *            into the BIOS keyboard buffer a few keys per tick.
 */

#define IN_TSR
#include <i86.h>
#include "pastetsr.h"

#define SHCL_FN_DATA_READ   3
#define SHCL_FMT_UNICODETEXT 1UL

#define BUSY_RETRY_TICKS    40          /* ~2 s of "host busy" retries */
#define CALL_TIMEOUT_TICKS  90          /* ~5 s for any single call */

tsrdata_t tsr = { TSR_MAGIC };

#pragma data_seg("RES_END", "FAR_DATA")
char res_end = 0;
#pragma data_seg()

/* --- tiny helpers (no runtime) ------------------------------------------ */

static uint8_t inb(uint16_t port);
#pragma aux inb = "in al, dx" __parm [dx] __value [al] __modify []

static void outb(uint16_t port, uint8_t v);
#pragma aux outb = "out dx, al" __parm [dx] [al] __modify []

/* 32-bit OUT to the request port; adapted from vbox_send_request in
 * Javier S. Pedro's VBADOS (GPL-2.0-or-later). */
static void out_request(uint16_t port, uint16_t hi, uint16_t lo);
#pragma aux out_request = \
	"push eax" \
	"push bx" \
	"push ax" \
	"pop eax" \
	"out dx, eax" \
	"pop eax" \
	__parm [dx] [bx] [ax] \
	__modify []

/* Our own cli/sti: i86.h's _disable/_enable can end up as runtime calls,
 * and the runtime is not resident. */
static void cli(void);
#pragma aux cli = "cli" __modify []
static void sti(void);
#pragma aux sti = "sti" __modify []

static uint16_t get_ds(void);
#pragma aux get_ds = "mov ax, ds" __value [ax] __modify []

/* Calls fn on the stack ss:sp and switches back afterwards. */
static void call_on_stack(void (*fn)(void), uint16_t ss, uint16_t sp);
#pragma aux call_on_stack = \
	"mov cx, ss" \
	"mov dx, sp" \
	"cli" \
	"mov ss, bx" \
	"mov sp, si" \
	"sti" \
	"push cx" \
	"push dx" \
	"call ax" \
	"pop dx" \
	"pop cx" \
	"cli" \
	"mov ss, cx" \
	"mov sp, dx" \
	"sti" \
	__parm [ax] [bx] [si] \
	__modify [ax bx cx dx si es]

/* AL from INT 2Fh/1600h: Windows enhanced mode is running if not 0 or 80h. */
static uint8_t win_enh_check(void);
#pragma aux win_enh_check = \
	"mov ax, 1600h" \
	"int 2Fh" \
	__value [al] \
	__modify [ax bx cx dx si di es]

#define BDA8(off)   (*(volatile uint8_t __far *)MK_FP(0x40, (off)))
#define BDA16(off)  (*(volatile uint16_t __far *)MK_FP(0x40, (off)))
#define TICKS()     (*(volatile uint32_t __far *)MK_FP(0x40, 0x6C))

/* --- beeps ---------------------------------------------------------------- */

/* A visible message to go with the beeps, for setups where the speaker
 * can't be heard: white on red at the top right of a text screen for about
 * three seconds.  Text modes only; afterwards the original characters are
 * put back unless the program has redrawn them meanwhile. */
#define MARKER_ATTR  0x4F00
#define MARKER_TICKS 54
#define MARKER_MAX   44

static const char msg_no_text[]  = " BOXPASTE: no text on host clipboard ";
static const char msg_too_big[]  = " BOXPASTE: too big for buffer, try /B:n ";
static const char msg_no_host[]  = " BOXPASTE: no host clipboard ";
static const char msg_windows[]  = " BOXPASTE: use the window's Edit > Paste ";

static void marker_hide(void)
{
	uint16_t __far *cell = (uint16_t __far *)MK_FP(tsr.marker_seg, tsr.marker_off);
	uint8_t i;

	for (i = 0; i < tsr.marker_len; i++) {
		if ((cell[i] & 0xFF00) == MARKER_ATTR) {
			cell[i] = tsr.marker_save[i];       /* still ours: restore */
		}
	}
	tsr.marker_ticks = 0;
	tsr.marker_len = 0;
}

static void marker_show(const char *msg)
{
	uint8_t mode = BDA8(0x49);
	uint16_t cols = BDA16(0x4A);
	uint16_t __far *cell;
	uint8_t i, len;

	if (!tsr.marker) {
		return;
	}
	if (tsr.marker_ticks) {
		marker_hide();
	}
	for (len = 0; msg[len] && len < MARKER_MAX; len++) {
	}
	if ((mode > 3 && mode != 7) || cols < len || cols > 132) {
		return;                                 /* graphics mode: leave it */
	}
	tsr.marker_len = len;
	tsr.marker_seg = mode == 7 ? 0xB000 : 0xB800;
	tsr.marker_off = BDA16(0x4E) + (cols - len) * 2;
	cell = (uint16_t __far *)MK_FP(tsr.marker_seg, tsr.marker_off);
	for (i = 0; i < len; i++) {
		tsr.marker_save[i] = cell[i];
		cell[i] = MARKER_ATTR | (uint8_t)msg[i];
	}
	tsr.marker_ticks = MARKER_TICKS;
}

static void marker_tick(void)
{
	if (tsr.marker_ticks && --tsr.marker_ticks == 0) {
		marker_hide();
	}
}

static void speaker(int on)
{
	if (on) {
		outb(0x43, 0xB6);                       /* PIT ch2, square wave */
		outb(0x42, (uint8_t)(1356 & 0xFF));     /* ~880 Hz */
		outb(0x42, (uint8_t)(1356 >> 8));
		outb(0x61, inb(0x61) | 3);
	} else {
		outb(0x61, inb(0x61) & 0xFC);
	}
}

static void beep(uint8_t count, const char *msg)
{
	marker_show(msg);
	tsr.beeps_left = count;
	tsr.beep_gap = 0;
	tsr.beep_ticks = 3;
	speaker(1);
}

static void beep_tick(void)
{
	if (!tsr.beep_ticks || --tsr.beep_ticks) {
		return;
	}
	if (tsr.beep_gap) {                         /* gap over: next beep */
		tsr.beep_gap = 0;
		tsr.beep_ticks = 3;
		speaker(1);
		return;
	}
	speaker(0);
	if (--tsr.beeps_left) {
		tsr.beep_gap = 1;
		tsr.beep_ticks = 3;
	}
}

/* --- host link -------------------------------------------------------------- */

static void req_init(uint32_t type, unsigned size)
{
	uint8_t __far *p = tsr.slot;
	vmmdev_hdr_t __far *h = (vmmdev_hdr_t __far *)p;
	unsigned i;

	for (i = 0; i < size; i++) {
		p[i] = 0;
	}
	h->size = size;
	h->version = VMMDEV_REQUEST_HEADER_VERSION;
	h->requestType = type;
	h->rc = VERR_DEV_IO_ERROR;
}

static int32_t req_run(void)
{
	hgcm_hdr_t __far *h = (hgcm_hdr_t __far *)tsr.slot;
	volatile uint32_t __far *flags = &h->flags;
	uint32_t start;

	out_request(tsr.iobase, (uint16_t)(tsr.slot_phys >> 16), (uint16_t)tsr.slot_phys);
	if (h->hdr.rc < 0) {
		return h->hdr.rc;
	}
	if (h->hdr.rc == VINF_HGCM_ASYNC_EXECUTE) {
		start = TICKS();
		while (!(*flags & HGCM_REQ_DONE)) {
			if (TICKS() - start > CALL_TIMEOUT_TICKS) {
				return VERR_DEV_IO_ERROR;
			}
		}
	}
	return h->result;
}

static int32_t host_connect(void)
{
	static const char name[] = "VBoxSharedClipboard";
	hgcm_connect_t __far *c = (hgcm_connect_t __far *)tsr.slot;
	int32_t rc;
	unsigned i;

	req_init(VMMDEVREQ_HGCM_CONNECT, sizeof(*c));
	c->locType = HGCM_LOC_LOCALHOST_EXISTING;
	for (i = 0; name[i]; i++) {
		c->locName[i] = name[i];
	}
	rc = req_run();
	if (rc >= 0) {
		tsr.client = c->clientId;
	}
	return rc;
}

static void host_disconnect(uint32_t client)
{
	hgcm_disconnect_t __far *d = (hgcm_disconnect_t __far *)tsr.slot;

	req_init(VMMDEVREQ_HGCM_DISCONNECT, sizeof(*d));
	d->clientId = client;
	req_run();
}

static int32_t host_read_text(void)
{
	hgcm_call_t __far *c = (hgcm_call_t __far *)tsr.slot;
	int32_t rc;

	req_init(VMMDEVREQ_HGCM_CALL32, HGCM_CALL_SIZE(3));
	c->clientId = tsr.client;
	c->function = SHCL_FN_DATA_READ;
	c->cParms = 3;
	c->parms[0].type = HGCM_PARM_32BIT;
	c->parms[0].u.value32 = SHCL_FMT_UNICODETEXT;
	c->parms[1].type = HGCM_PARM_LINADDR_OUT;
	c->parms[1].u.ptr.cb = tsr.buf_size;
	c->parms[1].u.ptr.linAddr = tsr.buf_lin;
	c->parms[2].type = HGCM_PARM_32BIT;
	rc = req_run();
	if (rc >= 0) {
		tsr.needed = c->parms[2].u.value32;
	}
	return rc;
}

/* --- text ------------------------------------------------------------------- */

/* The host text stays UTF-16 in the buffer and is converted one character
 * at a time while typing: a look-alike can be longer than the character. */

static uint16_t unit(uint16_t i)
{
	return (uint16_t)tsr.buf[i * 2] | ((uint16_t)tsr.buf[i * 2 + 1] << 8);
}

static uint8_t pasting(void)
{
	return tsr.pend_pos < tsr.pend_len || tsr.feed_pos < tsr.feed_len;
}

/* Next byte to type, or -1 when the text is used up. */
static int next_byte(void)
{
	while (tsr.pend_pos >= tsr.pend_len) {
		uint16_t u, lo;

		if (tsr.feed_pos >= tsr.feed_len) {
			return -1;
		}
		u = unit(tsr.feed_pos++);
		lo = tsr.feed_pos < tsr.feed_len ? unit(tsr.feed_pos) : 0;
		if (XL_PAIR(u, lo)) {
			tsr.feed_pos++;
		}
		tsr.pend_len = (uint8_t)xl_char(tsr.cp, u, lo, tsr.mode, tsr.pend);
		tsr.pend_pos = 0;
	}
	return tsr.pend[tsr.pend_pos++];
}

/* --- fetching (runs on the private stack, interrupts on) -------------------- */

static void fetch(void)
{
	uint32_t start;
	int32_t rc;

	{
		uint8_t al = win_enh_check();

		if (al != 0x00 && al != 0x80) {
			/* In a Windows DOS box, Windows' own Edit > Paste does this,
			 * and our keyboard buffer tricks would land in the wrong VM. */
			beep(1, msg_windows);
			return;
		}
	}

	tsr.client = 0;
	tsr.needed = 0;
	rc = host_connect();
	if (rc < 0) {
		beep(3, msg_no_host);
		return;
	}
	/* The host's Linux backend refuses reads while it is still asking X11
	 * what's on the clipboard -- right after every connect. */
	start = TICKS();
	for (;;) {
		rc = host_read_text();
		if (rc != VERR_TRY_AGAIN || TICKS() - start > BUSY_RETRY_TICKS) {
			break;
		}
		{
			uint32_t t = TICKS();
			while (TICKS() - t < 2) {
			}
		}
	}
	host_disconnect(tsr.client);

	if (rc == VINF_BUFFER_OVERFLOW) {
		beep(2, msg_too_big);
		return;
	}
	if (rc < 0 || tsr.needed < 2) {
		beep(1, msg_no_text);
		return;
	}
	{
		uint16_t n = (uint16_t)(tsr.needed >> 1), i;

		for (i = 0; i < n && unit(i) != 0; i++) {
		}
		tsr.last_char = 0;
		tsr.pend_pos = tsr.pend_len = 0;
		tsr.feed_pos = 0;
		tsr.feed_len = i;               /* up to the terminating NUL */
	}
}

/* --- feeding the keyboard buffer -------------------------------------------- */

/* Scan codes for ASCII 0x20-0x7E on a US keyboard; programs that look at
 * scan codes then see what a real key press would have produced. */
static const uint8_t scan_of[95] = {
	0x39, 0x02, 0x28, 0x04, 0x05, 0x06, 0x08, 0x28,  /*  !"#$%&' */
	0x0A, 0x0B, 0x09, 0x0D, 0x33, 0x0C, 0x34, 0x35,  /* ()*+,-./ */
	0x0B, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,  /* 01234567 */
	0x09, 0x0A, 0x27, 0x27, 0x33, 0x0D, 0x34, 0x35,  /* 89:;<=>? */
	0x03, 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22,  /* @ABCDEFG */
	0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18,  /* HIJKLMNO */
	0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11,  /* PQRSTUVW */
	0x2D, 0x15, 0x2C, 0x1A, 0x2B, 0x1B, 0x07, 0x0C,  /* XYZ[\]^_ */
	0x29, 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22,  /* `abcdefg */
	0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18,  /* hijklmno */
	0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11,  /* pqrstuvw */
	0x2D, 0x15, 0x2C, 0x1A, 0x2B, 0x1B, 0x29         /* xyz{|}~  */
};

/* BIOS keystroke word for a character, or 0 to skip it. */
static uint16_t key_for(uint8_t c)
{
	uint8_t prev = tsr.last_char;

	tsr.last_char = c;
	if (c == '\r') {
		return 0x1C0D;
	}
	if (c == '\n') {
		return prev == '\r' ? 0 : 0x1C0D;       /* CR LF = one Enter */
	}
	if (c == '\t') {
		return 0x0F09;
	}
	if (c >= 0x20 && c <= 0x7E) {
		return ((uint16_t)scan_of[c - 0x20] << 8) | c;
	}
	if (c >= 0x80) {
		return c;                               /* like Alt+numpad: scan 0 */
	}
	return 0;                                   /* other control characters */
}

static void feed(void)
{
	uint16_t start = BDA16(0x80), end = BDA16(0x82);
	uint8_t n = 0;

	if (start == 0 || end <= start) {
		start = 0x1E;
		end = 0x3E;
	}
	while (n < tsr.rate && pasting()) {
		uint16_t head, tail, next, key;
		int c;

		cli();
		head = BDA16(0x1A);
		tail = BDA16(0x1C);
		next = tail + 2;
		if (next >= end) {
			next = start;
		}
		if (next == head) {
			sti();
			break;                              /* buffer full: next tick */
		}
		c = next_byte();
		if (c < 0) {
			sti();
			break;
		}
		key = key_for((uint8_t)c);
		if (key) {
			BDA16(tail) = key;
			BDA16(0x1C) = next;
			n++;
		}
		sti();
	}
}

/* --- called from the entry stubs (tsrstub.asm) ------------------------------- */

/* Timer tick, after the BIOS handler ran. */
void tsr_tick(void)
{
	if (tsr.busy) {
		return;
	}
	tsr.busy = 1;
	sti();

	beep_tick();
	marker_tick();
	if (tsr.pending) {
		tsr.pending = 0;
		call_on_stack(fetch, get_ds(),
		              (uint16_t)(uintptr_t)(tsr.stack + TSR_STACK_SIZE - 2));
	}
	if (pasting()) {
		feed();
	}

	cli();
	tsr.busy = 0;
}

/* Keyboard interrupt, before the BIOS handler: is this the hotkey? */
uint8_t tsr_kbd_pre(void)
{
	uint8_t scan = inb(0x60);
	uint8_t shifts = BDA8(0x17);
	uint8_t mods = 0;

	tsr.tail_before = BDA16(0x1C);
	if (shifts & 0x03) mods |= MOD_SHIFT;
	if (shifts & 0x04) mods |= MOD_CTRL;
	if (shifts & 0x08) mods |= MOD_ALT;
	return scan == tsr.hot_scan && mods == tsr.hot_mods;
}

/* After the BIOS handler. */
void tsr_kbd_post(uint8_t hit)
{
	if (!hit) {
		return;
	}
	/* Don't let the program see the hotkey itself. */
	cli();
	if (BDA16(0x1C) != tsr.tail_before) {
		BDA16(0x1C) = tsr.tail_before;
	}
	sti();
	if (pasting()) {
		tsr.feed_len = tsr.feed_pos;            /* pressed again: stop */
		tsr.pend_len = tsr.pend_pos;
	} else {
		tsr.pending = 1;
	}
}
