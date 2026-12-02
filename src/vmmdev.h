/*
 * BOXCLIP - VirtualBox VMMDev / HGCM wire definitions
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Only what BOXCLIP needs.  Layouts and values follow VirtualBox's
 * include/VBox/VMMDev.h, VMMDevCoreTypes.h, HostServices/VBoxClipboardSvc.h
 * and iprt/err.h (checked against VirtualBox 7.2.x sources).
 */

#ifndef VMMDEV_H
#define VMMDEV_H

#include <stdint.h>

/* --- PCI identity of the VMMDev ("VirtualBox Guest Service") --- */
#define VMMDEV_PCI_VENDOR           0x80EE
#define VMMDEV_PCI_DEVICE           0xCAFE

/* --- Request types --- */
#define VMMDEVREQ_REPORT_GUEST_INFO 50
#define VMMDEVREQ_HGCM_CONNECT      60
#define VMMDEVREQ_HGCM_DISCONNECT   61
#define VMMDEVREQ_HGCM_CALL32       62

#define VMMDEV_REQUEST_HEADER_VERSION 0x10001UL
#define VMMDEV_VERSION              0x00010004UL
#define VBOXOSTYPE_DOS              0x10000UL

#define HGCM_LOC_LOCALHOST_EXISTING 2

#define HGCM_PARM_32BIT             1
#define HGCM_PARM_64BIT             2
#define HGCM_PARM_LINADDR           4
#define HGCM_PARM_LINADDR_IN        5   /* guest -> host */
#define HGCM_PARM_LINADDR_OUT       6   /* host -> guest */
#define HGCM_PARM_CONTIG_PAGELIST   12  /* physically contiguous buffer */

#define HGCM_F_PARM_DIRECTION_TO_HOST   0x1UL
#define HGCM_F_PARM_DIRECTION_FROM_HOST 0x2UL

#define HGCM_REQ_DONE               0x00000001UL

/* --- VirtualBox status codes we look at --- */
#define VINF_SUCCESS                0L
#define VINF_BUFFER_OVERFLOW        41L
#define VINF_TRY_AGAIN              52L
#define VINF_HGCM_ASYNC_EXECUTE     2903L
#define VERR_GENERAL_FAILURE        (-1L)
#define VERR_NOT_IMPLEMENTED        (-12L)
#define VERR_NOT_FOUND              (-78L)
#define VERR_CANCELLED              (-70L)
#define VERR_TIMEOUT                (-40L)
#define VERR_PATH_NOT_FOUND         (-103L)
#define VERR_FILE_NOT_FOUND         (-102L)
#define VERR_NO_MORE_FILES          (-201L)
#define VERR_NOT_SUPPORTED          (-37L)
#define VERR_ACCESS_DENIED          (-38L)
#define VERR_BUFFER_OVERFLOW        (-41L)
#define VERR_TRY_AGAIN              (-52L)
#define VERR_RESOURCE_BUSY          (-138L)
#define VERR_DEV_IO_ERROR           (-250L)
#define VERR_NO_DATA                (-304L)
#define VERR_INVALID_CLIENT_ID      (-22417L)
#define VERR_HGCM_SERVICE_NOT_FOUND (-2900L)
#define VERR_SHCLPB_NO_DATA         (-7153L)

#pragma pack(push, 1)

typedef struct {
	uint32_t size;
	uint32_t version;
	uint32_t requestType;
	int32_t  rc;
	uint32_t reserved1;
	uint32_t fRequestor;
} vmmdev_hdr_t;                 /* 24 bytes */

typedef struct {
	vmmdev_hdr_t hdr;
	uint32_t interfaceVersion;
	uint32_t osType;
} vmmdev_guest_info_t;          /* 32 bytes */

typedef struct {
	vmmdev_hdr_t hdr;
	uint32_t flags;             /* HGCM_REQ_DONE etc., set by host */
	int32_t  result;            /* service's own status code */
} hgcm_hdr_t;                   /* 32 bytes */

typedef struct {
	hgcm_hdr_t hdr;
	uint32_t locType;
	char     locName[128];
	uint32_t clientId;
} hgcm_connect_t;               /* 168 bytes */

typedef struct {
	hgcm_hdr_t hdr;
	uint32_t clientId;
} hgcm_disconnect_t;            /* 36 bytes */

typedef struct {
	uint32_t type;
	union {
		uint32_t value32;
		uint64_t value64;
		struct {
			uint32_t cb;
			uint32_t linAddr;
		} ptr;
	} u;
} hgcm_parm_t;                  /* 12 bytes (VirtualBox packs these to 4) */

typedef struct {
	hgcm_hdr_t hdr;
	uint32_t clientId;
	uint32_t function;
	uint32_t cParms;
	hgcm_parm_t parms[1];       /* really cParms entries */
} hgcm_call_t;                  /* 44 bytes + 12 per parameter */

/* Follows the parameters inside the request; a parameter of type
 * HGCM_PARM_CONTIG_PAGELIST points at it by offset from the request start. */
typedef struct {
	uint32_t flags;             /* HGCM_F_PARM_DIRECTION_* */
	uint16_t offFirstPage;      /* offset of the data within the first page */
	uint16_t cPages;            /* 1 for a contiguous list */
	uint64_t page;              /* physical address of the first page */
} hgcm_pagelist_t;              /* 16 bytes */

#pragma pack(pop)

#define HGCM_CALL_SIZE(n) (44u + 12u * (unsigned)(n))

/* Compile-time layout checks against the sizes VirtualBox asserts. */
#define VMMDEV_CHECK(name, cond) typedef char name[(cond) ? 1 : -1]
VMMDEV_CHECK(chk_hdr,        sizeof(vmmdev_hdr_t) == 24);
VMMDEV_CHECK(chk_guest_info, sizeof(vmmdev_guest_info_t) == 32);
VMMDEV_CHECK(chk_hgcm_hdr,   sizeof(hgcm_hdr_t) == 32);
VMMDEV_CHECK(chk_connect,    sizeof(hgcm_connect_t) == 168);
VMMDEV_CHECK(chk_disconnect, sizeof(hgcm_disconnect_t) == 36);
VMMDEV_CHECK(chk_parm,       sizeof(hgcm_parm_t) == 12);
VMMDEV_CHECK(chk_call,       sizeof(hgcm_call_t) == HGCM_CALL_SIZE(1));
VMMDEV_CHECK(chk_pagelist,   sizeof(hgcm_pagelist_t) == 16);

#endif
