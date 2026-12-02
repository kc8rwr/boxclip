/*
 * BOXCLIP - VirtualBox Shared Clipboard protocol (guest side)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Function numbers and parameter layouts follow VirtualBox's
 * include/VBox/HostServices/VBoxClipboardSvc.h and the host implementation in
 * src/VBox/HostServices/SharedClipboard (7.2.x).
 */

#include <stdio.h>
#include <string.h>
#include "shcl.h"

/* Guest functions (VBOX_SHCL_GUEST_FN_XXX). */
#define FN_MSG_OLD_GET_WAIT     1
#define FN_REPORT_FORMATS       2
#define FN_DATA_READ            3
#define FN_DATA_WRITE           4
#define FN_REPORT_FEATURES      6
#define FN_MSG_PEEK_NOWAIT      8
#define FN_MSG_PEEK_WAIT        9
#define FN_MSG_GET              10
#define FN_MSG_CANCEL           26

#define GF1_MUST_BE_ONE         0x8000000000000000ULL
#define HF_CONTEXT_ID           0x1ULL

/* Most parameters any message we might have to skip carries. */
#define SKIP_MAX_PARMS          8

static int32_t report_features(shcl_t *s, uint64_t features)
{
	hgcm_call_t __far *c;
	int32_t rc;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_REPORT_FEATURES, 2);
	parm_u64(c, 0, features);
	parm_u64(c, 1, GF1_MUST_BE_ONE);
	rc = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (rc < 0) {
		return rc;
	}
	/* A host that really handled the call clears the must-be-one bit. */
	if (parm_get_u64(c, 1) & GF1_MUST_BE_ONE) {
		return VERR_NOT_SUPPORTED;
	}
	s->host_features = parm_get_u64(c, 0);
	return VINF_SUCCESS;
}

int32_t shcl_open(shcl_t *s)
{
	return shcl_open_ex(s, SHCL_GF_CONTEXT_ID);
}

int32_t shcl_open_ex(shcl_t *s, uint64_t features)
{
	int32_t rc;

	memset(s, 0, sizeof(*s));
	rc = vbox_open(&s->vb);
	if (rc < 0) {
		return rc;
	}
	rc = vbox_hgcm_connect(&s->vb, "VBoxSharedClipboard", &s->client);
	if (rc < 0) {
		vbox_close(&s->vb);
		return rc;
	}
	s->connected = true;

	if (report_features(s, features) < 0 || !(s->host_features & HF_CONTEXT_ID)) {
		s->legacy = true;
	}
	return 0;
}

void shcl_close(shcl_t *s)
{
	unsigned long spins;

	if (!s->connected) {
		return;
	}
	if (s->waiting) {
		shcl_wait_cancel(s);
	}
	vbox_hgcm_disconnect(&s->vb, s->client);
	s->connected = false;

	/* Disconnecting completes any call still pending on the host.  The host
	 * writes into the slot when it does, so don't release it before then. */
	if (s->waiting) {
		for (spins = 0; spins < 100000UL && !vbox_call_done(&s->vb, VBOX_SLOT_WAIT); spins++) {
			vbox_idle();
		}
		s->waiting = false;
	}
	vbox_close(&s->vb);
}

const char *shcl_strerror(int32_t rc)
{
	static char buf[40];

	switch (rc) {
	case -1:
		return "VirtualBox guest device not found (not running in VirtualBox?)";
	case VERR_HGCM_SERVICE_NOT_FOUND:
		return "VirtualBox shared clipboard service not available";
	case VERR_RESOURCE_BUSY:
		return "another program is already connected to the shared clipboard";
	case VERR_ACCESS_DENIED:
		return "shared clipboard is off or one-way (VirtualBox: Devices > Shared Clipboard)";
	case VERR_TRY_AGAIN:
		return "host clipboard stayed busy (VirtualBox error -52); try again";
	case VERR_DEV_IO_ERROR:
		return "VirtualBox guest device did not answer";
	case VERR_NO_DATA:
	case VERR_SHCLPB_NO_DATA:
		return "no data in that format";
	case VERR_NOT_FOUND:
	case VERR_FILE_NOT_FOUND:
	case VERR_PATH_NOT_FOUND:
		return "not found on the host";
	case VERR_TIMEOUT:
		return "the host didn't answer in time";
	case VERR_CANCELLED:
		return "cancelled";
	default:
		sprintf(buf, "VirtualBox error %ld", (long)rc);
		return buf;
	}
}

int32_t shcl_report_formats(shcl_t *s, uint32_t formats)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_REPORT_FORMATS, 1);
	parm_u32(c, 0, formats);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcl_read(shcl_t *s, uint32_t format, uint32_t lin, uint32_t cb, uint32_t *needed)
{
	hgcm_call_t __far *c;
	int32_t rc;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_DATA_READ, 3);
	parm_u32(c, 0, format);
	parm_buf(c, 1, HGCM_PARM_LINADDR_OUT, lin, cb);
	parm_u32(c, 2, 0);
	rc = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (rc >= 0) {
		*needed = parm_get_u32(c, 2);
	}
	return rc;
}

int32_t shcl_read_phys(shcl_t *s, uint32_t format, uint32_t phys, uint32_t cb, uint32_t *needed)
{
	hgcm_call_t __far *c;
	hgcm_pagelist_t __far *pl;
	const unsigned off = HGCM_CALL_SIZE(3);
	int32_t rc;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_DATA_READ, 3);
	parm_u32(c, 0, format);
	/* For page lists the two dwords are "size" and "offset of the page
	 * list info within this request". */
	parm_buf(c, 1, HGCM_PARM_CONTIG_PAGELIST, off, cb);
	parm_u32(c, 2, 0);

	pl = (hgcm_pagelist_t __far *)((uint8_t __far *)c + off);
	pl->flags = HGCM_F_PARM_DIRECTION_FROM_HOST;
	pl->offFirstPage = (uint16_t)(phys & 0xFFF);
	pl->cPages = 1;
	pl->page = phys & ~0xFFFUL;
	c->hdr.hdr.size = off + sizeof(*pl);

	rc = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (rc >= 0) {
		*needed = parm_get_u32(c, 2);
	}
	return rc;
}

int32_t shcl_write(shcl_t *s, uint32_t format, uint32_t lin, uint32_t cb)
{
	hgcm_call_t __far *c;

	if (s->legacy) {
		c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_DATA_WRITE, 2);
		parm_u32(c, 0, format);
		parm_buf(c, 1, HGCM_PARM_LINADDR_IN, lin, cb);
	} else {
		c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_DATA_WRITE, 3);
		parm_u64(c, 0, s->context);
		parm_u32(c, 1, format);
		parm_buf(c, 2, HGCM_PARM_LINADDR_IN, lin, cb);
	}
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcl_wait_start(shcl_t *s)
{
	hgcm_call_t __far *c;
	int32_t rc;

	if (s->legacy) {
		c = vbox_call_init(&s->vb, VBOX_SLOT_WAIT, s->client, FN_MSG_OLD_GET_WAIT, 2);
		parm_u32(c, 0, 0);
		parm_u32(c, 1, 0);
	} else {
		c = vbox_call_init(&s->vb, VBOX_SLOT_WAIT, s->client, FN_MSG_PEEK_WAIT, 2);
		parm_u64(c, 0, 0);          /* no VM-restore check */
		parm_u32(c, 1, 0);
	}
	rc = vbox_call_start(&s->vb, VBOX_SLOT_WAIT);
	if (rc >= 0) {
		s->waiting = true;
	}
	return rc;
}

bool shcl_wait_done(shcl_t *s)
{
	return s->waiting && vbox_call_done(&s->vb, VBOX_SLOT_WAIT);
}

int32_t shcl_wait_result(shcl_t *s, uint32_t *msg, uint32_t *arg)
{
	hgcm_call_t __far *c = s->vb.slot[VBOX_SLOT_WAIT];
	int32_t rc = vbox_call_result(&s->vb, VBOX_SLOT_WAIT);

	s->waiting = false;
	if (rc < 0) {
		return rc;
	}
	/* Parameter 0 comes back as 64-bit for PEEK_WAIT and 32-bit for the
	 * legacy call; reading the low dword works for both. */
	*msg = parm_get_u32(c, 0);
	*arg = parm_get_u32(c, 1);
	return rc;
}

int32_t shcl_wait_cancel(shcl_t *s)
{
	vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_CANCEL, 0);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcl_peek(shcl_t *s, uint32_t *msg, uint32_t *cparms)
{
	hgcm_call_t __far *c;
	int32_t rc;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_PEEK_NOWAIT, 2);
	parm_u32(c, 0, 0);
	parm_u32(c, 1, 0);
	rc = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (rc >= 0) {
		*msg = parm_get_u32(c, 0);
		*cparms = parm_get_u32(c, 1);
	}
	return rc;
}

int32_t shcl_get_formats(shcl_t *s, uint32_t *formats)
{
	hgcm_call_t __far *c;
	int32_t rc;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, 2);
	parm_u32(c, 0, SHCL_MSG_FORMATS_REPORT);
	parm_u32(c, 1, 0);
	rc = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (rc >= 0) {
		*formats = parm_get_u32(c, 1);
	}
	return rc;
}

int32_t shcl_get_read_data(shcl_t *s, uint32_t *format)
{
	hgcm_call_t __far *c;
	int32_t rc;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, 2);
	parm_u64(c, 0, SHCL_MSG_READ_DATA_CID);
	parm_u32(c, 1, 0);
	rc = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (rc >= 0) {
		s->context = parm_get_u64(c, 0);
		*format = parm_get_u32(c, 1);
	}
	return rc;
}

int32_t shcl_skip(shcl_t *s, uint32_t msg, uint32_t cparms)
{
	hgcm_call_t __far *c;
	uint32_t sizes[SKIP_MAX_PARMS];
	uint32_t scratch = s->vb.scratch_lin;
	unsigned i;
	int32_t rc;

	if (cparms < 2 || cparms > SKIP_MAX_PARMS) {
		return VERR_NOT_SUPPORTED;
	}

	/* Peek again with room for the per-parameter size hints:
	 * ~4 = 32-bit value, ~8 = 64-bit value, anything else = buffer size. */
	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_PEEK_NOWAIT, 2 + cparms);
	for (i = 0; i < 2 + cparms; i++) {
		parm_u32(c, i, 0);
	}
	rc = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (rc < 0) {
		return rc;
	}
	if (parm_get_u32(c, 0) != msg) {
		return VINF_SUCCESS;            /* queue moved on; nothing to skip */
	}
	for (i = 0; i < cparms; i++) {
		sizes[i] = parm_get_u32(c, 2 + i);
	}

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, cparms);
	for (i = 0; i < cparms; i++) {
		uint32_t v = (i == 0) ? msg : 0;

		if (sizes[i] == ~4UL) {
			parm_u32(c, i, v);
		} else if (sizes[i] == ~8UL) {
			parm_u64(c, i, v);
		} else if (sizes[i] <= VBOX_SCRATCH_SIZE) {
			parm_buf(c, i, HGCM_PARM_LINADDR_OUT, scratch, VBOX_SCRATCH_SIZE);
		} else {
			return VERR_BUFFER_OVERFLOW;
		}
	}
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}
