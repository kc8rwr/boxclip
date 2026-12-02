/*
 * BOXCLIP - VMMDev transport and HGCM calls
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Talks to the VirtualBox VMMDev PCI device directly, the same way VBADOS's
 * VBSF does: request buffers live in locked memory whose physical address is
 * known, and the physical address is written to the device's request port.
 * Data buffers are passed as linear addresses, which the host translates
 * through the guest's page tables when the request is submitted.
 *
 * There are two request slots so that one (VBOX_SLOT_WAIT) can hold a
 * long-running asynchronous call -- the clipboard "wait for host message"
 * call -- while ordinary calls go through the other (VBOX_SLOT_CALL).  A
 * small scratch buffer sits next to them in the same locked page.
 *
 * Finding the device and locking memory differ between plain DOS and
 * Windows; those parts live in plat_dos.c and plat_w16.c.
 */

#ifndef VBOX_H
#define VBOX_H

#include <stdbool.h>
#include <stdint.h>
#include "vmmdev.h"

#define VBOX_SLOT_CALL      0
#define VBOX_SLOT_WAIT      1
#define VBOX_SLOT_SIZE      256
#define VBOX_SCRATCH_SIZE   512
/* Slots plus scratch; must fit in one 4K page. */
#define VBOX_AREA_SIZE      (2 * VBOX_SLOT_SIZE + VBOX_SCRATCH_SIZE)

typedef struct {
	uint16_t iobase;
	void __far *slot[2];
	uint32_t slot_phys[2];
	void __far *scratch;                /* VBOX_SCRATCH_SIZE bytes, locked */
	uint32_t scratch_lin;

	/* Platform private. */
	bool     vds_locked;
	uint8_t  vds_dds[16];               /* DOS: VDS descriptor of the area */
	uint16_t dos_sel, dos_seg;          /* Windows: GlobalDosAlloc block */
	uint16_t dds_off;                   /* Windows: VDS descriptor inside it */
} vbox_t;

/** Finds the VMMDev, locks the request slots and reports the guest to VMMDev.
 *  @returns 0 on success, otherwise a negative VBox status or -1 if no device. */
int32_t vbox_open(vbox_t *vb);

/** Unlocks the request slots. */
void vbox_close(vbox_t *vb);

/** Linear address of a far pointer (real mode, V86 or protected mode). */
uint32_t vbox_linear(const void __far *p);

/** Connects to an HGCM service (e.g. "VBoxSharedClipboard"). */
int32_t vbox_hgcm_connect(vbox_t *vb, const char *service, uint32_t *client_id);

/** Disconnects an HGCM client. */
int32_t vbox_hgcm_disconnect(vbox_t *vb, uint32_t client_id);

/** Prepares an HGCM call in a slot and returns it for filling in parameters. */
hgcm_call_t __far *vbox_call_init(vbox_t *vb, int slot, uint32_t client_id,
                                  uint32_t function, unsigned nparms);

/** Submits the call in a slot and waits for it to finish.
 *  @returns transport error, or the service's result. */
int32_t vbox_call(vbox_t *vb, int slot);

/** Submits the call in a slot without waiting.
 *  @returns transport error (<0), VINF_HGCM_ASYNC_EXECUTE if still running,
 *           or VINF_SUCCESS if it already finished. */
int32_t vbox_call_start(vbox_t *vb, int slot);

/** True once a call started with vbox_call_start() has finished. */
bool vbox_call_done(vbox_t *vb, int slot);

/** The service's result for a finished call. */
int32_t vbox_call_result(vbox_t *vb, int slot);

/* Parameter helpers. */
void parm_u32(hgcm_call_t __far *c, unsigned i, uint32_t v);
void parm_u64(hgcm_call_t __far *c, unsigned i, uint64_t v);
void parm_buf(hgcm_call_t __far *c, unsigned i, uint32_t type, uint32_t lin, uint32_t cb);
uint32_t parm_get_u32(hgcm_call_t __far *c, unsigned i);
uint64_t parm_get_u64(hgcm_call_t __far *c, unsigned i);

/** Gives the CPU back while polling. */
void vbox_idle(void);

/* --- Implemented per platform (plat_dos.c / plat_w16.c) --- */

/** Finds the device (sets iobase) and sets up the locked slot area via
 *  plat_set_area().  0 on success. */
int plat_open(vbox_t *vb);

/** Releases what plat_open set up. */
void plat_close(vbox_t *vb);

/** Splits a locked area (VBOX_AREA_SIZE bytes at physical address phys)
 *  into slots and scratch.  Shared helper in vbox.c. */
void plat_set_area(vbox_t *vb, uint8_t __far *area, uint32_t phys);

#endif
