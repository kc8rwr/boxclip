/*
 * BOXCLIP - the Windows clipboard from a DOS box (INT 2Fh/17xxh)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Windows 3.x enhanced mode lets DOS programs use the clipboard through
 * INT 2Fh functions 1700h-1708h (Microsoft KB Q67675).  We use CF_OEMTEXT:
 * text in the DOS box's code page, which Windows converts to and from
 * CF_TEXT for Windows programs.
 */

#include <i86.h>
#include "dosmem.h"
#include "winclip.h"

#define CF_OEMTEXT 7

static int enhanced_windows(void)
{
	union REGS r;

	r.w.ax = 0x1600;
	int86(0x2F, &r, &r);
	return r.h.al != 0x00 && r.h.al != 0x80;
}

int winclip_available(void)
{
	union REGS r;

	if (!enhanced_windows()) {
		return 0;
	}
	r.w.ax = 0x1700;                    /* identify WinOldAp */
	int86(0x2F, &r, &r);
	return r.w.ax != 0x1700;
}

static int wc_open(void)
{
	union REGS r;

	r.w.ax = 0x1701;
	int86(0x2F, &r, &r);
	return r.w.ax != 0;
}

static void wc_close(void)
{
	union REGS r;

	r.w.ax = 0x1708;
	int86(0x2F, &r, &r);
}

int winclip_put_text(uint32_t lin, uint32_t len)
{
	union REGS r;
	struct SREGS s;
	void __far *p = lin_ptr(lin);
	int ok;

	if (!wc_open()) {
		return -1;
	}
	r.w.ax = 0x1702;                    /* empty */
	int86(0x2F, &r, &r);

	segread(&s);
	r.w.ax = 0x1703;                    /* set data */
	r.w.dx = CF_OEMTEXT;
	s.es = FP_SEG(p);
	r.w.bx = FP_OFF(p);
	r.w.si = (uint16_t)((len + 1) >> 16);
	r.w.cx = (uint16_t)(len + 1);
	int86x(0x2F, &r, &r, &s);
	ok = r.w.ax != 0;

	wc_close();
	return ok ? 0 : -1;
}

uint32_t winclip_text_size(void)
{
	union REGS r;
	uint32_t size;

	if (!wc_open()) {
		return 0;
	}
	r.w.ax = 0x1704;                    /* get data size */
	r.w.dx = CF_OEMTEXT;
	int86(0x2F, &r, &r);
	size = ((uint32_t)r.w.dx << 16) | r.w.ax;
	wc_close();
	return size;
}

int winclip_get_text(uint32_t lin)
{
	union REGS r;
	struct SREGS s;
	void __far *p = lin_ptr(lin);
	int ok;

	if (!wc_open()) {
		return -1;
	}
	segread(&s);
	r.w.ax = 0x1705;                    /* get data */
	r.w.dx = CF_OEMTEXT;
	s.es = FP_SEG(p);
	r.w.bx = FP_OFF(p);
	int86x(0x2F, &r, &r, &s);
	ok = r.w.ax != 0;
	wc_close();
	return ok ? 0 : -1;
}
