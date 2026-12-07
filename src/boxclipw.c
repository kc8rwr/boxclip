/*
 * BOXCLIPW - keeps the Windows 3.x clipboard in sync with the VirtualBox host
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
 *   BOXCLIPW        start (put it in WIN.INI's load= line or StartUp)
 *   BOXCLIPW /U     unload a running copy
 *   BOXCLIPW /S     show the running copy's connection status
 *
 * BOXCLIPW sits at the bottom of the screen as an icon; clicking it opens a
 * menu with the settings below, "Make clipboard plain text" and the file
 * commands.  Files dropped on the icon go on the host clipboard.
 *
 * WIN.INI:
 *   [BOXCLIP]
 *   CodePage=1252    Windows (ANSI) code page of the text; 1250-1257
 *   Unicode=Convert  host characters the code page lacks: Convert (look-
 *                    alikes, emoji as emoticons), Strip, or Raw (UTF-8)
 *   BasicChars=1     plain text from the host: only characters that bitmap
 *                    fonts (Notepad's) have -- no 0x80-0x9F
 *   TextOnly=0       1: plain text only, no formatted text or pictures
 *   ShowIcon=1       0: no icon (settings from WIN.INI only)
 * The menu writes Unicode=, BasicChars= and TextOnly= back, so they persist.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <direct.h>
#include <io.h>
#include <dos.h>
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include "shcl.h"
#include "xlat.h"
#include "translit.h"
#include "plat_w16.h"
#include "dib.h"
#include "rtf.h"
#include "vbfiles.h"
#include "boxclipw.h"

#define APP_NAME        "BOXCLIPW"
#define APP_TITLE       "BOXCLIP clipboard agent"
#define APP_VERSION     "1.7"
#define CLASS_NAME      "BoxClipAgent"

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

static const uint16_t *g_cp;           /* the code page, as Windows defines it */
static uint16_t  g_cp_fonts[128];       /* ... without what no Windows 3.1 font
                                           has (for host -> Windows) */
static uint16_t  g_cp_basic[128];       /* ... and without 0x80-0x9F, which
                                           bitmap fonts lack (plain text) */
static BOOL      g_basic = TRUE;        /* plain text: basic font characters */
static UINT      g_cpnum;               /* its number, for the RTF header */
static UINT      g_cf_rtf;              /* registered "Rich Text Format" */
static unsigned  g_xlmode = XL_CONVERT; /* characters outside the code page */
static BOOL      g_text_only;           /* plain text only, both ways (a
                                           picture alone still passes) */
static uint32_t  g_reported;            /* formats last offered to the host */
static BOOL      g_show_icon = TRUE;
static BOOL      g_own_real;            /* we own the clipboard with real data
                                           (Make clipboard plain text) */

/* Icon menu (system menu) commands; the low four bits must be 0. */
#define IDM_CONVERT     0x0100          /* + 0x10 * mode */
#define IDM_TEXTONLY    0x0140
#define IDM_PLAIN       0x0150
#define IDM_STATUS      0x0160
#define IDM_BASIC       0x0170
#define IDM_SENDFILES   0x0180
#define IDM_RECVFILES   0x0190
#define IDM_FILEDIR     0x01A0
#define IDM_HELP        0x01B0
#define IDM_SENDDIR     0x01C0

/* File transfers (vbfiles.c). */
static const uint16_t *g_cp_oem;        /* DOS code page, for file names */
static vbf_tx_t *g_tx;                  /* files on offer to the host */
static BOOL      g_files_busy;          /* receiving: the host link is in use */
static volatile int g_files_cancel;
static HWND      g_progress;            /* receiving: progress dialog */
static uint32_t  g_host_raw;            /* host formats, unfiltered */
static char      g_dest[80];            /* folder file dialogs start in: the
                                           files folder, then the last used */
static BOOL      g_pick_dir;            /* folder dialog: just choosing it */
static BOOL      g_keep_parent;         /* paste one folder, not its contents */

static DWORD     g_offered_at;          /* when we last offered text to the host */
#define OFFER_GRACE_MS  1000

/* Status for BOXCLIPW /S. */
#define WM_BOXCLIP_STATUS (WM_USER + 0x56)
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

static void end_offer(void);

static void disconnect(const char *why, int32_t rc)
{
	end_offer();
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
	int pass;

	if (!g_connected || read_host(SHCL_FMT_UNICODETEXT, &b, &needed) < 0) {
		return 0;
	}
	units = needed / 2;
	u = (const uint16_t __huge *)b.p;

	/* Pass 0 sizes, pass 1 converts.  CRs go in front of bare LFs; one
	 * character can become several (look-alikes) or none (Strip). */
	h = 0;
	out = 0;
	for (pass = 0; pass < 2; pass++) {
		outlen = 0;
		prev = 0;
		for (i = 0; i < units && u[i] != 0; i++) {
			uint16_t c = u[i], lo = i + 1 < units ? u[i + 1] : 0;
			uint8_t x[XL_MAX];
			unsigned k, n;

			if (c == 0x0A && prev != 0x0D) {
				if (pass) {
					*out++ = '\r';
				}
				outlen++;
			}
			n = xl_char(g_basic ? g_cp_basic : g_cp_fonts, c, lo, g_xlmode, x);
			if (XL_PAIR(c, lo)) {
				i++;
			}
			if (pass) {
				for (k = 0; k < n; k++) {
					*out++ = (char)x[k];
				}
			}
			outlen += n;
			prev = c;
		}
		if (!pass) {
			h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, outlen + 1);
			if (!h) {
				wbuf_free(&b);
				return 0;
			}
			out = (char __huge *)GlobalLock(h);
		}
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
	outcb = html_to_rtf(b.p, needed, 0, g_cp_fonts, (uint16_t)g_cpnum);
	h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, outcb);
	if (!h) {
		wbuf_free(&b);
		return 0;
	}
	out = (uint8_t __huge *)GlobalLock(h);
	html_to_rtf(b.p, needed, out, g_cp_fonts, (uint16_t)g_cpnum);
	GlobalUnlock(h);
	wbuf_free(&b);
	return h;
}

static uint32_t g_host_formats;         /* formats we offered for the host */
static uint32_t g_host_all;             /* everything the host has */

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

/* Plain text only: anything with text in it goes as just its text, while
 * a picture with no text still passes. */
static uint32_t text_only(uint32_t formats)
{
	if (!g_text_only) {
		return formats;
	}
	return (formats & SHCL_FMT_UNICODETEXT) ? SHCL_FMT_UNICODETEXT : formats & SHCL_FMT_BITMAP;
}

/* Owns the Windows clipboard for what the host has (g_host_all), with
 * delayed rendering so nothing is transferred until someone pastes.  Also
 * called again when a setting changes, so the next paste follows it. */
static void offer_host(void)
{
	uint32_t formats = g_host_all;

	if (g_text_only) {
		formats = text_only(formats);
	} else if ((formats & SHCL_FMT_HTML) && (formats & SHCL_FMT_BITMAP) &&
	           !(g_cf_rtf && host_html_has_text())) {
		/* With a picture on offer, only offer RTF too if the HTML has
		 * text.  (This reads the HTML now rather than at paste time.) */
		formats &= ~SHCL_FMT_HTML;
	}
	if (!OpenClipboard(g_hwnd)) {
		g_take_pending = TRUE;          /* someone has it open; retry */
		return;
	}
	g_take_pending = FALSE;
	EmptyClipboard();                   /* even if nothing is left (a picture
	                                       with TextOnly): the old contents
	                                       are out of date */
	g_own_real = FALSE;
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

/* The host has new clipboard contents. */
static void take_host(uint32_t formats)
{
	g_host_all = formats;
	offer_host();
}

/* ------------------------------------------------------- Windows -> host */

static void report_windows_clipboard(void)
{
	uint32_t formats = 0;

	if (!g_connected || g_files_busy || (GetClipboardOwner() == g_hwnd && !g_own_real)) {
		return;                         /* nothing new, or it's the host's own */
	}
	end_offer();                        /* the new Windows clipboard replaces it */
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
	formats = text_only(formats);
	g_reported = formats;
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
	if (g_text_only) {
		fmt &= g_reported;
	}
	if ((GetClipboardOwner() != g_hwnd || g_own_real) && OpenClipboard(g_hwnd)) {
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
	int32_t rc = shcl_open_ex(&g_s, SHCL_GF_CONTEXT_ID | SHCL_GF_TRANSFERS);

	g_connect_rc = rc;
	if (rc < 0) {
		if (rc == -1) {
			MessageBox(0,
			           "The VirtualBox guest device was not found, or its memory "
			           "could not be locked.\n\nBOXCLIPW only works inside a "
			           "VirtualBox virtual machine.",
			           APP_TITLE, MB_OK | MB_ICONSTOP);
			return -1;
		}
		/* Busy (BOXCLIP in a DOS box holds the connection), clipboard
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

	if (g_tx && !g_s.legacy && files_serve(g_tx, msg, arg) != VBF_OTHER) {
		return;                         /* the host fetching offered files */
	}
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
		if (formats) {
			g_host_raw = formats;
			end_offer();                /* something else copied on the host */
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

	if (g_files_busy) {
		return;                         /* receiving files uses the link */
	}
	if (!g_connected) {
		if (g_reconnect_wait) {
			g_reconnect_wait--;
		} else if (try_connect() < 0) {
			DestroyWindow(g_hwnd);
		}
		return;
	}

	if (g_take_pending) {
		offer_host();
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

/* ------------------------------------------------------------- settings */

static void show_title(void)
{
	SetWindowText(g_hwnd, g_tx ? "BoxClip (files)" : g_text_only ? "BoxClip (text)" : "BoxClip");
}

static void update_menu(void)
{
	HMENU m = GetSystemMenu(g_hwnd, FALSE);
	unsigned i;

	for (i = 0; i < XL_MODES; i++) {
		CheckMenuItem(m, IDM_CONVERT + 0x10 * i,
		              MF_BYCOMMAND | (i == g_xlmode ? MF_CHECKED : MF_UNCHECKED));
	}
	CheckMenuItem(m, IDM_TEXTONLY, MF_BYCOMMAND | (g_text_only ? MF_CHECKED : MF_UNCHECKED));
	/* Only means something when characters get converted or stripped. */
	CheckMenuItem(m, IDM_BASIC, MF_BYCOMMAND | (g_basic ? MF_CHECKED : MF_UNCHECKED));
	EnableMenuItem(m, IDM_BASIC, MF_BYCOMMAND | (g_xlmode == XL_RAW ? MF_GRAYED : MF_ENABLED));
}

/* The icon's menu: Windows' system menu, cut down (it can't be restored)
 * and with our commands added. */
static void build_menu(void)
{
	HMENU m = GetSystemMenu(g_hwnd, FALSE);
	int i;

	/* Of the standard items only Move stays: clicking an icon starts a
	 * Move, and Windows shows the menu when the mouse didn't move -- with
	 * no Move, a click does nothing.  Close comes back at the bottom,
	 * renamed. */
	for (i = GetMenuItemCount(m) - 1; i >= 0; i--) {
		if (GetMenuItemID(m, i) != SC_MOVE) {
			DeleteMenu(m, i, MF_BYPOSITION);
		}
	}
	AppendMenu(m, MF_SEPARATOR, 0, NULL);
	AppendMenu(m, MF_STRING | MF_GRAYED, 0, "Host characters not in the code page:");
	AppendMenu(m, MF_STRING, IDM_CONVERT + 0x10 * XL_CONVERT, "   &Convert to look-alikes");
	AppendMenu(m, MF_STRING, IDM_CONVERT + 0x10 * XL_STRIP, "   &Strip them");
	AppendMenu(m, MF_STRING, IDM_CONVERT + 0x10 * XL_RAW, "   Paste &raw UTF-8");
	AppendMenu(m, MF_STRING, IDM_BASIC, "   Limit to &basic font characters");
	AppendMenu(m, MF_SEPARATOR, 0, NULL);
	AppendMenu(m, MF_STRING, IDM_TEXTONLY, "Plain &text only");
	AppendMenu(m, MF_STRING, IDM_PLAIN, "Make clipboard &plain text");
	AppendMenu(m, MF_SEPARATOR, 0, NULL);
	AppendMenu(m, MF_STRING, IDM_SENDFILES, "Copy &files to host...");
	AppendMenu(m, MF_STRING, IDM_SENDDIR, "Copy &whole folder to host");
	AppendMenu(m, MF_STRING, IDM_RECVFILES, "Paste host files &here...");
	AppendMenu(m, MF_STRING, IDM_FILEDIR, "Files f&older...");
	AppendMenu(m, MF_SEPARATOR, 0, NULL);
	AppendMenu(m, MF_STRING, IDM_STATUS, "Connection st&atus...");
	AppendMenu(m, MF_STRING, IDM_HELP, "H&elp...");
	AppendMenu(m, MF_SEPARATOR, 0, NULL);
	AppendMenu(m, MF_STRING, SC_CLOSE, "&Unload BoxClip");
	update_menu();
}

/* After a setting changes: if the clipboard holds the host's data, offer it
 * again so the next paste follows the new setting; if it holds a Windows
 * program's, tell the host again what it may have. */
static void settings_changed(void)
{
	if (GetClipboardOwner() == g_hwnd && !g_own_real) {
		if (g_host_all) {
			offer_host();
		}
	} else if (!g_tx) {
		report_windows_clipboard();
	}
}

static void set_mode(unsigned mode)
{
	g_xlmode = mode;
	rtf_xl_mode = mode;
	WriteProfileString("BOXCLIP", "Unicode", xl_mode_names[mode]);
	update_menu();
	settings_changed();
}

static void set_basic(BOOL on)
{
	g_basic = on;
	WriteProfileString("BOXCLIP", "BasicChars", on ? "1" : "0");
	update_menu();
	settings_changed();
}

static void set_text_only(BOOL on)
{
	g_text_only = on;
	WriteProfileString("BOXCLIP", "TextOnly", on ? "1" : "0");
	update_menu();
	show_title();
	settings_changed();
}

/* Replaces whatever is on the clipboard with just its text. */
static void make_plain(void)
{
	HGLOBAL h, copy = 0;
	const char __huge *src;

	if (!OpenClipboard(g_hwnd)) {
		MessageBeep(MB_ICONEXCLAMATION);
		return;
	}
	h = GetClipboardData(CF_TEXT);      /* renders the host's text if it's ours */
	if (h && (src = (const char __huge *)GlobalLock(h)) != 0) {
		DWORD size = GlobalSize(h), len, i;
		char __huge *dst;

		for (len = 0; len < size && src[len]; len++) {
		}
		copy = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, len + 1);
		if (copy) {
			dst = (char __huge *)GlobalLock(copy);
			for (i = 0; i < len; i++) {
				dst[i] = src[i];
			}
			dst[len] = '\0';
			GlobalUnlock(copy);
		}
		GlobalUnlock(h);
	}
	if (copy) {
		EmptyClipboard();
		SetClipboardData(CF_TEXT, copy);
		g_host_all = g_host_formats = 0;
		g_own_real = TRUE;
	}
	CloseClipboard();                   /* WM_DRAWCLIPBOARD then offers the
	                                       plain text to the host too */
	if (!copy) {
		MessageBeep(MB_ICONEXCLAMATION);    /* no text on the clipboard */
	}
}

/* ---------------------------------------------------------- file hooks */

/* vbfiles.c reports through these.  Its text is in the DOS code page. */

static char g_line[160];                /* line being put together */
static unsigned g_line_n;
static char g_errors[900];              /* problems, for the final message */
static char g_last[160];                /* last progress line */

void vbf_print(int kind, const char *fmt, ...)
{
	char buf[300], *p;
	va_list ap;

	va_start(ap, fmt);
	vsprintf(buf, fmt, ap);
	va_end(ap);
	for (p = buf; *p; p++) {
		if (*p != '\n') {
			if (g_line_n < sizeof(g_line) - 1) {
				g_line[g_line_n++] = *p;
			}
			continue;
		}
		g_line[g_line_n] = '\0';
		g_line_n = 0;
		{
			char *l = g_line;

			if (!strncmp(l, "BOXCLIP: ", 8)) {
				l += 8;
			}
			while (*l == ' ') {
				l++;
			}
			OemToAnsi(l, l);
			if (kind == VBF_ERR) {
				if (strlen(g_errors) + strlen(l) + 2 < sizeof(g_errors)) {
					strcat(g_errors, l);
					strcat(g_errors, "\n");
				}
			} else if (*l) {
				strcpy(g_last, l);
				if (g_progress) {
					SetDlgItemText(g_progress, IDC_STATUS, l);
				}
			}
		}
	}
}

void vbf_poll(void)
{
	MSG m;

	while (PeekMessage(&m, 0, 0, 0, PM_REMOVE)) {
		if (!g_progress || !IsDialogMessage(g_progress, &m)) {
			TranslateMessage(&m);
			DispatchMessage(&m);
		}
	}
}

static wbuf_t g_fbufs[2];

uint32_t vbf_mem_alloc(uint32_t cb)
{
	unsigned k;

	for (k = 0; k < 2; k++) {
		if (!g_fbufs[k].h) {
			return wbuf_alloc(&g_fbufs[k], cb) ? 0 : g_fbufs[k].lin;
		}
	}
	return 0;
}

void __far *vbf_mem_ptr(uint32_t blk, uint32_t off)
{
	unsigned k;

	for (k = 0; k < 2; k++) {
		if (g_fbufs[k].h && g_fbufs[k].lin == blk) {
			return (void __far *)(g_fbufs[k].p + off);
		}
	}
	return 0;
}

void vbf_mem_free(uint32_t blk)
{
	unsigned k;

	for (k = 0; k < 2; k++) {
		if (blk && g_fbufs[k].h && g_fbufs[k].lin == blk) {
			wbuf_free(&g_fbufs[k]);
		}
	}
}

static void clear_messages(void)
{
	g_errors[0] = g_last[0] = '\0';
	g_line_n = 0;
}

/* --------------------------------------------------- files to the host */

static void end_offer(void)
{
	if (g_tx) {
		files_offer_end(g_tx, 0);
		g_tx = 0;
		if (g_show_icon) {
			show_title();
		}
	}
}

/* Puts files on the host clipboard.  names are Windows (ANSI) paths. */
static void offer_files(char **names, int n)
{
	vbfiles_opts_t o;
	int i;

	if (!g_connected || g_files_busy) {
		MessageBox(g_hwnd, "BOXCLIPW is not connected to the host right now.",
		           APP_TITLE, MB_OK | MB_ICONEXCLAMATION);
		return;
	}
	for (i = 0; i < n; i++) {
		AnsiToOem(names[i], names[i]);  /* file names are in the DOS code page */
	}
	end_offer();
	clear_messages();
	memset(&o, 0, sizeof(o));
	o.cp = g_cp_oem;
	o.quiet = 1;
	g_tx = files_offer(&g_s, &o, n, (const char *const *)names);
	if (!g_tx) {
		MessageBox(g_hwnd, g_errors[0] ? g_errors : "The files couldn't be offered to the host.",
		           APP_TITLE, MB_OK | MB_ICONEXCLAMATION);
		return;
	}
	g_offered_at = GetTickCount();      /* the host may echo our report */
	g_host_formats = g_host_all = 0;
	g_host_raw = 0;                     /* the host clipboard is ours now */
	if (g_show_icon) {
		show_title();                   /* "BoxClip (files)" until replaced */
	}
}

static void on_drop(HDROP drop)
{
	static char paths[32][80];
	char *names[32];
	UINT n = DragQueryFile(drop, (UINT)-1, NULL, 0), i, k = 0;

	for (i = 0; i < n && k < 32; i++) {
		if (DragQueryFile(drop, i, paths[k], sizeof(paths[k])) < sizeof(paths[k]) - 1) {
			names[k] = paths[k];
			k++;
		}
	}
	DragFinish(drop);
	if (k) {
		offer_files(names, (int)k);
	}
}

/* Makes path (OEM, "C:\\A\\B") the current drive and folder. */
static BOOL go_to_dir(const char *path)
{
	unsigned drives;

	if (path[0] && path[1] == ':') {
		_dos_setdrive((unsigned)((path[0] | 0x20) - 'a' + 1), &drives);
	}
	return chdir(path) == 0;
}

/* Creates path and any folders above it that are missing. */
static BOOL make_dirs(const char *path)
{
	char part[80];
	size_t i, n = strlen(path);

	if (n >= sizeof(part)) {
		return FALSE;
	}
	for (i = 0; i <= n; i++) {
		part[i] = path[i];
		if ((path[i] == '\\' || path[i] == '\0') && i > 0 && part[i - 1] != ':' &&
		    !(i == 2 && path[1] == ':')) {
			part[i] = '\0';
			if (access(part, 0) != 0) {
				mkdir(part);
			}
			part[i] = path[i];
		}
	}
	return access(path, 0) == 0;
}

/* Starts in the files folder or the last folder used, creating it again if
 * it went away.  Without one, the current folder stays. */
static void go_to_dest(void)
{
	if (g_dest[0] && !go_to_dir(g_dest) && make_dirs(g_dest)) {
		go_to_dir(g_dest);
	}
}

/* "Copy files to host...": the standard Open dialog, several files at once. */
static void choose_files(void)
{
	static char buf[1024];
	char *names[32], dir[80];
	OPENFILENAME ofn;
	static char paths[32][80];
	char *p, *q;
	int n = 0;

	buf[0] = '\0';
	memset(&ofn, 0, sizeof(ofn));
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = g_hwnd;
	ofn.lpstrFilter = "All Files (*.*)\0*.*\0";
	ofn.lpstrFile = buf;
	ofn.nMaxFile = sizeof(buf);
	ofn.lpstrTitle = "Copy Files to Host";
	if (g_dest[0]) {
		ofn.lpstrInitialDir = g_dest;
	}
	ofn.Flags = OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_PATHMUSTEXIST;
	if (!GetOpenFileName(&ofn)) {
		return;
	}
	/* One file: its full path.  Several: "DIR NAME1 NAME2 ...". */
	p = strchr(buf, ' ');
	if (!p) {
		names[n++] = buf;
	} else {
		*p++ = '\0';
		strncpy(dir, buf, sizeof(dir) - 2);
		dir[sizeof(dir) - 2] = '\0';
		if (dir[0] && dir[strlen(dir) - 1] != '\\') {
			strcat(dir, "\\");
		}
		while (*p && n < 32) {
			while (*p == ' ') {
				p++;
			}
			q = p;
			while (*p && *p != ' ') {
				p++;
			}
			if (*p) {
				*p++ = '\0';
			}
			if (*q && strlen(dir) + strlen(q) < sizeof(paths[0])) {
				strcpy(paths[n], dir);
				strcat(paths[n], q);
				names[n] = paths[n];
				n++;
			}
		}
	}
	if (n) {
		offer_files(names, n);
	}
}

/* "Copy whole folder to host": everything in the files folder (or the
 * last folder used), in one click.  Not for a drive's root, the Windows
 * folder or its SYSTEM folder. */
static BOOL folder_blocked(const char *dir)
{
	char win[80];
	size_t n = strlen(dir);

	if (!n || (n <= 3 && dir[1] == ':')) {
		return TRUE;                    /* none, or C:\ */
	}
	GetWindowsDirectory(win, sizeof(win));
	AnsiToOem(win, win);
	if (!stricmp(dir, win)) {
		return TRUE;
	}
	GetSystemDirectory(win, sizeof(win));
	AnsiToOem(win, win);
	return !stricmp(dir, win);
}

/* The menu item names the folder, and is greyed out where it may not go. */
static void update_folder_item(void)
{
	HMENU m = GetSystemMenu(g_hwnd, FALSE);
	char label[100], dir[80];

	if (g_dest[0]) {
		OemToAnsi(g_dest, dir);
		sprintf(label, "Copy &whole folder (%s) to host", dir);
	} else {
		strcpy(label, "Copy &whole folder to host");
	}
	ModifyMenu(m, IDM_SENDDIR, MF_BYCOMMAND | MF_STRING, IDM_SENDDIR, label);
	EnableMenuItem(m, IDM_SENDDIR, MF_BYCOMMAND |
	               (folder_blocked(g_dest) || g_files_busy ? MF_GRAYED : MF_ENABLED));
}

static void send_folder(void)
{
	struct find_t f;
	char spec[90], dir[80], msg[200];
	char *names[1];
	int n = 0;

	if (folder_blocked(g_dest)) {
		return;
	}
	sprintf(spec, "%s\\*.*", g_dest);
	if (_dos_findfirst(spec, _A_NORMAL | _A_RDONLY | _A_ARCH | _A_SUBDIR, &f) == 0) {
		do {
			if (strcmp(f.name, ".") && strcmp(f.name, "..")) {
				n++;
			}
		} while (_dos_findnext(&f) == 0);
	}
	OemToAnsi(g_dest, dir);
	if (n == 0) {
		sprintf(msg, "%s is empty: there is nothing to send.", dir);
		MessageBox(g_hwnd, msg, APP_TITLE, MB_OK | MB_ICONINFORMATION);
		return;
	}
	if (n > 32) {
		/* The host takes at most 32 items at the top; the folder itself is one. */
		sprintf(msg, "%s holds %d items, but at most 32 can be sent at once.\n\n"
		        "Send the folder itself, with everything in it, instead?", dir, n);
		if (MessageBox(g_hwnd, msg, APP_TITLE, MB_OKCANCEL | MB_ICONQUESTION) != IDOK) {
			return;
		}
		strcpy(spec, dir);
	} else {
		sprintf(spec, "%s\\*.*", dir);
	}
	names[0] = spec;
	offer_files(names, 1);
}

/* ------------------------------------------------- files from the host */

/* What the host offers, read before the folder picker opens: one row per
 * top-level item, folders with the totals of what is inside. */
#define MAX_ITEMS 48
typedef struct {
	char name[40];
	char shortn[13];
	BOOL fit, is_dir;
	unsigned long files, bytes;
} item_t;
static item_t g_items[MAX_ITEMS];
static unsigned g_nitems, g_more_items;

static void on_item(const char *name, const char *shortn, int fit, int depth,
                    int is_dir, uint32_t size)
{
	item_t *it;

	if (depth == 0) {
		if (g_nitems == MAX_ITEMS) {
			g_more_items++;
			return;
		}
		it = &g_items[g_nitems++];
		strncpy(it->name, name, sizeof(it->name) - 1);
		it->name[sizeof(it->name) - 1] = '\0';
		strcpy(it->shortn, shortn);
		it->fit = fit;
		it->is_dir = is_dir;
		it->files = is_dir ? 0 : 1;
		it->bytes = size;
	} else if (g_nitems && !g_more_items) {
		it = &g_items[g_nitems - 1];    /* inside the last folder */
		if (!is_dir) {
			it->files++;
			it->bytes += size;
		}
	}
}

static void fmt_size(char *out, unsigned long n)
{
	vbf_size(out, n);
}

static void fill_items(HWND dlg)
{
	static const int tabs[] = { 112, 172 };
	unsigned long files = 0, bytes = 0;
	char line[100], size[24];
	unsigned i;

	SendDlgItemMessage(dlg, IDC_ITEMS, LB_SETTABSTOPS, 2, (LPARAM)(LPINT)tabs);
	for (i = 0; i < g_nitems; i++) {
		item_t *it = &g_items[i];

		fmt_size(size, it->bytes);
		if (it->is_dir) {
			sprintf(line, "%s\\\t%lu file%s, %s", it->name, it->files,
			        it->files == 1 ? "" : "s", size);
		} else {
			sprintf(line, "%s\t%s", it->name, size);
		}
		if (!it->fit) {
			strcat(line, "\t-> ");
			strcat(line, it->shortn);
		}
		SendDlgItemMessage(dlg, IDC_ITEMS, LB_ADDSTRING, 0, (LPARAM)(LPSTR)line);
		files += it->files;
		bytes += it->bytes;
	}
	if (g_more_items) {
		sprintf(line, "... and %u more", g_more_items);
		SendDlgItemMessage(dlg, IDC_ITEMS, LB_ADDSTRING, 0, (LPARAM)(LPSTR)line);
	}
	fmt_size(size, bytes);
	sprintf(line, "%u item%s: %lu file%s, %s%s", g_nitems + g_more_items,
	        g_nitems + g_more_items == 1 ? "" : "s", files, files == 1 ? "" : "s", size,
	        g_more_items ? " (shown items only)" : "");
	SetDlgItemText(dlg, IDC_TOTAL, line);
}

/* A DOS 8.3 name with no characters DOS rejects. */
static BOOL valid_dos_name(const char *s)
{
	const char *dot = strchr(s, '.');
	size_t base = dot ? (size_t)(dot - s) : strlen(s);
	const char *p;

	if (base == 0 || base > 8 || (dot && (strlen(dot + 1) > 3 || strchr(dot + 1, '.')))) {
		return FALSE;
	}
	for (p = s; *p; p++) {
		if ((unsigned char)*p <= ' ' || strchr("\\/:*?\"<>|+=;,[]", *p)) {
			return FALSE;
		}
	}
	return !(dot && !dot[1]);
}

static char g_newname[16];

BOOL FAR PASCAL __export NewDirDlgProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
	(void)lp;
	switch (msg) {
	case WM_INITDIALOG:
		SendDlgItemMessage(dlg, IDC_NAME, EM_LIMITTEXT, 12, 0);
		return TRUE;
	case WM_COMMAND:
		if (wp == IDOK) {
			GetDlgItemText(dlg, IDC_NAME, g_newname, sizeof(g_newname));
			AnsiUpper(g_newname);
			if (!valid_dos_name(g_newname)) {
				MessageBox(dlg, "That isn't a valid DOS name.\n\n"
				           "Use up to 8 letters or digits, optionally a dot and up to 3 more, "
				           "with no spaces or \\ / : * ? \" < > | + = ; , [ ].",
				           "New Folder", MB_OK | MB_ICONEXCLAMATION);
				SetFocus(GetDlgItem(dlg, IDC_NAME));
				return TRUE;
			}
			EndDialog(dlg, TRUE);
			return TRUE;
		}
		if (wp == IDCANCEL) {
			EndDialog(dlg, FALSE);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

/* "New Folder...": makes it in the folder shown and goes into it. */
static void new_folder(HWND dlg)
{
	FARPROC proc = MakeProcInstance((FARPROC)NewDirDlgProc, g_inst);
	int ok = DialogBox(g_inst, MAKEINTRESOURCE(DLG_NEWDIR), dlg, (DLGPROC)proc);
	char oem[16], spec[24], msg[100];

	FreeProcInstance(proc);
	if (ok <= 0) {
		return;
	}
	strcpy(oem, g_newname);
	AnsiToOem(oem, oem);
	if (mkdir(oem) != 0) {
		sprintf(msg, "Couldn't create the folder %s.\n\nIt may already exist.", g_newname);
		MessageBox(dlg, msg, "New Folder", MB_OK | MB_ICONEXCLAMATION);
		return;
	}
	sprintf(spec, "%s\\*.*", oem);
	DlgDirList(dlg, spec, IDC_DIRS, IDC_PATH, DDL_DIRECTORY | DDL_DRIVES | DDL_EXCLUSIVE);
}

/* The folder picker: a list of folders and drives, File Manager style. */
BOOL FAR PASCAL __export FolderDlgProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
	char spec[96];

	(void)lp;
	switch (msg) {
	case WM_INITDIALOG:
		if (!g_pick_dir) {
			fill_items(dlg);
			/* One folder: paste it, or just what is inside it? */
			if (g_nitems == 1 && !g_more_items && g_items[0].is_dir) {
				char label[80];

				sprintf(label, "&Keep parent folder (%s\\)", g_items[0].shortn);
				SetDlgItemText(dlg, IDC_KEEPPARENT, label);
				CheckDlgButton(dlg, IDC_KEEPPARENT, 1);
			} else {
				ShowWindow(GetDlgItem(dlg, IDC_KEEPPARENT), SW_HIDE);
			}
		}
		strcpy(spec, "*.*");
		DlgDirList(dlg, spec, IDC_DIRS, IDC_PATH, DDL_DIRECTORY | DDL_DRIVES | DDL_EXCLUSIVE);
		return TRUE;

	case WM_COMMAND:
		switch (wp) {
		case IDC_DIRS:
			if (HIWORD(lp) == LBN_DBLCLK) {
				if (DlgDirSelect(dlg, spec, IDC_DIRS)) {
					strcat(spec, "*.*");
					DlgDirList(dlg, spec, IDC_DIRS, IDC_PATH,
					           DDL_DIRECTORY | DDL_DRIVES | DDL_EXCLUSIVE);
				}
			}
			return TRUE;
		case IDC_NEWDIR:
			new_folder(dlg);
			return TRUE;
		case IDOK:
			/* DlgDirList made the shown folder the current one. */
			if (!getcwd(g_dest, sizeof(g_dest) - 2)) {
				g_dest[0] = '\0';
			}
			g_keep_parent = g_pick_dir || !IsWindowVisible(GetDlgItem(dlg, IDC_KEEPPARENT)) ||
			                IsDlgButtonChecked(dlg, IDC_KEEPPARENT);
			EndDialog(dlg, g_dest[0] != '\0');
			return TRUE;
		case IDCANCEL:
			EndDialog(dlg, FALSE);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

BOOL FAR PASCAL __export ProgressDlgProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
	(void)dlg;
	(void)lp;
	if (msg == WM_INITDIALOG) {
		return TRUE;
	}
	if (msg == WM_COMMAND && wp == IDCANCEL) {
		g_files_cancel = 1;
		SetDlgItemText(dlg, IDC_STATUS, "Stopping...");
		return TRUE;
	}
	return FALSE;
}

/* An existing file: replace it? */
static int confirm_replace(const char *dospath)
{
	char msg[160], path[90];
	int r;

	strncpy(path, dospath, sizeof(path) - 1);
	path[sizeof(path) - 1] = '\0';
	OemToAnsi(path, path);
	sprintf(msg, "%s already exists.\n\nReplace it?", path);
	r = MessageBox(g_progress ? g_progress : g_hwnd, msg, APP_TITLE,
	               MB_YESNOCANCEL | MB_ICONQUESTION);
	if (r == IDCANCEL) {
		g_files_cancel = 1;             /* reported as "Stopped." */
	}
	return r == IDYES ? 1 : r == IDNO ? 0 : -1;
}

/* A transfer talks to the host directly: stop the background wait and keep
 * the timer out until end_busy(). */
static void begin_busy(void)
{
	uint32_t msg = 0, arg = 0;
	DWORD t0 = GetTickCount();

	end_offer();
	g_files_busy = TRUE;
	g_files_cancel = 0;
	shcl_wait_cancel(&g_s);
	while (!shcl_wait_done(&g_s) && GetTickCount() - t0 < 2000) {
	}
	if (shcl_wait_done(&g_s)) {
		shcl_wait_result(&g_s, &msg, &arg); /* a real message stays queued */
	}
	clear_messages();
}

static void end_busy(uint32_t formats)
{
	g_files_busy = FALSE;
	if (formats != g_host_raw && formats) {
		g_host_raw = formats;           /* the host clipboard changed meanwhile */
		formats &= SHCL_FMT_UNICODETEXT | SHCL_FMT_BITMAP | SHCL_FMT_HTML;
		if (formats) {
			take_host(formats);
		}
	}
	if (shcl_wait_start(&g_s) < 0) {
		disconnect("couldn't restart waiting after a file transfer", 0);
	}
}

static void show_result(int ok, const char *first)
{
	static char text[1200];

	strcpy(text, first);
	if (g_errors[0]) {
		strcat(text, "\n\n");
		strncat(text, g_errors, sizeof(text) - strlen(text) - 1);
	}
	MessageBox(g_hwnd, text, APP_TITLE, MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONEXCLAMATION));
}

static void receive_files(void)
{
	vbfiles_opts_t o;
	FARPROC proc;
	HCURSOR old;
	char dest[84];
	uint32_t formats;
	int ok, result;

	if (!g_connected || g_s.legacy) {
		MessageBox(g_hwnd, "BOXCLIPW is not connected to the host right now.",
		           APP_TITLE, MB_OK | MB_ICONEXCLAMATION);
		return;
	}
	if (g_tx) {
		MessageBox(g_hwnd,
		           "The host clipboard holds the files you copied from Windows.\n\n"
		           "Copy files or a folder in the host's file manager first.",
		           APP_TITLE, MB_OK | MB_ICONINFORMATION);
		return;
	}
	if (!(g_host_raw & SHCL_FMT_URI_LIST)) {
		MessageBox(g_hwnd,
		           "There are no files on the host clipboard.\n\n"
		           "Copy files or a folder in the host's file manager first.  "
		           "If you did, check that clipboard file transfers are on: "
		           "Devices > Shared Clipboard > File Transfers in the VM window.",
		           APP_TITLE, MB_OK | MB_ICONINFORMATION);
		return;
	}

	/* The folder picker starts in the files folder or the last one used
	 * (else the current one); the list of items is relative to it for the
	 * DOS names. */
	go_to_dest();

	/* First pass: just the list -- names and sizes, nothing copied. */
	old = SetCursor(LoadCursor(0, IDC_WAIT));
	begin_busy();
	g_nitems = g_more_items = 0;
	formats = g_host_raw;
	memset(&o, 0, sizeof(o));
	o.cp = g_cp_oem;
	o.list_only = 1;
	o.quiet = 1;
	o.brk = &g_files_cancel;
	o.formats = &formats;
	o.item = on_item;
	o.item_cp = g_cp_fonts;
	result = files_receive_on(&g_s, &o);
	end_busy(formats);
	SetCursor(old);
	if (result != FILES_OK) {
		show_result(0, "Couldn't get the list of files from the host.");
		return;
	}
	if (!g_nitems) {
		show_result(1, "The host clipboard's file list is empty.");
		return;
	}

	g_pick_dir = FALSE;
	proc = MakeProcInstance((FARPROC)FolderDlgProc, g_inst);
	ok = DialogBox(g_inst, MAKEINTRESOURCE(DLG_FOLDER), g_hwnd, (DLGPROC)proc);
	FreeProcInstance(proc);
	if (ok <= 0) {
		return;
	}
	strcpy(dest, g_dest);
	if (dest[strlen(dest) - 1] != '\\') {
		strcat(dest, "\\");
	}

	/* Second pass: the copy, with progress. */
	begin_busy();
	proc = MakeProcInstance((FARPROC)ProgressDlgProc, g_inst);
	g_progress = CreateDialog(g_inst, MAKEINTRESOURCE(DLG_PROGRESS), g_hwnd, (DLGPROC)proc);
	if (g_progress) {
		ShowWindow(g_progress, SW_SHOWNORMAL);
		UpdateWindow(g_progress);
	}
	formats = g_host_raw;
	memset(&o, 0, sizeof(o));
	o.cp = g_cp_oem;
	o.brk = &g_files_cancel;
	o.dest = dest;
	o.no_parent = !g_keep_parent;
	o.confirm = confirm_replace;
	o.formats = &formats;
	result = files_receive_on(&g_s, &o);
	if (g_progress) {
		DestroyWindow(g_progress);
		g_progress = 0;
	}
	FreeProcInstance(proc);
	end_busy(formats);

	show_result(result == FILES_OK && !g_errors[0],
	            g_files_cancel ? "Stopped." : g_last[0] ? g_last : "Done.");
}

/* "Files folder...": where the file dialogs start, saved in WIN.INI. */
static void choose_dir(void)
{
	char saved[80];
	FARPROC proc;
	int ok;

	GetProfileString("BOXCLIP", "FileDir", "", saved, sizeof(saved));
	if (saved[0] && !go_to_dir(saved) && make_dirs(saved)) {
		go_to_dir(saved);
	}
	g_pick_dir = TRUE;
	proc = MakeProcInstance((FARPROC)FolderDlgProc, g_inst);
	ok = DialogBox(g_inst, MAKEINTRESOURCE(DLG_PICKDIR), g_hwnd, (DLGPROC)proc);
	FreeProcInstance(proc);
	g_pick_dir = FALSE;
	if (ok > 0) {
		WriteProfileString("BOXCLIP", "FileDir", g_dest);
	}
}

/* ----------------------------------------------------------------- help */

/* The help text is the BOXHELP resource (boxhelp.txt): "#Topic" and
 * "##Subtopic" lines start sections; "@V" is the version. */
#define MAX_TOPICS 16
static struct {
	char title[32];
	int level;
	const char __far *start, __far *end;
} g_topics[MAX_TOPICS];
static int g_ntopics;
static HGLOBAL g_help_res;

static BOOL load_help(void)
{
	HRSRC r = FindResource(g_inst, "BOXHELP", "TEXT");
	const char __far *p, __far *e;
	DWORD size;

	g_ntopics = 0;
	if (!r || (g_help_res = LoadResource(g_inst, r)) == 0) {
		return FALSE;
	}
	size = SizeofResource(g_inst, r);
	p = (const char __far *)LockResource(g_help_res);
	if (!p) {
		FreeResource(g_help_res);
		return FALSE;
	}
	e = p + (size_t)size;
	while (p < e) {
		const char __far *nl = p, __far *line = p;

		while (nl < e && *nl != '\n') {
			nl++;
		}
		if (*p == '#' && g_ntopics < MAX_TOPICS) {
			int lv = 0, k = 0;

			while (p < nl && *p == '#') {
				p++;
				lv++;
			}
			while (p < nl && *p != '\r' && k < (int)sizeof(g_topics[0].title) - 1) {
				g_topics[g_ntopics].title[k++] = *p++;
			}
			g_topics[g_ntopics].title[k] = '\0';
			g_topics[g_ntopics].level = lv;
			g_topics[g_ntopics].start = nl < e ? nl + 1 : nl;
			if (g_ntopics) {
				g_topics[g_ntopics - 1].end = line;
			}
			g_ntopics++;
		}
		p = nl < e ? nl + 1 : nl;
	}
	if (g_ntopics) {
		g_topics[g_ntopics - 1].end = e;
	}
	return g_ntopics > 0;
}

static void show_topic(HWND dlg, int i)
{
	const char __far *p = g_topics[i].start, __far *e = g_topics[i].end;
	HGLOBAL h;
	char __far *out;
	size_t n = 0;

	h = GlobalAlloc(GMEM_MOVEABLE, (DWORD)(e - p) * 2 + 16);
	if (!h) {
		return;
	}
	out = (char __far *)GlobalLock(h);
	while (e > p && (e[-1] == '\n' || e[-1] == '\r')) {
		e--;                            /* blank lines before the next topic */
	}
	for (; p < e; p++) {
		if (*p == '\r') {
			continue;
		}
		if (*p == '\n') {
			out[n++] = '\r';
			out[n++] = '\n';
		} else if (*p == '@' && p + 1 < e && p[1] == 'V') {
			const char *v = APP_VERSION;

			while (*v) {
				out[n++] = *v++;
			}
			p++;
		} else {
			out[n++] = *p;
		}
	}
	out[n] = '\0';
	SetDlgItemText(dlg, IDC_HELPTEXT, out);
	GlobalUnlock(h);
	GlobalFree(h);
}

BOOL FAR PASCAL __export HelpDlgProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
	int i;

	switch (msg) {
	case WM_INITDIALOG:
		for (i = 0; i < g_ntopics; i++) {
			char line[40];

			sprintf(line, "%s%s", g_topics[i].level > 1 ? "     " : "", g_topics[i].title);
			SendDlgItemMessage(dlg, IDC_TOPICS, LB_ADDSTRING, 0, (LPARAM)(LPSTR)line);
		}
		SendDlgItemMessage(dlg, IDC_TOPICS, LB_SETCURSEL, 0, 0);
		show_topic(dlg, 0);
		return TRUE;
	case WM_COMMAND:
		if (wp == IDC_TOPICS && HIWORD(lp) == LBN_SELCHANGE) {
			i = (int)SendDlgItemMessage(dlg, IDC_TOPICS, LB_GETCURSEL, 0, 0);
			if (i >= 0 && i < g_ntopics) {
				show_topic(dlg, i);
			}
			return TRUE;
		}
		if (wp == IDOK || wp == IDCANCEL) {
			EndDialog(dlg, 0);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

static void show_help(void)
{
	FARPROC proc;

	if (!load_help()) {
		MessageBox(g_hwnd, "The help text is missing from BOXCLIPW.EXE.", APP_TITLE,
		           MB_OK | MB_ICONEXCLAMATION);
		return;
	}
	proc = MakeProcInstance((FARPROC)HelpDlgProc, g_inst);
	DialogBox(g_inst, MAKEINTRESOURCE(DLG_HELP), g_hwnd, (DLGPROC)proc);
	FreeProcInstance(proc);
	UnlockResource(g_help_res);
	FreeResource(g_help_res);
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

	case WM_QUERYOPEN:
		return 0;                       /* stay an icon */

	case WM_SYSCOMMAND:
		if (g_files_busy && (wp & 0xFFF0) < 0xF000) {
			MessageBeep(0);             /* wait until the files are pasted */
			return 0;
		}
		switch (wp & 0xFFF0) {
		case IDM_CONVERT + 0x10 * XL_CONVERT:
		case IDM_CONVERT + 0x10 * XL_STRIP:
		case IDM_CONVERT + 0x10 * XL_RAW:
			set_mode(((unsigned)(wp & 0xFFF0) - IDM_CONVERT) >> 4);
			return 0;
		case IDM_TEXTONLY:
			set_text_only(!g_text_only);
			return 0;
		case IDM_BASIC:
			if (g_xlmode != XL_RAW) {
				set_basic(!g_basic);
			}
			return 0;
		case IDM_PLAIN:
			make_plain();
			return 0;
		case IDM_STATUS:
			PostMessage(hwnd, WM_BOXCLIP_STATUS, 0, 0);
			return 0;
		case IDM_SENDDIR:
			if (!g_files_busy) {
				send_folder();
			}
			return 0;
		case IDM_SENDFILES:
			if (!g_files_busy) {
				choose_files();
			}
			return 0;
		case IDM_RECVFILES:
			if (!g_files_busy) {
				receive_files();
			}
			return 0;
		case IDM_FILEDIR:
			choose_dir();
			return 0;
		case IDM_HELP:
			show_help();
			return 0;
		}
		break;

	case WM_INITMENU:
		update_folder_item();
		break;
	case WM_DROPFILES:
		if (g_files_busy) {
			DragFinish((HDROP)wp);
		} else {
			on_drop((HDROP)wp);
		}
		return 0;

	case WM_DESTROYCLIPBOARD:
		g_own_real = FALSE;             /* someone else owns it now */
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

		if (g_files_busy) {
			return 0;                   /* the host link is busy with files */
		}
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

	case WM_BOXCLIP_STATUS: {
		static char buf[500];

		wsprintf(buf,
		         "Host connection: %s\n\n"
		         "Connected %u time(s), dropped %u time(s).\n"
		         "Last drop: %s (status %ld)\n"
		         "Last connect attempt: status %ld\n"
		         "Wait errors recovered: %u (last status %ld)\n\n"
		         "Protocol: %s\n"
		         "Characters not in code page %u: %s%s\n"
		         "Plain text only: %s",
		         (LPSTR)(g_connected ? "connected" : "not connected (retrying)"),
		         g_n_connects, g_n_drops, (LPSTR)g_drop_why, (long)g_drop_rc,
		         (long)g_connect_rc, g_n_wait_errors, (long)g_wait_rc,
		         (LPSTR)(g_connected ? (g_s.legacy ? "legacy" : "current") : "-"),
		         g_cpnum, (LPSTR)xl_mode_names[g_xlmode],
		         (LPSTR)(g_xlmode != XL_RAW && g_basic ? " (basic font characters)" : ""),
		         (LPSTR)(g_text_only ? "yes" : "no"));
		MessageBox(hwnd, buf, APP_TITLE " " APP_VERSION, MB_OK | MB_ICONINFORMATION);
		return 0;
	}

	case WM_ENDSESSION:
		/* Windows is exiting without destroying windows: release the host
		 * connection so BOXCLIP can use it in DOS afterwards. */
		if (wp) {
			disconnect("Windows exiting", 0);
		}
		return 0;

	case WM_DESTROY:
		KillTimer(hwnd, TIMER_ID);
		if (g_show_icon) {
			DragAcceptFiles(hwnd, FALSE);
		}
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
		           "BOXCLIPW " APP_VERSION " keeps the Windows clipboard in sync with "
		           "the VirtualBox host (text, formatted text and pictures).\n\n"
		           "Run these from File > Run, not a DOS box.\n\n"
		           "BOXCLIPW\tstart (add it to load= in WIN.INI)\n"
		           "BOXCLIPW /U\tunload\n"
		           "BOXCLIPW /S\tshow connection status\n\n"
		           "Click its icon for settings and file transfers; drop files on it to "
		           "put them on the host clipboard.  WIN.INI [BOXCLIP]: CodePage=1252,\n"
		           "Unicode=Convert|Strip|Raw, BasicChars=1|0, TextOnly=0|1, ShowIcon=0|1,\n"
		           "FileDir=C:\\CLIPBRD (where file dialogs start).",
		           APP_TITLE, MB_OK | MB_ICONINFORMATION);
		return 0;
	}

	if (has_switch(cmd, 'S')) {
		if (running) {
			PostMessage(running, WM_BOXCLIP_STATUS, 0, 0);
		} else {
			MessageBox(0, "BOXCLIPW is not running.", APP_TITLE, MB_OK | MB_ICONINFORMATION);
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
		MessageBox(0, "BOXCLIPW is already running.\n\n"
		           "Use BOXCLIPW /U to unload it.", APP_TITLE, MB_OK | MB_ICONINFORMATION);
		return 0;
	}
	g_inst = inst;
	cp = GetProfileInt("BOXCLIP", "CodePage", 1252);
	g_cp = cp_table((uint16_t)cp);
	if (!g_cp) {
		cp = 1252;
		g_cp = cp_table(1252);
	}
	g_cpnum = cp;
	g_cp_oem = cp_table((uint16_t)GetKBCodePage());
	if (!g_cp_oem) {
		g_cp_oem = cp_table(437);
	}
	/* Characters added to the Windows code pages after Windows 3.1 (the
	 * euro sign, and Z/z with caron in 1252) are in no Windows 3.1 font,
	 * so host text treats them as missing.  Bitmap fonts such as Notepad's
	 * System font have nothing at 0x80-0x9F at all. */
	{
		unsigned i;

		for (i = 0; i < 128; i++) {
			g_cp_fonts[i] = g_cp[i];
			g_cp_basic[i] = i < 0x20 ? 0 : g_cp[i];
		}
		g_cp_fonts[0x00] = 0;               /* 0x80: euro */
		if (cp == 1252) {
			g_cp_fonts[0x0E] = 0;           /* 0x8E: Z caron */
			g_cp_fonts[0x1E] = 0;           /* 0x9E: z caron */
		}
	}
	g_cf_rtf = RegisterClipboardFormat("Rich Text Format");
	{
		char mode[16];
		int m;

		GetProfileString("BOXCLIP", "Unicode", "Convert", mode, sizeof(mode));
		m = xl_parse_mode(mode);
		g_xlmode = m < 0 ? XL_CONVERT : (unsigned)m;
		rtf_xl_mode = g_xlmode;
	}
	g_text_only = GetProfileInt("BOXCLIP", "TextOnly", 0) != 0;
	g_basic = GetProfileInt("BOXCLIP", "BasicChars", 1) != 0;
	g_show_icon = GetProfileInt("BOXCLIP", "ShowIcon", 1) != 0;
	GetProfileString("BOXCLIP", "FileDir", "", g_dest, sizeof(g_dest));
	if (g_dest[0] && access(g_dest, 0) != 0 && !make_dirs(g_dest)) {
		g_dest[0] = '\0';              /* can't make it: use the current one */
	}

	memset(&wc, 0, sizeof(wc));
	wc.lpfnWndProc = AgentWndProc;
	wc.hInstance = inst;
	wc.hIcon = LoadIcon(inst, "BOXCLIPW");
	wc.hCursor = LoadCursor(0, IDC_ARROW);
	wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
	wc.lpszClassName = CLASS_NAME;
	if (!RegisterClass(&wc)) {
		return 1;
	}
	if (g_show_icon) {
		/* Lives as an icon; clicking it opens the settings menu. */
		if (!CreateWindow(CLASS_NAME, "BoxClip", WS_OVERLAPPEDWINDOW,
		                  CW_USEDEFAULT, 0, CW_USEDEFAULT, 0, 0, 0, inst, NULL)) {
			return 1;
		}
		build_menu();
		show_title();
		DragAcceptFiles(g_hwnd, TRUE);  /* files dropped on the icon */
		ShowWindow(g_hwnd, SW_SHOWMINNOACTIVE);
	} else if (!CreateWindow(CLASS_NAME, APP_TITLE, WS_OVERLAPPED, 0, 0, 0, 0,
	                         0, 0, inst, NULL)) {
		return 1;                       /* never shown: a hidden window */
	}

	while (GetMessage(&m, 0, 0, 0)) {
		TranslateMessage(&m);
		DispatchMessage(&m);
	}
	return (int)m.wParam;
}
