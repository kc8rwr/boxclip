/*
 * VBCLIPW - keeps the Windows 3.x clipboard in sync with the VirtualBox host
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A hidden window that
 *   - sits in the clipboard viewer chain and tells the host whenever a
 *     Windows program puts text or a picture on the clipboard;
 *   - when the host's clipboard changes, takes ownership of the Windows
 *     clipboard with *delayed rendering*, so the text is only fetched from
 *     the host when a program actually pastes it;
 *   - answers the host's requests for the guest's text.
 * Formatted text travels as HTML on the host side and as "Rich Text Format"
 * on the Windows side (WordPerfect, Word for Windows, Ami Pro ...).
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
#include "dib.h"
#include "rtf.h"

#define APP_NAME        "VBCLIPW"
#define APP_TITLE       "VBCLIP clipboard agent"
#define APP_VERSION     "1.4"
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
static UINT      g_cpnum;               /* its number, for the RTF header */
static UINT      g_cf_rtf;              /* registered "Rich Text Format" */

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

static int32_t read_host(uint32_t fmt, wbuf_t *b, uint32_t *needed)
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
			rc = shcl_read(&g_s, fmt, b->lin, b->cb, needed);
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

	if (!g_connected || read_host(SHCL_FMT_UNICODETEXT, &b, &needed) < 0) {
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

/* Fetches the host image and returns it as a CF_DIB global block in the
 * classic form Windows 3.1 understands, or 0. */
static HGLOBAL render_host_dib(void)
{
	wbuf_t b;
	uint32_t needed = 0, outcb;
	HGLOBAL h;
	uint8_t __huge *out;

	if (!g_connected || read_host(SHCL_FMT_BITMAP, &b, &needed) < 0) {
		return 0;
	}
	if (needed > b.cb || dib_normalized_size(b.p, needed, &outcb)) {
		wbuf_free(&b);
		return 0;
	}
	h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, outcb);
	if (!h) {
		wbuf_free(&b);
		return 0;
	}
	out = (uint8_t __huge *)GlobalLock(h);
	if (dib_normalize(b.p, needed, out)) {
		GlobalUnlock(h);
		GlobalFree(h);
		wbuf_free(&b);
		return 0;
	}
	GlobalUnlock(h);
	wbuf_free(&b);
	return h;
}

/* The same image as a device-dependent bitmap (CF_BITMAP), which is what
 * many Windows 3.1 programs (Paintbrush among them) paste.  Windows 3.1 does
 * not convert between CF_DIB and CF_BITMAP by itself. */
static HBITMAP render_host_bitmap(void)
{
	HGLOBAL hdib = render_host_dib();
	BITMAPINFOHEADER FAR *bih;
	uint8_t __huge *bits;
	HBITMAP hbm;
	HDC hdc;

	if (!hdib) {
		return 0;
	}
	bih = (BITMAPINFOHEADER FAR *)GlobalLock(hdib);
	bits = (uint8_t __huge *)bih + bih->biSize + bih->biClrUsed * sizeof(RGBQUAD);
	hdc = GetDC(0);
	hbm = CreateDIBitmap(hdc, bih, CBM_INIT, (void __far *)bits,
	                     (BITMAPINFO FAR *)bih, DIB_RGB_COLORS);
	ReleaseDC(0, hdc);
	GlobalUnlock(hdib);
	GlobalFree(hdib);
	return hbm;
}

/* Fetches the host's HTML and returns it as a "Rich Text Format" block, or 0. */
static HGLOBAL render_host_rtf(void)
{
	wbuf_t b;
	uint32_t needed = 0, outcb;
	HGLOBAL h;
	uint8_t __huge *out;

	if (!g_connected || read_host(SHCL_FMT_HTML, &b, &needed) < 0) {
		return 0;
	}
	if (needed > b.cb) {
		needed = b.cb;
	}
	outcb = html_to_rtf(b.p, needed, 0, g_cp, (uint16_t)g_cpnum);
	h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, outcb);
	if (!h) {
		wbuf_free(&b);
		return 0;
	}
	out = (uint8_t __huge *)GlobalLock(h);
	html_to_rtf(b.p, needed, out, g_cp, (uint16_t)g_cpnum);
	GlobalUnlock(h);
	wbuf_free(&b);
	return h;
}

static uint32_t g_host_formats;         /* formats we offered for the host */
static uint32_t g_pending_formats;

/* True if the host's HTML has text in it.  A browser's "Copy Image" offers
 * the picture plus HTML that is only an <img> tag; offering RTF made from
 * that would make word processors paste an empty RTF instead of the
 * picture. */
static BOOL host_html_has_text(void)
{
	wbuf_t b;
	uint32_t needed = 0, n;

	if (!g_connected || read_host(SHCL_FMT_HTML, &b, &needed) < 0) {
		return FALSE;
	}
	n = html_text_length(b.p, needed > b.cb ? b.cb : needed, g_cp);
	wbuf_free(&b);
	return n != 0;
}

/* The host has new clipboard contents: own the Windows clipboard with
 * delayed rendering so nothing is transferred until someone pastes. */
static void take_host(uint32_t formats)
{
	/* With a picture on offer, only offer RTF too if the HTML has text.
	 * (This reads the HTML now rather than at paste time; it is small.) */
	if ((formats & SHCL_FMT_HTML) && (formats & SHCL_FMT_BITMAP) &&
	    !(g_cf_rtf && host_html_has_text())) {
		formats &= ~SHCL_FMT_HTML;
	}
	if (!OpenClipboard(g_hwnd)) {
		g_take_pending = TRUE;          /* someone has it open; retry */
		g_pending_formats = formats;
		return;
	}
	g_take_pending = FALSE;
	EmptyClipboard();
	g_host_formats = formats;
	/* Richest first: programs that take RTF look for it before text. */
	if ((formats & SHCL_FMT_HTML) && g_cf_rtf) {
		SetClipboardData(g_cf_rtf, 0);
	}
	if (formats & SHCL_FMT_UNICODETEXT) {
		SetClipboardData(CF_TEXT, 0);
	}
	if (formats & SHCL_FMT_BITMAP) {
		SetClipboardData(CF_DIB, 0);
		SetClipboardData(CF_BITMAP, 0);
	}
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
	if (IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_BITMAP)) {
		formats |= SHCL_FMT_BITMAP;
	} else if (IsClipboardFormatAvailable(CF_METAFILEPICT) && !(formats & SHCL_FMT_UNICODETEXT)) {
		/* A metafile alone is a drawing; next to text it is usually just
		 * a picture of that text, which the host doesn't need. */
		formats |= SHCL_FMT_BITMAP;
	}
	if (g_cf_rtf && IsClipboardFormatAvailable(g_cf_rtf)) {
		formats |= SHCL_FMT_HTML;
	}
	/* An empty report is fine: the host ignores it unless the guest owned
	 * the host clipboard, in which case it correctly clears it. */
	if (formats) {
		g_offered_at = GetTickCount();
	}
	if (report_formats(formats) == VERR_INVALID_CLIENT_ID) {
		disconnect("host forgot us (offering data)", VERR_INVALID_CLIENT_ID);
	}
}

/* Text for the host, from CF_TEXT (clipboard already open).  Writes the
 * UTF-16 into b; returns the byte count, or 0 if there is none. */
static uint32_t guest_text(wbuf_t *b)
{
	HGLOBAL h = GetClipboardData(CF_TEXT);
	const char __huge *src = h ? (const char __huge *)GlobalLock(h) : 0;
	uint32_t size, len, i, units;
	uint16_t __huge *dst;
	char prev;

	if (!src) {
		return 0;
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
	if (wbuf_alloc(b, units * 2)) {
		GlobalUnlock(h);
		return 0;
	}
	dst = (uint16_t __huge *)b->p;
	prev = 0;
	for (i = 0; i < len; i++) {
		if (src[i] == '\n' && prev != '\r') {
			*dst++ = 0x0D;
		}
		*dst++ = cp_to_uni(g_cp, (uint8_t)src[i]);
		prev = src[i];
	}
	*dst = 0;
	GlobalUnlock(h);
	return units * 2;
}

/* A bitmap as a 24-bit packed DIB in b.  Returns the byte count, or 0. */
static uint32_t dib_from_bitmap(HBITMAP hbm, HPALETTE hpal, wbuf_t *b)
{
	HPALETTE oldpal = 0;
	BITMAP bm;
	BITMAPINFOHEADER FAR *bih;
	uint32_t stride, total;
	HDC hdc;
	int lines;

	if (!GetObject(hbm, sizeof(bm), (LPSTR)&bm)) {
		return 0;
	}
	/* 24 bits per pixel: no palette to get right, any display depth. */
	stride = (((uint32_t)bm.bmWidth * 24 + 31) / 32) * 4;
	total = sizeof(BITMAPINFOHEADER) + stride * (uint32_t)bm.bmHeight;
	if (wbuf_alloc(b, total)) {
		return 0;
	}
	bih = (BITMAPINFOHEADER FAR *)b->p;
	bih->biSize = sizeof(BITMAPINFOHEADER);
	bih->biWidth = bm.bmWidth;
	bih->biHeight = bm.bmHeight;
	bih->biPlanes = 1;
	bih->biBitCount = 24;
	bih->biCompression = BI_RGB;
	bih->biSizeImage = stride * (uint32_t)bm.bmHeight;

	hdc = GetDC(0);
	if (hpal) {
		oldpal = SelectPalette(hdc, hpal, FALSE);
		RealizePalette(hdc);
	}
	lines = GetDIBits(hdc, hbm, 0, bm.bmHeight,
	                  (void __far *)(b->p + sizeof(BITMAPINFOHEADER)),
	                  (BITMAPINFO FAR *)bih, DIB_RGB_COLORS);
	if (oldpal) {
		SelectPalette(hdc, oldpal, FALSE);
	}
	ReleaseDC(0, hdc);
	if (lines != bm.bmHeight) {
		wbuf_free(b);
		return 0;
	}
	return total;
}

/* An image for the host as a packed DIB (clipboard already open): CF_DIB as
 * it is, CF_BITMAP converted with GetDIBits, or a CF_METAFILEPICT drawn into
 * a bitmap.  Returns the byte count. */
static uint32_t guest_dib(wbuf_t *b)
{
	if (IsClipboardFormatAvailable(CF_DIB)) {
		HGLOBAL h = GetClipboardData(CF_DIB);
		const uint8_t __huge *src = h ? (const uint8_t __huge *)GlobalLock(h) : 0;
		uint32_t n, i;

		if (!src) {
			return 0;
		}
		n = dib_packed_size(src, GlobalSize(h));
		if (!n || wbuf_alloc(b, n)) {
			GlobalUnlock(h);
			return 0;
		}
		for (i = 0; i < n; i++) {
			b->p[i] = src[i];
		}
		GlobalUnlock(h);
		return n;
	}

	if (IsClipboardFormatAvailable(CF_BITMAP)) {
		HBITMAP hbm = (HBITMAP)GetClipboardData(CF_BITMAP);
		HPALETTE hpal = IsClipboardFormatAvailable(CF_PALETTE)
		                ? (HPALETTE)GetClipboardData(CF_PALETTE) : 0;

		return hbm ? dib_from_bitmap(hbm, hpal, b) : 0;
	}

	if (IsClipboardFormatAvailable(CF_METAFILEPICT)) {
		/* Only a metafile (WordPerfect graphics, drawings): draw it into
		 * a bitmap, the way a program pasting it would. */
		HGLOBAL h = GetClipboardData(CF_METAFILEPICT);
		METAFILEPICT FAR *mp = h ? (METAFILEPICT FAR *)GlobalLock(h) : 0;
		HDC hdc, mdc;
		HBITMAP hbm, old;
		RECT rc;
		long w = 0, hgt = 0;
		uint32_t n = 0;

		if (!mp) {
			return 0;
		}
		hdc = GetDC(0);
		if ((mp->mm == MM_ANISOTROPIC || mp->mm == MM_ISOTROPIC) && mp->xExt > 0 && mp->yExt > 0) {
			/* Suggested size in 0.01 mm. */
			w = (long)mp->xExt * GetDeviceCaps(hdc, LOGPIXELSX) / 2540;
			hgt = (long)mp->yExt * GetDeviceCaps(hdc, LOGPIXELSY) / 2540;
		} else if (mp->mm == MM_TEXT && mp->xExt > 0 && mp->yExt > 0) {
			w = mp->xExt;
			hgt = mp->yExt;
		} else if (mp->mm != MM_ANISOTROPIC && mp->mm != MM_ISOTROPIC && mp->xExt > 0 && mp->yExt > 0) {
			/* Other fixed modes: extents in that mode's units; 0.01 mm is
			 * close enough for MM_HIMETRIC, the usual one. */
			w = (long)mp->xExt * GetDeviceCaps(hdc, LOGPIXELSX) / 2540;
			hgt = (long)mp->yExt * GetDeviceCaps(hdc, LOGPIXELSY) / 2540;
		}
		if (w <= 0 || hgt <= 0) {
			w = 320;                    /* no size given */
			hgt = 240;
		}
		while (w > 1600 || hgt > 1600) {
			w = w * 3 / 4;
			hgt = hgt * 3 / 4;
		}
		if (w < 1) w = 1;
		if (hgt < 1) hgt = 1;

		mdc = CreateCompatibleDC(hdc);
		hbm = CreateCompatibleBitmap(hdc, (int)w, (int)hgt);
		if (mdc && hbm) {
			old = (HBITMAP)SelectObject(mdc, hbm);
			SetRect(&rc, 0, 0, (int)w, (int)hgt);
			FillRect(mdc, &rc, (HBRUSH)GetStockObject(WHITE_BRUSH));
			SaveDC(mdc);
			SetMapMode(mdc, mp->mm);
			if (mp->mm == MM_ANISOTROPIC || mp->mm == MM_ISOTROPIC) {
				SetWindowExt(mdc, (int)w, (int)hgt);    /* the metafile usually sets its own */
				SetViewportExt(mdc, (int)w, (int)hgt);
			}
			PlayMetaFile(mdc, mp->hMF);
			RestoreDC(mdc, -1);
			SelectObject(mdc, old);
			n = dib_from_bitmap(hbm, 0, b);
		}
		if (hbm) DeleteObject(hbm);
		if (mdc) DeleteDC(mdc);
		ReleaseDC(0, hdc);
		GlobalUnlock(h);
		return n;
	}
	return 0;
}

/* Formatted text for the host: RTF converted to HTML (clipboard already
 * open).  Returns the byte count including the NUL, or 0. */
static uint32_t guest_html(wbuf_t *b)
{
	HGLOBAL h = GetClipboardData(g_cf_rtf);
	const uint8_t __huge *src = h ? (const uint8_t __huge *)GlobalLock(h) : 0;
	uint32_t size, n;

	if (!src) {
		return 0;
	}
	size = GlobalSize(h);
	n = rtf_to_html(src, size, 0, g_cp);
	if (wbuf_alloc(b, n)) {
		GlobalUnlock(h);
		return 0;
	}
	rtf_to_html(src, size, b->p, g_cp);
	GlobalUnlock(h);
	return n;
}

static void answer_host_read(uint32_t fmt)
{
	wbuf_t b;
	uint32_t n = 0;

	memset(&b, 0, sizeof(b));

	/* Never ask ourselves: if we own the clipboard the data is the host's,
	 * and rendering it would mean reading from the host while it waits
	 * for us. */
	if (GetClipboardOwner() != g_hwnd && OpenClipboard(g_hwnd)) {
		if (fmt & SHCL_FMT_UNICODETEXT) {
			fmt = SHCL_FMT_UNICODETEXT;
			n = guest_text(&b);
		} else if (fmt & SHCL_FMT_BITMAP) {
			fmt = SHCL_FMT_BITMAP;
			n = guest_dib(&b);
		} else if ((fmt & SHCL_FMT_HTML) && g_cf_rtf) {
			fmt = SHCL_FMT_HTML;
			n = guest_html(&b);
		}
		CloseClipboard();
	}
	/* Always answer, even with nothing, so the host isn't left waiting. */
	shcl_write(&g_s, fmt, b.lin, n);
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
		formats &= SHCL_FMT_UNICODETEXT | SHCL_FMT_BITMAP | SHCL_FMT_HTML;
		if (formats) {
			take_host(formats);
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
		take_host(g_pending_formats);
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

	case WM_RENDERFORMAT: {
		HANDLE h = 0;

		if (wp == CF_TEXT) {
			h = render_host_text();
		} else if (wp == CF_DIB) {
			h = render_host_dib();
		} else if (wp == CF_BITMAP) {
			h = render_host_bitmap();
		} else if (wp == g_cf_rtf && g_cf_rtf) {
			h = render_host_rtf();
		}
		if (h) {
			SetClipboardData(wp, h);
		}
		return 0;
	}

	case WM_RENDERALLFORMATS:
		/* We're going away while owning the clipboard: hand over the real
		 * text so it survives us. */
		if (GetClipboardOwner() == hwnd && OpenClipboard(hwnd)) {
			HANDLE h;

			if ((g_host_formats & SHCL_FMT_HTML) && g_cf_rtf && (h = render_host_rtf()) != 0) {
				SetClipboardData(g_cf_rtf, h);
			}
			if ((g_host_formats & SHCL_FMT_UNICODETEXT) && (h = render_host_text()) != 0) {
				SetClipboardData(CF_TEXT, h);
			}
			if (g_host_formats & SHCL_FMT_BITMAP) {
				if ((h = render_host_dib()) != 0) {
					SetClipboardData(CF_DIB, h);
				}
				if ((h = render_host_bitmap()) != 0) {
					SetClipboardData(CF_BITMAP, h);
				}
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
		           "the VirtualBox host (text, formatted text and pictures).\n\n"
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
		cp = 1252;
		g_cp = cp_table(1252);
	}
	g_cpnum = cp;
	g_cf_rtf = RegisterClipboardFormat("Rich Text Format");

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
