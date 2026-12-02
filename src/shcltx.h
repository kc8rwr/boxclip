/*
 * BOXCLIP - Shared Clipboard file transfers (guest side)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * VirtualBox 7.1 added file transfers to the shared clipboard.  The host
 * offers files with the format SHCL_FMT_URI_LIST; the guest then asks for a
 * transfer, and the two sides agree on it through status messages:
 *
 *   guest: status REQUESTED   -> host: status REQUESTED   (gives the ID)
 *   guest: status INITIALIZED -> host: status INITIALIZED (host read its list)
 *   guest: status STARTED     -> host: status STARTED
 *   guest: reads the root list, lists folders, opens/reads/closes files
 *   guest: status COMPLETED
 *
 * Every call carries the 64-bit context ID from the host's status message,
 * which holds the transfer ID.  Names on the wire are UTF-8, paths relative
 * to the transfer with '/' between parts.
 *
 * Follows include/VBox/HostServices/VBoxClipboardSvc.h and the host service
 * of VirtualBox 7.2.
 */

#ifndef SHCLTX_H
#define SHCLTX_H

#include <stdint.h>
#include "shcl.h"

/* Host messages (VBOX_SHCL_HOST_MSG_TRANSFER_XXX). */
#define SHCL_MSG_TRANSFER_STATUS    50
#define SHCL_MSG_ROOT_LIST_HDR_READ 51
#define SHCL_MSG_ROOT_LIST_ENTRY_READ 53
#define SHCL_MSG_LIST_OPEN          55
#define SHCL_MSG_LIST_CLOSE         56
#define SHCL_MSG_LIST_HDR_READ      57
#define SHCL_MSG_LIST_ENTRY_READ    59
#define SHCL_MSG_OBJ_OPEN           61
#define SHCL_MSG_OBJ_CLOSE          62
#define SHCL_MSG_OBJ_READ           63
#define SHCL_MSG_TRANSFER_CANCEL    65
#define SHCL_MSG_TRANSFER_ERROR     66

/* Reply types (VBOX_SHCL_TX_REPLYMSGTYPE_XXX). */
#define SHCL_REPLY_LIST_OPEN        2
#define SHCL_REPLY_LIST_CLOSE       3
#define SHCL_REPLY_OBJ_OPEN         4
#define SHCL_REPLY_OBJ_CLOSE        5

/* Transfer status (SHCLTRANSFERSTATUS_XXX). */
#define SHCL_TX_NONE            0
#define SHCL_TX_INITIALIZED     1
#define SHCL_TX_UNINITIALIZED   2
#define SHCL_TX_STARTED         3
#define SHCL_TX_COMPLETED       4
#define SHCL_TX_CANCELED        5
#define SHCL_TX_KILLED          6
#define SHCL_TX_ERROR           7
#define SHCL_TX_REQUESTED       8

/* Transfer direction as the host reports it (SHCLTRANSFERDIR_XXX). */
#define SHCL_TXDIR_FROM_REMOTE  1       /* guest -> host */
#define SHCL_TXDIR_TO_REMOTE    2       /* host -> guest */

/* File information (SHCLFSOBJINFO, 96 bytes): cbObject, cbAllocated, four
 * RTTIMESPECs (access, modification, change, birth), then the 48-byte
 * attributes starting with fMode. */
#define SHCL_FSINFO_SIZE        96
#define SHCL_FSINFO_SIZE_OFF    0       /* int64: size in bytes */
#define SHCL_FSINFO_MTIME_OFF   24      /* int64: nanoseconds since 1970 UTC */
#define SHCL_FSINFO_MODE_OFF    48      /* uint32: RTFS_TYPE_xxx | permissions */
#define SHCL_FS_TYPE_MASK       0xF000UL
#define SHCL_FS_TYPE_DIR        0x4000UL
#define SHCL_FS_TYPE_FILE       0x8000UL

/** Sends a transfer status (VBOX_SHCL_GUEST_FN_REPLY); ctx 0 with
 *  SHCL_TX_REQUESTED asks the host for a new host -> guest transfer. */
int32_t shcltx_reply_status(shcl_t *s, uint64_t ctx, uint32_t status, int32_t rc);

/** Fetches a peeked SHCL_MSG_TRANSFER_STATUS. */
int32_t shcltx_get_status(shcl_t *s, uint64_t *ctx, uint32_t *dir, uint32_t *status, int32_t *rc);

/** Number of top-level items in the transfer. */
int32_t shcltx_root_count(shcl_t *s, uint64_t ctx, uint32_t *count);

/** One top-level item: its name (UTF-8, into name/cbname at linear address
 *  name_lin) and SHCL_FSINFO_SIZE bytes of information at info_lin. */
int32_t shcltx_root_entry(shcl_t *s, uint64_t ctx, uint32_t index,
                          uint32_t name_lin, uint32_t cbname, uint32_t info_lin);

/** Opens a folder of the transfer (path relative, NUL terminated, at path_lin)
 *  for listing. */
int32_t shcltx_list_open(shcl_t *s, uint64_t ctx, uint32_t path_lin, uint32_t cbpath, uint64_t *handle);

/** Number of entries of an open folder. */
int32_t shcltx_list_count(shcl_t *s, uint64_t ctx, uint64_t handle, uint32_t *count);

/** Next entry of an open folder (same buffers as shcltx_root_entry). */
int32_t shcltx_list_entry(shcl_t *s, uint64_t ctx, uint64_t handle,
                          uint32_t name_lin, uint32_t cbname, uint32_t info_lin);

int32_t shcltx_list_close(shcl_t *s, uint64_t ctx, uint64_t handle);

/** Opens a file of the transfer for reading. */
int32_t shcltx_obj_open(shcl_t *s, uint64_t ctx, uint32_t path_lin, uint32_t cbpath, uint64_t *handle);

/** Reads up to cb bytes into buf_lin; *got receives the count (0 at end). */
int32_t shcltx_obj_read(shcl_t *s, uint64_t ctx, uint64_t handle, uint32_t buf_lin, uint32_t cb, uint32_t *got);

int32_t shcltx_obj_close(shcl_t *s, uint64_t ctx, uint64_t handle);

/* --- Guest -> host: the host asks, the guest answers ---
 * The host asks with a message (SHCL_MSG_xxx), fetched with one of the
 * shcltx_get_xxx calls, which return the request's context ID; the answer
 * must carry that same ID. */

/** Root list header request -> shcltx_root_count_write. */
int32_t shcltx_get_root_hdr_req(shcl_t *s, uint64_t *ctx);
int32_t shcltx_root_count_write(shcl_t *s, uint64_t ctx, uint32_t count);

/** Root list entry request -> shcltx_root_entry_write. */
int32_t shcltx_get_root_entry_req(shcl_t *s, uint64_t *ctx, uint32_t *index);
int32_t shcltx_root_entry_write(shcl_t *s, uint64_t ctx, uint32_t index,
                                uint32_t name_lin, uint32_t cbname, uint32_t info_lin);

/** Folder open request: the path goes into path_lin (cbpath bytes), the
 *  filter into filter_lin.  Answer with shcltx_reply_handle(LIST_OPEN). */
int32_t shcltx_get_list_open(shcl_t *s, uint64_t *ctx, uint32_t path_lin, uint32_t cbpath,
                             uint32_t filter_lin, uint32_t cbfilter);

/** File open request.  Answer with shcltx_reply_handle(OBJ_OPEN). */
int32_t shcltx_get_obj_open(shcl_t *s, uint64_t *ctx, uint32_t path_lin, uint32_t cbpath);

/** Requests that only carry a handle: SHCL_MSG_LIST_CLOSE, LIST_HDR_READ,
 *  LIST_ENTRY_READ, OBJ_CLOSE (and OBJ_READ, which also gives the size). */
int32_t shcltx_get_handle_req(shcl_t *s, uint32_t msg, uint64_t *ctx, uint64_t *handle);
int32_t shcltx_get_obj_read(shcl_t *s, uint64_t *ctx, uint64_t *handle, uint32_t *cb);

/** Answers an open/close request (type SHCL_REPLY_xxx) with a result and
 *  handle. */
int32_t shcltx_reply_handle(shcl_t *s, uint64_t ctx, uint32_t type, int32_t rc, uint64_t handle);

int32_t shcltx_list_hdr_write(shcl_t *s, uint64_t ctx, uint64_t handle, uint32_t count, uint64_t total);
int32_t shcltx_list_entry_write(shcl_t *s, uint64_t ctx, uint64_t handle,
                                uint32_t name_lin, uint32_t cbname, uint32_t info_lin);
int32_t shcltx_obj_write(shcl_t *s, uint64_t ctx, uint64_t handle, uint32_t buf_lin, uint32_t cb);

#endif
