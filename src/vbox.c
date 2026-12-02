/*
 * VBCLIP - VMMDev transport and HGCM calls
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <string.h>
#include <i86.h>
#include "vbox.h"

/* PCI configuration registers. */
#define PCI_CFG_COMMAND 0x04
#define PCI_CFG_BAR0    0x10

/* VDS: flag "don't allocate a bounce buffer, fail instead". */
#define VDS_NO_AUTO_ALLOC 0x04

/* Both slots must sit inside one 4K page so that they are physically
 * contiguous no matter how the memory manager has mapped things. */
#define SLOT_AREA (2 * VBOX_SLOT_SIZE)
/* Worst case: 15 bytes to align, up to SLOT_AREA skipped to reach the next
 * page, then the slots themselves. */
static uint8_t slot_pool[15 + SLOT_AREA + SLOT_AREA];

/* 32-bit OUT to the request port.  Splits the address over BX:AX because
 * this is 16-bit code; EAX is preserved. */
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

static int lock_slots(vbox_t *vb)
{
	uint8_t __far *pool = (uint8_t __far *)slot_pool;
	uint32_t lin = vbox_linear(pool);
	uint32_t start = (lin + 15) & ~15UL;
	uint32_t phys;

	/* Move to the next page if the slots would straddle a page boundary. */
	if ((start & 0xFFF) + SLOT_AREA > 0x1000) {
		start = (start + 0xFFF) & ~0xFFFUL;
	}
	pool += (unsigned)(start - lin);

	memset(vb->vds_dds, 0, sizeof(vb->vds_dds));
	vb->vds_locked = false;

	if (vds_present()) {
		union REGS r;
		struct SREGS s;
		uint8_t *dds = vb->vds_dds;

		*(uint32_t *)(dds + 0) = SLOT_AREA;         /* region size */
		*(uint32_t *)(dds + 4) = FP_OFF(pool);      /* offset */
		*(uint16_t *)(dds + 8) = FP_SEG(pool);      /* segment */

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
		/* No memory manager: linear == physical. */
		phys = start;
	}

	vb->slot[0] = pool;
	vb->slot[1] = pool + VBOX_SLOT_SIZE;
	vb->slot_phys[0] = phys;
	vb->slot_phys[1] = phys + VBOX_SLOT_SIZE;
	return 0;
}

void vbox_close(vbox_t *vb)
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

static void init_req(vbox_t *vb, int slot, uint32_t type, unsigned size)
{
	vmmdev_hdr_t __far *h = vb->slot[slot];

	_fmemset(h, 0, size);
	h->size = size;
	h->version = VMMDEV_REQUEST_HEADER_VERSION;
	h->requestType = type;
	h->rc = VERR_DEV_IO_ERROR;          /* stays this way if nobody answers */
}

static void submit(vbox_t *vb, int slot)
{
	uint32_t phys = vb->slot_phys[slot];

	out_request(vb->iobase, (uint16_t)(phys >> 16), (uint16_t)phys);
}

int32_t vbox_open(vbox_t *vb)
{
	vmmdev_guest_info_t __far *gi;

	memset(vb, 0, sizeof(*vb));
	if (pci_find_vmmdev(&vb->iobase)) {
		return -1;
	}
	if (lock_slots(vb)) {
		return -1;
	}

	/* VMMDev refuses HGCM requests until a guest has reported in.  VBMOUSE
	 * normally did this already; repeating it with the same values is a
	 * no-op on the host. */
	init_req(vb, VBOX_SLOT_CALL, VMMDEVREQ_REPORT_GUEST_INFO, sizeof(*gi));
	gi = vb->slot[VBOX_SLOT_CALL];
	gi->interfaceVersion = VMMDEV_VERSION;
	gi->osType = VBOXOSTYPE_DOS;
	submit(vb, VBOX_SLOT_CALL);
	if (gi->hdr.rc < 0) {
		int32_t rc = gi->hdr.rc;
		vbox_close(vb);
		return rc;
	}
	return 0;
}

bool vbox_call_done(vbox_t *vb, int slot)
{
	hgcm_hdr_t __far *h = vb->slot[slot];
	volatile uint32_t __far *flags = &h->flags;

	return (*flags & HGCM_REQ_DONE) != 0;
}

static int32_t run(vbox_t *vb, int slot)
{
	hgcm_hdr_t __far *h = vb->slot[slot];

	submit(vb, slot);
	if (h->hdr.rc < 0) {
		return h->hdr.rc;
	}
	if (h->hdr.rc == VINF_HGCM_ASYNC_EXECUTE) {
		while (!vbox_call_done(vb, slot)) {
			vbox_idle();
		}
	}
	return h->result;
}

int32_t vbox_hgcm_connect(vbox_t *vb, const char *service, uint32_t *client_id)
{
	hgcm_connect_t __far *c = vb->slot[VBOX_SLOT_CALL];
	int32_t rc;

	init_req(vb, VBOX_SLOT_CALL, VMMDEVREQ_HGCM_CONNECT, sizeof(*c));
	c->locType = HGCM_LOC_LOCALHOST_EXISTING;
	_fstrncpy(c->locName, service, sizeof(c->locName) - 1);
	rc = run(vb, VBOX_SLOT_CALL);
	if (rc >= 0) {
		*client_id = c->clientId;
	}
	return rc;
}

int32_t vbox_hgcm_disconnect(vbox_t *vb, uint32_t client_id)
{
	hgcm_disconnect_t __far *d = vb->slot[VBOX_SLOT_CALL];

	init_req(vb, VBOX_SLOT_CALL, VMMDEVREQ_HGCM_DISCONNECT, sizeof(*d));
	d->clientId = client_id;
	return run(vb, VBOX_SLOT_CALL);
}

hgcm_call_t __far *vbox_call_init(vbox_t *vb, int slot, uint32_t client_id,
                                  uint32_t function, unsigned nparms)
{
	hgcm_call_t __far *c = vb->slot[slot];

	init_req(vb, slot, VMMDEVREQ_HGCM_CALL32, HGCM_CALL_SIZE(nparms));
	c->clientId = client_id;
	c->function = function;
	c->cParms = nparms;
	return c;
}

int32_t vbox_call(vbox_t *vb, int slot)
{
	return run(vb, slot);
}

int32_t vbox_call_start(vbox_t *vb, int slot)
{
	hgcm_hdr_t __far *h = vb->slot[slot];

	submit(vb, slot);
	if (h->hdr.rc < 0) {
		h->flags |= HGCM_REQ_DONE;      /* never started; don't let anyone wait on it */
		return h->hdr.rc;
	}
	if (h->hdr.rc != VINF_HGCM_ASYNC_EXECUTE) {
		/* Completed synchronously; make sure pollers see it as finished. */
		h->flags |= HGCM_REQ_DONE;
		return VINF_SUCCESS;
	}
	return vbox_call_done(vb, slot) ? VINF_SUCCESS : VINF_HGCM_ASYNC_EXECUTE;
}

int32_t vbox_call_result(vbox_t *vb, int slot)
{
	hgcm_hdr_t __far *h = vb->slot[slot];

	return h->result;
}

void parm_u32(hgcm_call_t __far *c, unsigned i, uint32_t v)
{
	c->parms[i].type = HGCM_PARM_32BIT;
	c->parms[i].u.value64 = 0;
	c->parms[i].u.value32 = v;
}

void parm_u64(hgcm_call_t __far *c, unsigned i, uint64_t v)
{
	c->parms[i].type = HGCM_PARM_64BIT;
	c->parms[i].u.value64 = v;
}

void parm_buf(hgcm_call_t __far *c, unsigned i, uint32_t type, uint32_t lin, uint32_t cb)
{
	c->parms[i].type = type;
	c->parms[i].u.ptr.cb = cb;
	c->parms[i].u.ptr.linAddr = lin;
}

uint32_t parm_get_u32(hgcm_call_t __far *c, unsigned i)
{
	return c->parms[i].u.value32;
}

uint64_t parm_get_u64(hgcm_call_t __far *c, unsigned i)
{
	return c->parms[i].u.value64;
}
