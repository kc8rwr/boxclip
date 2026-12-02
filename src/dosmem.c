/*
 * BOXCLIP - DOS memory blocks addressed by linear address, DOS code page
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <i86.h>
#include "dosmem.h"

uint32_t dos_maxfree(void)
{
	union REGS r;

	r.h.ah = 0x48;
	r.w.bx = 0xFFFF;                    /* impossible request: returns max */
	int86(0x21, &r, &r);
	return (uint32_t)r.w.bx << 4;
}

uint32_t dos_alloc(uint32_t bytes)
{
	union REGS r;
	uint32_t paras = (bytes + 15) >> 4;

	if (paras == 0 || paras > 0xFFFFUL) {
		return 0;
	}
	r.h.ah = 0x48;
	r.w.bx = (uint16_t)paras;
	int86(0x21, &r, &r);
	if (r.w.cflag) {
		return 0;
	}
	return (uint32_t)r.w.ax << 4;
}

void dos_free(uint32_t lin)
{
	union REGS r;
	struct SREGS s;

	if (!lin) {
		return;
	}
	segread(&s);
	r.h.ah = 0x49;
	s.es = (uint16_t)(lin >> 4);
	int86x(0x21, &r, &r, &s);
}

void __far *lin_ptr(uint32_t lin)
{
	return MK_FP((uint16_t)(lin >> 4), (uint16_t)(lin & 15));
}

uint16_t dos_codepage(void)
{
	union REGS r;

	r.w.ax = 0x6601;                    /* get global code page */
	int86(0x21, &r, &r);
	if (r.w.cflag || r.w.bx == 0) {
		return 437;
	}
	return r.w.bx;
}
