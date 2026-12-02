/*
 * BOXCLIP - platform layer for plain DOS (real mode / V86)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The device is found through the PCI BIOS, and the slot area lives in our
 * own data segment.  With a memory manager (EMM386, QEMM, or a Windows DOS
 * box) VDS gives its physical address and keeps it in place; without one,
 * linear == physical.
 */

#include <string.h>
#include <i86.h>
#include "vbox.h"

/* PCI configuration registers. */
#define PCI_CFG_COMMAND 0x04
#define PCI_CFG_BAR0    0x10

/* VDS: flag "don't allocate a bounce buffer, fail instead". */
#define VDS_NO_AUTO_ALLOC 0x04

/* Worst case: 15 bytes to align, up to VBOX_AREA_SIZE skipped to reach the
 * next page, then the area itself. */
static uint8_t area_pool[15 + VBOX_AREA_SIZE + VBOX_AREA_SIZE];

/* A TSR can point this at a pool in its resident part, and shrink the area
 * if it only uses the first request slot.  The pool must hold
 * 15 + 2 * plat_dos_area bytes (room to align the area inside one page). */
uint8_t __far *plat_dos_pool;
unsigned plat_dos_area = VBOX_AREA_SIZE;

uint32_t vbox_linear(const void __far *p)
{
	return ((uint32_t)FP_SEG(p) << 4) + FP_OFF(p);
}

void vbox_idle(void)
{
	union REGS r;

	/* Release time slice (Windows enhanced mode, OS/2, DESQview...).
	 * Harmless no-op under plain DOS. */
	r.w.ax = 0x1680;
	int86(0x2F, &r, &r);
}

static int pci_find_vmmdev(uint16_t *iobase)
{
	union REGS r;
	uint16_t busdev, command, bar;

	r.w.ax = 0xB101;                    /* PCI BIOS installation check */
	int86(0x1A, &r, &r);
	if (r.w.cflag || r.h.ah != 0) {
		return -1;
	}

	r.w.ax = 0xB102;                    /* find device */
	r.w.cx = VMMDEV_PCI_DEVICE;
	r.w.dx = VMMDEV_PCI_VENDOR;
	r.w.si = 0;
	int86(0x1A, &r, &r);
	if (r.w.cflag || r.h.ah != 0) {
		return -1;
	}
	busdev = r.w.bx;

	r.w.ax = 0xB109;                    /* read config word */
	r.w.bx = busdev;
	r.w.di = PCI_CFG_COMMAND;
	int86(0x1A, &r, &r);
	if (r.w.cflag || r.h.ah != 0) {
		return -1;
	}
	command = r.w.cx;
	if (!(command & 1)) {
		return -1;                      /* I/O decoding not enabled */
	}

	r.w.ax = 0xB109;
	r.w.bx = busdev;
	r.w.di = PCI_CFG_BAR0;
	int86(0x1A, &r, &r);
	if (r.w.cflag || r.h.ah != 0) {
		return -1;
	}
	bar = r.w.cx;
	if (!(bar & 1)) {
		return -1;                      /* not an I/O BAR */
	}

	*iobase = bar & 0xFFFC;
	return 0;
}

static bool vds_present(void)
{
	return (*(uint8_t __far *)MK_FP(0x40, 0x7B) & 0x20) != 0;
}

int plat_open(vbox_t *vb)
{
	uint8_t __far *area = plat_dos_pool ? plat_dos_pool : (uint8_t __far *)area_pool;
	uint32_t lin = vbox_linear(area);
	uint32_t start = (lin + 15) & ~15UL;
	uint32_t phys;

	if (pci_find_vmmdev(&vb->iobase)) {
		return -1;
	}

	/* Move to the next page if the area would straddle a page boundary,
	 * so it is physically contiguous however memory is mapped. */
	if ((start & 0xFFF) + plat_dos_area > 0x1000) {
		start = (start + 0xFFF) & ~0xFFFUL;
	}
	area += (unsigned)(start - lin);

	memset(vb->vds_dds, 0, sizeof(vb->vds_dds));
	vb->vds_locked = false;

	if (vds_present()) {
		union REGS r;
		struct SREGS s;
		uint8_t *dds = vb->vds_dds;

		*(uint32_t *)(dds + 0) = plat_dos_area;     /* region size */
		*(uint32_t *)(dds + 4) = FP_OFF(area);      /* offset */
		*(uint16_t *)(dds + 8) = FP_SEG(area);      /* segment */

		segread(&s);
		r.w.ax = 0x8103;                            /* lock DMA region */
		r.w.dx = VDS_NO_AUTO_ALLOC;
		r.w.di = (uint16_t)(uintptr_t)dds;
		s.es = s.ds;
		int86x(0x4B, &r, &r, &s);
		if (r.w.cflag) {
			return -1;
		}
		vb->vds_locked = true;
		phys = *(uint32_t *)(dds + 12);
	} else {
		phys = start;                   /* no memory manager */
	}

	plat_set_area(vb, area, phys);
	return 0;
}

void plat_close(vbox_t *vb)
{
	if (vb->vds_locked) {
		union REGS r;
		struct SREGS s;

		segread(&s);
		r.w.ax = 0x8104;                            /* unlock DMA region */
		r.w.dx = 0;
		r.w.di = (uint16_t)(uintptr_t)vb->vds_dds;
		s.es = s.ds;
		int86x(0x4B, &r, &r, &s);
		vb->vds_locked = false;
	}
}
