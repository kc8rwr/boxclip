/*
 * BOXCLIP - Shared Clipboard file transfers (guest side)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * See shcltx.h.  Parameter layouts are those of VBoxClipboardSvc.h.
 */

#include "shcltx.h"

/* Guest functions (VBOX_SHCL_GUEST_FN_XXX). */
#define FN_MSG_GET              10
#define FN_REPLY                11
#define FN_ROOT_LIST_HDR_READ   12
#define FN_ROOT_LIST_ENTRY_READ 14
#define FN_LIST_OPEN            16
#define FN_LIST_CLOSE           17
#define FN_LIST_HDR_READ        18
#define FN_LIST_ENTRY_READ      20
#define FN_OBJ_OPEN             22
#define FN_OBJ_CLOSE            23
#define FN_OBJ_READ             24
#define FN_ROOT_LIST_HDR_WRITE  13
#define FN_ROOT_LIST_ENTRY_WRITE 15
#define FN_LIST_HDR_WRITE       19
#define FN_LIST_ENTRY_WRITE     21
#define FN_OBJ_WRITE            25

#define REPLYTYPE_TRANSFER_STATUS   1
#define INFO_F_FSOBJINFO            1
#define OBJ_CF_ACCESS_READ          0x00001000UL

int32_t shcltx_reply_status(shcl_t *s, uint64_t ctx, uint32_t status, int32_t rc)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_REPLY, 5);
	parm_u64(c, 0, ctx);
	parm_u32(c, 1, REPLYTYPE_TRANSFER_STATUS);
	parm_u32(c, 2, (uint32_t)rc);
	parm_buf(c, 3, HGCM_PARM_LINADDR_IN, 0, 0);        /* no payload */
	parm_u32(c, 4, status);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_get_status(shcl_t *s, uint64_t *ctx, uint32_t *dir, uint32_t *status, int32_t *rc)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, 5);
	parm_u64(c, 0, SHCL_MSG_TRANSFER_STATUS);
	parm_u32(c, 1, 0);
	parm_u32(c, 2, 0);
	parm_u32(c, 3, 0);
	parm_u32(c, 4, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*ctx = parm_get_u64(c, 0);
		*dir = parm_get_u32(c, 1);
		*status = parm_get_u32(c, 2);
		*rc = (int32_t)parm_get_u32(c, 3);
	}
	return r;
}

int32_t shcltx_root_count(shcl_t *s, uint64_t ctx, uint32_t *count)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_ROOT_LIST_HDR_READ, 3);
	parm_u64(c, 0, ctx);
	parm_u32(c, 1, 0);
	parm_u64(c, 2, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*count = (uint32_t)parm_get_u64(c, 2);
	}
	return r;
}

static void entry_parms(hgcm_call_t __far *c, unsigned first,
                        uint32_t name_lin, uint32_t cbname, uint32_t info_lin)
{
	parm_buf(c, first, HGCM_PARM_LINADDR_OUT, name_lin, cbname);
	parm_u32(c, first + 1, SHCL_FSINFO_SIZE);
	parm_buf(c, first + 2, HGCM_PARM_LINADDR_OUT, info_lin, SHCL_FSINFO_SIZE);
}

int32_t shcltx_root_entry(shcl_t *s, uint64_t ctx, uint32_t index,
                          uint32_t name_lin, uint32_t cbname, uint32_t info_lin)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_ROOT_LIST_ENTRY_READ, 6);
	parm_u64(c, 0, ctx);
	parm_u32(c, 1, INFO_F_FSOBJINFO);
	parm_u64(c, 2, index);
	entry_parms(c, 3, name_lin, cbname, info_lin);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_list_open(shcl_t *s, uint64_t ctx, uint32_t path_lin, uint32_t cbpath, uint64_t *handle)
{
	static const char empty[1] = { 0 };     /* filter: none */
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_LIST_OPEN, 5);
	parm_u64(c, 0, ctx);
	parm_u32(c, 1, 0);
	parm_buf(c, 2, HGCM_PARM_LINADDR_IN, vbox_linear(empty), 1);
	parm_buf(c, 3, HGCM_PARM_LINADDR_IN, path_lin, cbpath);
	parm_u64(c, 4, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*handle = parm_get_u64(c, 4);
	}
	return r;
}

int32_t shcltx_list_count(shcl_t *s, uint64_t ctx, uint64_t handle, uint32_t *count)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_LIST_HDR_READ, 6);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, handle);
	parm_u32(c, 2, 0);
	parm_u32(c, 3, 0);
	parm_u64(c, 4, 0);
	parm_u64(c, 5, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*count = (uint32_t)parm_get_u64(c, 4);
	}
	return r;
}

int32_t shcltx_list_entry(shcl_t *s, uint64_t ctx, uint64_t handle,
                          uint32_t name_lin, uint32_t cbname, uint32_t info_lin)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_LIST_ENTRY_READ, 6);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, handle);
	parm_u32(c, 2, INFO_F_FSOBJINFO);
	entry_parms(c, 3, name_lin, cbname, info_lin);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_list_close(shcl_t *s, uint64_t ctx, uint64_t handle)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_LIST_CLOSE, 2);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, handle);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_obj_open(shcl_t *s, uint64_t ctx, uint32_t path_lin, uint32_t cbpath, uint64_t *handle)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_OBJ_OPEN, 4);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, 0);
	parm_buf(c, 2, HGCM_PARM_LINADDR_IN, path_lin, cbpath);
	parm_u32(c, 3, OBJ_CF_ACCESS_READ);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*handle = parm_get_u64(c, 1);
	}
	return r;
}

int32_t shcltx_obj_read(shcl_t *s, uint64_t ctx, uint64_t handle, uint32_t buf_lin, uint32_t cb, uint32_t *got)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_OBJ_READ, 6);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, handle);
	parm_u32(c, 2, cb);
	parm_buf(c, 3, HGCM_PARM_LINADDR_OUT, buf_lin, cb);
	parm_u32(c, 4, 0);
	parm_buf(c, 5, HGCM_PARM_LINADDR_OUT, 0, 0);        /* no checksum */
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*got = parm_get_u32(c, 2);
		if (*got > cb) {
			*got = cb;
		}
	}
	return r;
}

int32_t shcltx_obj_close(shcl_t *s, uint64_t ctx, uint64_t handle)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_OBJ_CLOSE, 2);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, handle);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

/* ------------------------------------------------- guest -> host side */

int32_t shcltx_get_root_hdr_req(shcl_t *s, uint64_t *ctx)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, 2);
	parm_u64(c, 0, SHCL_MSG_ROOT_LIST_HDR_READ);
	parm_u32(c, 1, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*ctx = parm_get_u64(c, 0);
	}
	return r;
}

int32_t shcltx_root_count_write(shcl_t *s, uint64_t ctx, uint32_t count)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_ROOT_LIST_HDR_WRITE, 3);
	parm_u64(c, 0, ctx);
	parm_u32(c, 1, 0);
	parm_u64(c, 2, count);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_get_root_entry_req(shcl_t *s, uint64_t *ctx, uint32_t *index)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, 3);
	parm_u64(c, 0, SHCL_MSG_ROOT_LIST_ENTRY_READ);
	parm_u32(c, 1, 0);
	parm_u64(c, 2, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*ctx = parm_get_u64(c, 0);
		*index = (uint32_t)parm_get_u64(c, 2);
	}
	return r;
}

static void entry_write_parms(hgcm_call_t __far *c, unsigned first,
                              uint32_t name_lin, uint32_t cbname, uint32_t info_lin)
{
	parm_buf(c, first, HGCM_PARM_LINADDR_IN, name_lin, cbname);
	parm_u32(c, first + 1, SHCL_FSINFO_SIZE);
	parm_buf(c, first + 2, HGCM_PARM_LINADDR_IN, info_lin, SHCL_FSINFO_SIZE);
}

int32_t shcltx_root_entry_write(shcl_t *s, uint64_t ctx, uint32_t index,
                                uint32_t name_lin, uint32_t cbname, uint32_t info_lin)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_ROOT_LIST_ENTRY_WRITE, 6);
	parm_u64(c, 0, ctx);
	parm_u32(c, 1, INFO_F_FSOBJINFO);
	parm_u64(c, 2, index);
	entry_write_parms(c, 3, name_lin, cbname, info_lin);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_get_list_open(shcl_t *s, uint64_t *ctx, uint32_t path_lin, uint32_t cbpath,
                             uint32_t filter_lin, uint32_t cbfilter)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, 5);
	parm_u64(c, 0, SHCL_MSG_LIST_OPEN);
	parm_u32(c, 1, 0);
	parm_buf(c, 2, HGCM_PARM_LINADDR_OUT, filter_lin, cbfilter);
	parm_buf(c, 3, HGCM_PARM_LINADDR_OUT, path_lin, cbpath);
	parm_u64(c, 4, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*ctx = parm_get_u64(c, 0);
	}
	return r;
}

int32_t shcltx_get_obj_open(shcl_t *s, uint64_t *ctx, uint32_t path_lin, uint32_t cbpath)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, 4);
	parm_u64(c, 0, SHCL_MSG_OBJ_OPEN);
	parm_u64(c, 1, 0);
	parm_buf(c, 2, HGCM_PARM_LINADDR_OUT, path_lin, cbpath);
	parm_u32(c, 3, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*ctx = parm_get_u64(c, 0);
	}
	return r;
}

int32_t shcltx_get_handle_req(shcl_t *s, uint32_t msg, uint64_t *ctx, uint64_t *handle)
{
	hgcm_call_t __far *c;
	unsigned n = (msg == SHCL_MSG_LIST_HDR_READ || msg == SHCL_MSG_LIST_ENTRY_READ) ? 3 : 2;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, n);
	parm_u64(c, 0, msg);
	parm_u64(c, 1, 0);
	if (n == 3) {
		parm_u32(c, 2, 0);              /* flags / info flags */
	}
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*ctx = parm_get_u64(c, 0);
		*handle = parm_get_u64(c, 1);
	}
	return r;
}

int32_t shcltx_get_obj_read(shcl_t *s, uint64_t *ctx, uint64_t *handle, uint32_t *cb)
{
	hgcm_call_t __far *c;
	int32_t r;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_MSG_GET, 4);
	parm_u64(c, 0, SHCL_MSG_OBJ_READ);
	parm_u64(c, 1, 0);
	parm_u32(c, 2, 0);
	parm_u32(c, 3, 0);
	r = vbox_call(&s->vb, VBOX_SLOT_CALL);
	if (r >= 0) {
		*ctx = parm_get_u64(c, 0);
		*handle = parm_get_u64(c, 1);
		*cb = parm_get_u32(c, 2);
	}
	return r;
}

int32_t shcltx_reply_handle(shcl_t *s, uint64_t ctx, uint32_t type, int32_t rc, uint64_t handle)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_REPLY, 5);
	parm_u64(c, 0, ctx);
	parm_u32(c, 1, type);
	parm_u32(c, 2, (uint32_t)rc);
	parm_buf(c, 3, HGCM_PARM_LINADDR_IN, 0, 0);
	parm_u64(c, 4, handle);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_list_hdr_write(shcl_t *s, uint64_t ctx, uint64_t handle, uint32_t count, uint64_t total)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_LIST_HDR_WRITE, 6);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, handle);
	parm_u32(c, 2, 0);
	parm_u32(c, 3, 0);
	parm_u64(c, 4, count);
	parm_u64(c, 5, total);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_list_entry_write(shcl_t *s, uint64_t ctx, uint64_t handle,
                                uint32_t name_lin, uint32_t cbname, uint32_t info_lin)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_LIST_ENTRY_WRITE, 6);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, handle);
	parm_u32(c, 2, INFO_F_FSOBJINFO);
	entry_write_parms(c, 3, name_lin, cbname, info_lin);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}

int32_t shcltx_obj_write(shcl_t *s, uint64_t ctx, uint64_t handle, uint32_t buf_lin, uint32_t cb)
{
	hgcm_call_t __far *c;

	c = vbox_call_init(&s->vb, VBOX_SLOT_CALL, s->client, FN_OBJ_WRITE, 6);
	parm_u64(c, 0, ctx);
	parm_u64(c, 1, handle);
	parm_u32(c, 2, cb);
	parm_buf(c, 3, HGCM_PARM_LINADDR_IN, buf_lin, cb);
	parm_u32(c, 4, 0);
	parm_buf(c, 5, HGCM_PARM_LINADDR_IN, 0, 0);
	return vbox_call(&s->vb, VBOX_SLOT_CALL);
}
