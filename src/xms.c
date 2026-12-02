/*
 * BOXCLIP - XMS (HIMEM.SYS) extended memory
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <i86.h>
#include "xms.h"

static void (__far *xms_entry)(void);

#pragma pack(push, 1)
typedef struct {
	uint32_t length;
	uint16_t src_handle;
	uint32_t src_offset;
	uint16_t dst_handle;
	uint32_t dst_offset;            /* seg:off when the handle is 0 */
} xms_move_t;
#pragma pack(pop)

static xms_move_t xms_move;

/* Calls the XMS driver with AX = func << 8, DX and DS:SI as given.
 * Returns AX; BX and DX come back through the pointers. */
static uint16_t xms_call(uint8_t func, uint16_t dxin, uint16_t *bxout, uint16_t *dxout)
{
	uint16_t a = 0, b = 0, d = 0;
	uint16_t ax_in = (uint16_t)func << 8;
	void (__far *entry)(void) = xms_entry;
	uint16_t si_in = (uint16_t)(uintptr_t)&xms_move;

	_asm {
		push si
		mov ax, ax_in
		mov dx, dxin
		mov si, si_in
		xor bx, bx
		call dword ptr entry
		mov a, ax
		mov b, bx
		mov d, dx
		pop si
	}
	if (bxout) *bxout = b;
	if (dxout) *dxout = d;
	return a;
}

static int xms_init(void)
{
	union REGS r;
	struct SREGS s;

	if (xms_entry) {
		return 0;
	}
	r.w.ax = 0x4300;                    /* XMS installation check */
	int86(0x2F, &r, &r);
	if (r.h.al != 0x80) {
		return -1;
	}
	segread(&s);
	r.w.ax = 0x4310;                    /* get driver entry point */
	int86x(0x2F, &r, &r, &s);
	xms_entry = (void (__far *)(void))MK_FP(s.es, r.w.bx);
	return 0;
}

const char *xms_unusable_reason(void)
{
	union REGS r;

	/* Windows 3.x/9x enhanced mode. */
	r.w.ax = 0x1600;
	int86(0x2F, &r, &r);
	if (r.h.al != 0x00 && r.h.al != 0x80) {
		return "running under Windows";
	}
	/* Windows real/standard mode, DOS shell task switcher. */
	r.w.ax = 0x4680;
	int86(0x2F, &r, &r);
	if (r.w.ax == 0) {
		return "running under Windows or a task switcher";
	}
	/* OS/2 DOS box reports DOS 10.x/20.x. */
	r.h.ah = 0x30;
	r.h.al = 0;
	int86(0x21, &r, &r);
	if (r.h.al >= 10) {
		return "running under OS/2";
	}
	/* NT/2000/XP NTVDM: true version 5.50. */
	r.w.ax = 0x3306;
	r.w.bx = 0;
	int86(0x21, &r, &r);
	if (r.w.bx == 0x3205) {
		return "running under Windows NT";
	}
	/* DESQview. */
	r.w.ax = 0x2B01;
	r.w.cx = 0x4445;                    /* 'DE' */
	r.w.dx = 0x5351;                    /* 'SQ' */
	int86(0x21, &r, &r);
	if (r.h.al != 0xFF) {
		return "running under DESQview";
	}

	if (xms_init()) {
		return "no XMS driver (HIMEM.SYS) loaded";
	}
	return 0;
}

uint32_t xms_largest_free(void)
{
	uint16_t bx;
	uint16_t kb;

	if (xms_init()) {
		return 0;
	}
	kb = xms_call(0x08, 0, &bx, 0);     /* query free extended memory */
	return (uint32_t)kb * 1024UL;
}

int xms_alloc_locked(uint32_t bytes, uint16_t *handle, uint32_t *phys)
{
	uint32_t kb = (bytes + 1023) / 1024;
	uint16_t bx, dx, h;

	if (xms_init() || kb == 0 || kb > 0xFFFFUL) {
		return -1;
	}
	if (xms_call(0x09, (uint16_t)kb, &bx, &dx) != 1) {     /* allocate */
		return -1;
	}
	h = dx;
	if (xms_call(0x0C, h, &bx, &dx) != 1) {                /* lock */
		xms_call(0x0A, h, 0, 0);
		return -1;
	}
	*handle = h;
	*phys = ((uint32_t)dx << 16) | bx;
	return 0;
}

void xms_release(uint16_t handle)
{
	xms_call(0x0D, handle, 0, 0);       /* unlock */
	xms_call(0x0A, handle, 0, 0);       /* free */
}

int xms_copy_down(uint16_t handle, uint32_t offset, void __far *dst, uint32_t bytes)
{
	xms_move.length = (bytes + 1) & ~1UL;
	xms_move.src_handle = handle;
	xms_move.src_offset = offset;
	xms_move.dst_handle = 0;
	xms_move.dst_offset = ((uint32_t)FP_SEG(dst) << 16) | FP_OFF(dst);
	return xms_call(0x0B, 0, 0, 0) == 1 ? 0 : -1;          /* move */
}
