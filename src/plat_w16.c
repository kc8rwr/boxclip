/*
 * BOXCLIP - platform layer for Windows 3.x (protected mode)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A Windows program runs in protected mode, so the PCI BIOS and VDS -- both
 * real-mode interfaces -- are reached through DPMI's "simulate real mode
 * interrupt" (INT 31h/0300h), which Windows provides to applications.
 *
 * The slot area lives in conventional memory from GlobalDosAlloc, which has
 * both a selector (for us) and a real-mode segment (for VDS).  In enhanced
 * mode VDS locks it and gives its physical address -- the same thing VBADOS
 * relies on when its TSRs run under Windows.  In standard mode there is no
 * paging, so linear == physical.
 *
 * Data buffers are fixed global blocks, page-locked with DPMI 0600h so they
 * stay put while the host reads or writes them.
 */

#include <string.h>
#include <i86.h>
#include <windows.h>
#include "vbox.h"
#include "plat_w16.h"

#define PCI_CFG_COMMAND   0x04
#define PCI_CFG_BAR0      0x10
#define VDS_NO_AUTO_ALLOC 0x04

/* DPMI real-mode call structure (INT 31h/0300h). */
#pragma pack(push, 1)
typedef struct {
	uint32_t edi, esi, ebp, reserved, ebx, edx, ecx, eax;
	uint16_t flags, es, ds, fs, gs, ip, cs, sp, ss;
} rmregs_t;
#pragma pack(pop)

static rmregs_t rm;

/* Simulates a real-mode interrupt with the registers in rm.
 * Returns 0 on success (the DPMI call itself; check rm.flags for CF). */
static int rm_int(uint8_t intno)
{
	uint16_t off = (uint16_t)(uintptr_t)&rm;
	uint16_t fail = 0;
	uint16_t ax_in = 0x0300;
	uint16_t bx_in = intno;

	rm.ss = rm.sp = 0;                  /* let DPMI provide a stack */
	rm.flags = 0;
	_asm {
		push es
		push di
		push ds
		pop es
		mov di, off
		mov ax, ax_in
		mov bx, bx_in
		xor cx, cx
		int 31h
		sbb ax, ax
		mov fail, ax
		pop di
		pop es
	}
	return fail ? -1 : 0;
}

/* DPMI 0600h/0601h: lock or unlock a linear region. */
static int dpmi_lock(uint32_t lin, uint32_t cb, int lock)
{
	uint16_t fail = 0;
	uint16_t ax_in = lock ? 0x0600 : 0x0601;
	uint16_t bx_in = (uint16_t)(lin >> 16), cx_in = (uint16_t)lin;
	uint16_t si_in = (uint16_t)(cb >> 16), di_in = (uint16_t)cb;

	_asm {
		push si
		push di
		mov ax, ax_in
		mov bx, bx_in
		mov cx, cx_in
		mov si, si_in
		mov di, di_in
		int 31h
		sbb ax, ax
		mov fail, ax
		pop di
		pop si
	}
	return fail ? -1 : 0;
}

uint32_t vbox_linear(const void __far *p)
{
	return GetSelectorBase(FP_SEG(p)) + FP_OFF(p);
}

void vbox_idle(void)
{
	/* Calls finish within milliseconds; nothing useful to yield to while
	 * we hold the clipboard or are inside a message handler. */
}

int w16_enhanced_mode(void)
{
	return (GetWinFlags() & WF_ENHANCED) != 0;
}

static int pci_bios(uint16_t ax, uint16_t bx, uint16_t cx, uint16_t dx,
                    uint16_t si, uint16_t di)
{
	memset(&rm, 0, sizeof(rm));
	rm.eax = ax;
	rm.ebx = bx;
	rm.ecx = cx;
	rm.edx = dx;
	rm.esi = si;
	rm.edi = di;
	if (rm_int(0x1A)) {
		return -1;
	}
	if ((rm.flags & 1) || ((rm.eax >> 8) & 0xFF) != 0) {
		return -1;
	}
	return 0;
}

static int pci_find_vmmdev(uint16_t *iobase)
{
	uint16_t busdev, command, bar;

	if (pci_bios(0xB101, 0, 0, 0, 0, 0)) {              /* installation check */
		return -1;
	}
	if (pci_bios(0xB102, 0, VMMDEV_PCI_DEVICE, VMMDEV_PCI_VENDOR, 0, 0)) {
		return -1;
	}
	busdev = (uint16_t)rm.ebx;
	if (pci_bios(0xB109, busdev, 0, 0, 0, PCI_CFG_COMMAND)) {
		return -1;
	}
	command = (uint16_t)rm.ecx;
	if (!(command & 1)) {
		return -1;
	}
	if (pci_bios(0xB109, busdev, 0, 0, 0, PCI_CFG_BAR0)) {
		return -1;
	}
	bar = (uint16_t)rm.ecx;
	if (!(bar & 1)) {
		return -1;
	}
	*iobase = bar & 0xFFFC;
	return 0;
}

static int vds_call(uint16_t ax, uint16_t dx, uint16_t es, uint16_t di)
{
	memset(&rm, 0, sizeof(rm));
	rm.eax = ax;
	rm.edx = dx;
	rm.es = es;
	rm.edi = di;
	if (rm_int(0x4B)) {
		return -1;
	}
	return (rm.flags & 1) ? -1 : 0;
}

int plat_open(vbox_t *vb)
{
	DWORD blk;
	uint32_t base, start;
	uint16_t aoff;
	uint8_t __far *dds;
	uint32_t phys;

	if (pci_find_vmmdev(&vb->iobase)) {
		return -1;
	}

	/* Room to align the area inside one page, plus the VDS descriptor. */
	blk = GlobalDosAlloc(15 + 2 * VBOX_AREA_SIZE + 16);
	if (!blk) {
		return -1;
	}
	vb->dos_sel = LOWORD(blk);
	vb->dos_seg = HIWORD(blk);

	base = (uint32_t)vb->dos_seg << 4;
	start = (base + 15) & ~15UL;
	if ((start & 0xFFF) + VBOX_AREA_SIZE > 0x1000) {
		start = (start + 0xFFF) & ~0xFFFUL;
	}
	aoff = (uint16_t)(start - base);
	vb->dds_off = aoff + VBOX_AREA_SIZE;

	dds = (uint8_t __far *)MK_FP(vb->dos_sel, vb->dds_off);
	_fmemset(dds, 0, 16);
	*(uint32_t __far *)(dds + 0) = VBOX_AREA_SIZE;
	*(uint32_t __far *)(dds + 4) = aoff;
	*(uint16_t __far *)(dds + 8) = vb->dos_seg;

	vb->vds_locked = false;
	if (vds_call(0x8102, 0, 0, 0) == 0) {                     /* VDS present? */
		if (vds_call(0x8103, VDS_NO_AUTO_ALLOC, vb->dos_seg, vb->dds_off)) {
			GlobalDosFree(vb->dos_sel);
			vb->dos_sel = 0;
			return -1;
		}
		vb->vds_locked = true;
		phys = *(uint32_t __far *)(dds + 12);
	} else if (!w16_enhanced_mode()) {
		phys = start;                   /* standard mode: no paging */
	} else {
		/* Enhanced mode always provides VDS; without it we can't know the
		 * physical address. */
		GlobalDosFree(vb->dos_sel);
		vb->dos_sel = 0;
		return -1;
	}

	plat_set_area(vb, (uint8_t __far *)MK_FP(vb->dos_sel, aoff), phys);
	return 0;
}

void plat_close(vbox_t *vb)
{
	if (vb->vds_locked) {
		vds_call(0x8104, 0, vb->dos_seg, vb->dds_off);
		vb->vds_locked = false;
	}
	if (vb->dos_sel) {
		GlobalDosFree(vb->dos_sel);
		vb->dos_sel = 0;
	}
}

int wbuf_alloc(wbuf_t *b, uint32_t cb)
{
	memset(b, 0, sizeof(*b));
	if (cb == 0) {
		cb = 2;
	}
	b->h = GlobalAlloc(GMEM_FIXED | GMEM_ZEROINIT, cb);
	if (!b->h) {
		return -1;
	}
	b->p = (uint8_t __huge *)GlobalLock(b->h);
	if (!b->p) {
		GlobalFree(b->h);
		b->h = 0;
		return -1;
	}
	b->cb = cb;
	b->lin = vbox_linear(b->p);
	b->dpmi_locked = dpmi_lock(b->lin, cb, 1) == 0;
	return 0;
}

void wbuf_free(wbuf_t *b)
{
	if (!b->h) {
		return;
	}
	if (b->dpmi_locked) {
		dpmi_lock(b->lin, b->cb, 0);
	}
	GlobalUnlock(b->h);
	GlobalFree(b->h);
	memset(b, 0, sizeof(*b));
}
