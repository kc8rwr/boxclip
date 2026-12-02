/*
 * BOXCLIP - VirtualBox Shared Clipboard protocol (guest side)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Speaks the current ("context ID") protocol: report features on connect,
 * peek/get host messages, context IDs on data writes.  Falls back to the
 * legacy protocol (single blocking get-message call) on hosts that don't
 * know the feature report.  File transfers (VirtualBox 7.1+) are in
 * shcltx.c; a client that wants them opens with SHCL_GF_TRANSFERS.
 */

#ifndef SHCL_H
#define SHCL_H

#include <stdbool.h>
#include <stdint.h>
#include "vbox.h"

/* Formats (VBOX_SHCL_FMT_XXX). */
#define SHCL_FMT_UNICODETEXT    0x01UL      /* UTF-16LE, NUL terminated */
#define SHCL_FMT_BITMAP         0x02UL      /* DIB without file header */
#define SHCL_FMT_HTML           0x04UL
#define SHCL_FMT_URI_LIST       0x08UL

/* Host messages (VBOX_SHCL_HOST_MSG_XXX). */
#define SHCL_MSG_QUIT           1
#define SHCL_MSG_READ_DATA      2           /* legacy protocol */
#define SHCL_MSG_FORMATS_REPORT 3
#define SHCL_MSG_CANCELED       4
#define SHCL_MSG_READ_DATA_CID  5

/* Guest features (VBOX_SHCL_GF_XXX), first 64-bit word. */
#define SHCL_GF_CONTEXT_ID      0x1ULL
#define SHCL_GF_TRANSFERS       0x2ULL

/* Host features (VBOX_SHCL_HF_XXX). */
#define SHCL_HF_TRANSFERS       0x2ULL      /* VirtualBox 7.1 and later */

typedef struct {
	vbox_t   vb;
	uint32_t client;
	bool     connected;
	bool     legacy;            /* host lacks the context ID protocol */
	uint64_t host_features;
	bool     waiting;           /* a wait call is outstanding in VBOX_SLOT_WAIT */
	uint64_t context;           /* context ID of the last READ_DATA_CID */
} shcl_t;

/** Finds VMMDev, connects to the clipboard service, negotiates features.
 *  @returns 0 or a negative status (see shcl_strerror). */
int32_t shcl_open(shcl_t *s);

/** Like shcl_open, reporting the given guest features (SHCL_GF_XXX). */
int32_t shcl_open_ex(shcl_t *s, uint64_t features);

/** Cancels any wait and disconnects. */
void shcl_close(shcl_t *s);

/** Human readable message for an error from these functions. */
const char *shcl_strerror(int32_t rc);

/** Tells the host which formats the guest clipboard now offers. */
int32_t shcl_report_formats(shcl_t *s, uint32_t formats);

/** Reads host clipboard data.  *needed receives the real size; if it is larger
 *  than cb the call returns VINF_BUFFER_OVERFLOW and nothing was copied. */
int32_t shcl_read(shcl_t *s, uint32_t format, uint32_t lin, uint32_t cb, uint32_t *needed);

/** Like shcl_read, but into a physically contiguous buffer outside
 *  conventional memory (e.g. a locked XMS block), given by physical address. */
int32_t shcl_read_phys(shcl_t *s, uint32_t format, uint32_t phys, uint32_t cb, uint32_t *needed);

/** Answers a host data request (uses the context ID from shcl_get_read_data). */
int32_t shcl_write(shcl_t *s, uint32_t format, uint32_t lin, uint32_t cb);

/** Starts waiting for the next host message without blocking. */
int32_t shcl_wait_start(shcl_t *s);

/** True when the wait has finished (a message is ready, or it was cancelled). */
bool shcl_wait_done(shcl_t *s);

/** Collects a finished wait: the message ID and, for the context ID
 *  protocol, its parameter count (for the legacy protocol: its format mask). */
int32_t shcl_wait_result(shcl_t *s, uint32_t *msg, uint32_t *arg);

/** Cancels an outstanding wait (the wait then finishes with SHCL_MSG_CANCELED). */
int32_t shcl_wait_cancel(shcl_t *s);

/** Checks for a pending message without waiting (context ID protocol only).
 *  @returns VINF_SUCCESS with *msg set, or VERR_TRY_AGAIN if none. */
int32_t shcl_peek(shcl_t *s, uint32_t *msg, uint32_t *cparms);

/** Fetches a peeked SHCL_MSG_FORMATS_REPORT. */
int32_t shcl_get_formats(shcl_t *s, uint32_t *formats);

/** Fetches a peeked SHCL_MSG_READ_DATA_CID, remembering its context ID. */
int32_t shcl_get_read_data(shcl_t *s, uint32_t *format);

/** Removes a peeked message we don't handle from the host's queue. */
int32_t shcl_skip(shcl_t *s, uint32_t msg, uint32_t cparms);

#endif
