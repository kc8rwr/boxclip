/*
 * BOXCLIP - VMMDev transport and HGCM calls
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <string.h>
#include "vbox.h"

/* 32-bit OUT to the request port.  Splits the address over BX:AX because
 * this is 16-bit code; EAX is preserved.  Adapted from vbox_send_request in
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

void plat_set_area(vbox_t *vb, uint8_t __far *area, uint32_t phys)
{
	vb->slot[0] = area;
	vb->slot[1] = area + VBOX_SLOT_SIZE;
	vb->slot_phys[0] = phys;
	vb->slot_phys[1] = phys + VBOX_SLOT_SIZE;
	vb->scratch = area + 2 * VBOX_SLOT_SIZE;
	vb->scratch_lin = vbox_linear(vb->scratch);
}

void vbox_close(vbox_t *vb)
{
	plat_close(vb);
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
	if (plat_open(vb)) {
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

#define VBOX_SPIN 200000UL

static int32_t run(vbox_t *vb, int slot)
{
	hgcm_hdr_t __far *h = vb->slot[slot];

	submit(vb, slot);
	if (h->hdr.rc < 0) {
		return h->hdr.rc;
	}
	if (h->hdr.rc == VINF_HGCM_ASYNC_EXECUTE) {
		unsigned long spin = 0;

		/* Most calls finish within microseconds.  Spin for a while before
		 * yielding: under Windows, giving up the time slice can cost a
		 * whole timer tick per call, which dominates bulk transfers. */
		while (!vbox_call_done(vb, slot)) {
			if (++spin > VBOX_SPIN) {
				vbox_idle();
			}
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
