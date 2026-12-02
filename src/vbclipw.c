/*
 * VBCLIPW - keeps the Windows 3.x clipboard in sync with the VirtualBox host
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A hidden window that
 *   - sits in the clipboard viewer chain and tells the host whenever a
 *     Windows program puts text on the clipboard;
 *   - when the host's clipboard changes, takes ownership of the Windows
 *     clipboard with *delayed rendering*, so the text is only fetched from
 *     the host when a program actually pastes it;
 *   - answers the host's requests for the guest's text.
 * Host messages are collected by an asynchronous wait call that a timer
 * checks every 100 ms.
 *
 *   VBCLIPW        start (put it in WIN.INI's load= line or StartUp)
 *   VBCLIPW /U     unload a running copy
 *   VBCLIPW /S     show the running copy's connection status
 *
 * WIN.INI:
 *   [VBCLIP]
 *   CodePage=1252  Windows (ANSI) code page of the text; 1250-1257
 */

#include <string.h>
#include <windows.h>

#include "shcl.h"
#include "xlat.h"
#include "plat_w16.h"

#define APP_NAME        "VBCLIPW"
#define APP_TITLE       "VBCLIP clipboard agent"
#define APP_VERSION     "1.1.1"
#define CLASS_NAME      "VBClipAgent"

#define TIMER_ID        1
#define TIMER_MS        100
#define RECONNECT_TICKS 30              /* 3 s between connection attempts */
#define BUSY_RETRY_MS   3000            /* host "busy, try again" window */
#define MAX_POLL_MSGS   8               /* host messages handled per tick */

static HINSTANCE g_inst;
static HWND      g_hwnd;
static HWND      g_next_viewer;
static BOOL      g_in_chain;
static BOOL      g_skip_first_draw;     /* the draw SetClipboardViewer causes */
static BOOL      g_take_pending;        /* host has text; couldn't open clipboard yet */

static shcl_t    g_s;
static BOOL      g_connected;
static UINT      g_reconnect_wait;

static const uint16_t *g_cp;

static DWORD     g_offered_at;          /* when we last offered text to the host */
#define OFFER_GRACE_MS  1000

/* Status for VBCLIPW /S. */
#define WM_VBCLIP_STATUS (WM_USER + 0x56)
static unsigned  g_n_connects, g_n_drops, g_n_wait_errors;
static const char *g_drop_why = "none yet";
static int32_t   g_drop_rc, g_connect_rc, g_wait_rc;

/* ---------------------------------------------------------------- helpers */

static void pause_ms(DWORD ms)
{
	DWORD start = GetTickCount();

	while (GetTickCount() - start < ms) {
		/* spin: we may be inside a clipboard render, so don't yield */
	}
}

static void disconnect(const char *why, int32_t rc)
{
	if (g_connected) {
		shcl_close(&g_s);
		g_connected = FALSE;
		g_n_drops++;
		g_drop_why = why;
		g_drop_rc = rc;
	}
	g_reconnect_wait = RECONNECT_TICKS;
}

/* Calls fn-style operations that the host may refuse with VERR_TRY_AGAIN
 * while its own clipboard side is busy (Linux/X11 host right after a change). */
static int32_t report_formats(uint32_t formats)
{
	DWORD start = GetTickCount();
	int32_t rc;

	for (;;) {
		rc = shcl_report_formats(&g_s, formats);
		if (rc != VERR_TRY_AGAIN || GetTickCount() - start > BUSY_RETRY_MS) {
			return rc;
		}
		pause_ms(50);
	}
}

static int32_t read_host_text(wbuf_t *b, uint32_t *needed)
{
	uint32_t cb = 4096;
	int32_t rc = VERR_NO_DATA;
	int tries;

	for (tries = 0; tries < 3; tries++) {
		DWORD start;

		if (wbuf_alloc(b, cb)) {
			return VERR_NO_DATA;
		}
		start = GetTickCount();
		for (;;) {
			rc = shcl_read(&g_s, SHCL_FMT_UNICODETEXT, b->lin, b->cb, needed);
			if (rc != VERR_TRY_AGAIN || GetTickCount() - start > BUSY_RETRY_MS) {
				break;
			}
			pause_ms(50);
		}
		if (rc != VINF_BUFFER_OVERFLOW) {
			break;
		}
		wbuf_free(b);
		cb = *needed + 2;
	}
	if (rc < 0 || rc == VINF_BUFFER_OVERFLOW) {
		wbuf_free(b);
		return rc < 0 ? rc : VERR_NO_DATA;
	}
	return rc;
}

/* ------------------------------------------------------- host -> Windows */

/* Fetches the host text and returns it as a CF_TEXT global block, or 0. */
static HGLOBAL render_host_text(void)
{
	wbuf_t b;
	uint32_t needed = 0, units, i, outlen;
	const uint16_t __huge *u;
	char __huge *out;
	uint16_t prev;
	HGLOBAL h;

	if (!g_connected || read_host_text(&b, &needed) < 0) {
		return 0;
	}
	units = needed / 2;
	u = (const uint16_t __huge *)b.p;

	/* Pass 1: size, including CRs added in front of bare LFs. */
	outlen = 0;
	prev = 0;
	for (i = 0; i < units && u[i] != 0; i++) {
		if (u[i] >= 0xDC00 && u[i] <= 0xDFFF && prev >= 0xD800 && prev <= 0xDBFF) {
			prev = u[i];
			continue;                   /* low half of a pair: counted already */
		}
		if (u[i] == 0x0A && prev != 0x0D) {
			outlen++;
		}
		outlen++;
		prev = u[i];
	}

	h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, outlen + 1);
	if (!h) {
		wbuf_free(&b);
		return 0;
	}
	out = (char __huge *)GlobalLock(h);

	/* Pass 2: convert. */
	prev = 0;
	for (i = 0; i < units && u[i] != 0; i++) {
		uint16_t c = u[i];

		if (c >= 0xDC00 && c <= 0xDFFF && prev >= 0xD800 && prev <= 0xDBFF) {
			prev = c;
			continue;
		}
		if (c >= 0xD800 && c <= 0xDBFF) {
			*out++ = '?';               /* outside the 16-bit range */
			prev = c;
			continue;
		}
		if (c == 0x0A && prev != 0x0D) {
			*out++ = '\r';
		}
		*out++ = (char)uni_to_cp(g_cp, c);
		prev = c;
	}
	*out = '\0';

	GlobalUnlock(h);
	wbuf_free(&b);
	return h;
}

/* The host has new clipboard contents: own the Windows clipboard with
 * delayed rendering so nothing is transferred until someone pastes. */
static void take_host_text(void)
{
	if (!OpenClipboard(g_hwnd)) {
		g_take_pending = TRUE;          /* someone has it open; retry */
		return;
	}
	g_take_pending = FALSE;
	EmptyClipboard();
	SetClipboardData(CF_TEXT, 0);
	CloseClipboard();
}

/* ------------------------------------------------------- Windows -> host */

static void report_windows_clipboard(void)
{
	uint32_t formats = 0;

	if (!g_connected || GetClipboardOwner() == g_hwnd) {
		return;                         /* nothing new, or it's the host's own */
	}
	if (IsClipboardFormatAvailable(CF_TEXT) || IsClipboardFormatAvailable(CF_OEMTEXT)) {
		formats |= SHCL_FMT_UNICODETEXT;
	}
	/* An empty report is fine: the host ignores it unless the guest owned
	 * the host clipboard, in which case it correctly clears it. */
	if (formats) {
		g_offered_at = GetTickCount();
	}
	if (report_formats(formats) == VERR_INVALID_CLIENT_ID) {
		disconnect("host forgot us (offering text)", VERR_INVALID_CLIENT_ID);
	}
}

static void answer_host_read(uint32_t fmt)
{
	wbuf_t b;
	HGLOBAL h;
	const char __huge *src;
	uint32_t size, len, i, units;
	uint16_t __huge *dst;
	char prev;

	memset(&b, 0, sizeof(b));

	/* Never ask ourselves: if we own the clipboard the data is the host's,
	 * and rendering it would mean reading from the host while it waits
	 * for us. */
	if (!(fmt & SHCL_FMT_UNICODETEXT) || GetClipboardOwner() == g_hwnd ||
	    !OpenClipboard(g_hwnd)) {
		shcl_write(&g_s, fmt, b.lin, 0);
		return;
	}

	h = GetClipboardData(CF_TEXT);
	src = h ? (const char __huge *)GlobalLock(h) : 0;
	if (!src) {
		CloseClipboard();
		shcl_write(&g_s, SHCL_FMT_UNICODETEXT, 0, 0);
		return;
	}
	size = GlobalSize(h);
	for (len = 0; len < size && src[len]; len++) {
	}

	/* CR before bare LFs, plus the terminating NUL. */
	units = 1;
	prev = 0;
	for (i = 0; i < len; i++) {
		if (src[i] == '\n' && prev != '\r') {
			units++;
		}
		units++;
		prev = src[i];
	}

	if (wbuf_alloc(&b, units * 2) == 0) {
		dst = (uint16_t __huge *)b.p;
		prev = 0;
		for (i = 0; i < len; i++) {
			if (src[i] == '\n' && prev != '\r') {
				*dst++ = 0x0D;
			}
			*dst++ = cp_to_uni(g_cp, (uint8_t)src[i]);
			prev = src[i];
		}
		*dst = 0;
	}
	GlobalUnlock(h);
	CloseClipboard();

	shcl_write(&g_s, SHCL_FMT_UNICODETEXT, b.lin, b.h ? units * 2 : 0);
	wbuf_free(&b);
}

/* ------------------------------------------------------------ host link */

/* Returns -1 if there is no VirtualBox device at all (give up), else 0;
 * other failures (busy, sharing off) are retried later. */
static int try_connect(void)
{
	int32_t rc = shcl_open(&g_s);

	g_connect_rc = rc;
	if (rc < 0) {
		if (rc == -1) {
			MessageBox(0,
			           "The VirtualBox guest device was not found, or its memory "
			           "could not be locked.\n\nVBCLIPW only works inside a "
			           "VirtualBox virtual machine.",
			           APP_TITLE, MB_OK | MB_ICONSTOP);
			return -1;
		}
		/* Busy (VBCLIP in a DOS box holds the connection), clipboard
		 * sharing off, ... -- try again later. */
		g_reconnect_wait = RECONNECT_TICKS;
		return 0;
	}
	g_connected = TRUE;
	g_n_connects++;
	rc = shcl_wait_start(&g_s);
	if (rc < 0) {
		disconnect("couldn't start waiting after connecting", rc);
	}
	return 0;
}

static void handle_host_message(uint32_t msg, uint32_t arg)
{
	uint32_t formats = 0, fmt = 0;

	switch (msg) {
	case SHCL_MSG_FORMATS_REPORT:
		if (g_s.legacy) {
			formats = arg;
		} else if (shcl_get_formats(&g_s, &formats) < 0) {
			break;
		}
		/* Empty reports are placeholders (sent on connect) or a cleared
		 * host clipboard; leave the Windows clipboard alone for those.
		 * Right after we offered text, a report may just be the host
		 * echoing our own offer -- taking it would make us ask the host
		 * for text it is waiting to get from us. */
		if (g_offered_at && GetTickCount() - g_offered_at < OFFER_GRACE_MS) {
			break;
		}
		if (formats & SHCL_FMT_UNICODETEXT) {
			take_host_text();
		}
		break;

	case SHCL_MSG_READ_DATA_CID:
		if (shcl_get_read_data(&g_s, &fmt) >= 0) {
			answer_host_read(fmt);
		}
		break;

	case SHCL_MSG_READ_DATA:            /* legacy protocol */
		answer_host_read(arg);
		break;

	case SHCL_MSG_QUIT:
		disconnect("host sent QUIT", 0);
		break;

	case SHCL_MSG_CANCELED:
		break;

	default:
		if (!g_s.legacy) {
			shcl_skip(&g_s, msg, arg);
		}
		break;
	}
}

static void on_timer(void)
{
	int n;

	if (!g_connected) {
		if (g_reconnect_wait) {
			g_reconnect_wait--;
		} else if (try_connect() < 0) {
			DestroyWindow(g_hwnd);
		}
		return;
	}

	if (g_take_pending) {
		take_host_text();
	}

	for (n = 0; n < MAX_POLL_MSGS && g_connected && shcl_wait_done(&g_s); n++) {
		uint32_t msg = 0, arg = 0;
		int32_t rc = shcl_wait_result(&g_s, &msg, &arg);

		if (rc == VERR_TRY_AGAIN) {
			/* spurious wake-up */
		} else if (rc == VERR_INVALID_CLIENT_ID) {
			disconnect("host forgot us (waiting)", rc);
			break;
		} else if (rc < 0) {
			/* Keep the connection and just wait again; only give up if
			 * starting the next wait fails too. */
			g_n_wait_errors++;
			g_wait_rc = rc;
		} else {
			handle_host_message(msg, arg);
		}
		if (g_connected) {
			rc = shcl_wait_start(&g_s);
			if (rc < 0) {
				disconnect("couldn't restart waiting", rc);
			}
		}
	}
}

/* --------------------------------------------------------------- window */

LRESULT FAR PASCAL __export AgentWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_CREATE:
		g_hwnd = hwnd;
		/* Connect first so the host's clipboard wins at startup, then join
		 * the viewer chain (which immediately sends WM_DRAWCLIPBOARD). */
		if (try_connect() < 0) {
			return -1;                  /* not in VirtualBox: fail creation */
		}
		g_skip_first_draw = TRUE;
		g_next_viewer = SetClipboardViewer(hwnd);
		g_in_chain = TRUE;
		SetTimer(hwnd, TIMER_ID, TIMER_MS, NULL);
		return 0;

	case WM_TIMER:
		on_timer();
		return 0;

	case WM_DRAWCLIPBOARD:
		if (g_skip_first_draw) {
			g_skip_first_draw = FALSE;
		} else {
			report_windows_clipboard();
		}
		if (g_next_viewer) {
			SendMessage(g_next_viewer, msg, wp, lp);
		}
		return 0;

	case WM_CHANGECBCHAIN:
		if ((HWND)wp == g_next_viewer) {
			g_next_viewer = (HWND)LOWORD(lp);
		} else if (g_next_viewer) {
			SendMessage(g_next_viewer, msg, wp, lp);
		}
		return 0;

	case WM_RENDERFORMAT:
		if (wp == CF_TEXT) {
			HGLOBAL h = render_host_text();
			if (h) {
				SetClipboardData(CF_TEXT, h);
			}
		}
		return 0;

	case WM_RENDERALLFORMATS:
		/* We're going away while owning the clipboard: hand over the real
		 * text so it survives us. */
		if (GetClipboardOwner() == hwnd && OpenClipboard(hwnd)) {
			HGLOBAL h = render_host_text();
			if (h) {
				SetClipboardData(CF_TEXT, h);
			}
			CloseClipboard();
		}
		return 0;

	case WM_VBCLIP_STATUS: {
		static char buf[400];

		wsprintf(buf,
		         "Host connection: %s\n\n"
		         "Connected %u time(s), dropped %u time(s).\n"
		         "Last drop: %s (status %ld)\n"
		         "Last connect attempt: status %ld\n"
		         "Wait errors recovered: %u (last status %ld)\n\n"
		         "Protocol: %s",
		         (LPSTR)(g_connected ? "connected" : "not connected (retrying)"),
		         g_n_connects, g_n_drops, (LPSTR)g_drop_why, (long)g_drop_rc,
		         (long)g_connect_rc, g_n_wait_errors, (long)g_wait_rc,
		         (LPSTR)(g_connected ? (g_s.legacy ? "legacy" : "current") : "-"));
		MessageBox(hwnd, buf, APP_TITLE " " APP_VERSION, MB_OK | MB_ICONINFORMATION);
		return 0;
	}

	case WM_ENDSESSION:
		/* Windows is exiting without destroying windows: release the host
		 * connection so VBCLIP can use it in DOS afterwards. */
		if (wp) {
			disconnect("Windows exiting", 0);
		}
		return 0;

	case WM_DESTROY:
		KillTimer(hwnd, TIMER_ID);
		if (g_in_chain) {
			ChangeClipboardChain(hwnd, g_next_viewer);
			g_in_chain = FALSE;
		}
		disconnect("unloading", 0);
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProc(hwnd, msg, wp, lp);
}

static BOOL has_switch(LPSTR cmd, char c)
{
	for (; cmd && *cmd; cmd++) {
		if ((cmd[0] == '/' || cmd[0] == '-') &&
		    (cmd[1] == c || cmd[1] == (char)(c + ('a' - 'A')))) {
			return TRUE;
		}
	}
	return FALSE;
}

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
	WNDCLASS wc;
	MSG m;
	HWND running = FindWindow(CLASS_NAME, NULL);
	UINT cp;

	(void)show;

	if (has_switch(cmd, '?')) {
		MessageBox(0,
		           "VBCLIPW " APP_VERSION " keeps the Windows clipboard in sync with "
		           "the VirtualBox host (text).\n\n"
		           "Run these from File > Run, not a DOS box.\n\n"
		           "VBCLIPW\tstart (add it to load= in WIN.INI)\n"
		           "VBCLIPW /U\tunload\n"
		           "VBCLIPW /S\tshow connection status\n\n"
		           "WIN.INI [VBCLIP] CodePage=1252 sets the Windows code page.",
		           APP_TITLE, MB_OK | MB_ICONINFORMATION);
		return 0;
	}

	if (has_switch(cmd, 'S')) {
		if (running) {
			PostMessage(running, WM_VBCLIP_STATUS, 0, 0);
		} else {
			MessageBox(0, "VBCLIPW is not running.", APP_TITLE, MB_OK | MB_ICONINFORMATION);
		}
		return 0;
	}
	if (has_switch(cmd, 'U')) {
		if (running) {
			PostMessage(running, WM_CLOSE, 0, 0);
		}
		return 0;
	}
	if (prev || running) {
		MessageBox(0, "VBCLIPW is already running.\n\n"
		           "Use VBCLIPW /U to unload it.", APP_TITLE, MB_OK | MB_ICONINFORMATION);
		return 0;
	}
	g_inst = inst;
	cp = GetProfileInt("VBCLIP", "CodePage", 1252);
	g_cp = cp_table((uint16_t)cp);
	if (!g_cp) {
		g_cp = cp_table(1252);
	}

	memset(&wc, 0, sizeof(wc));
	wc.lpfnWndProc = AgentWndProc;
	wc.hInstance = inst;
	wc.lpszClassName = CLASS_NAME;
	if (!RegisterClass(&wc)) {
		return 1;
	}
	/* Never shown: a hidden top-level window. */
	if (!CreateWindow(CLASS_NAME, APP_TITLE, WS_OVERLAPPED, 0, 0, 0, 0,
	                  0, 0, inst, NULL)) {
		return 1;
	}

	while (GetMessage(&m, 0, 0, 0)) {
		TranslateMessage(&m);
		DispatchMessage(&m);
	}
	return (int)m.wParam;
}
