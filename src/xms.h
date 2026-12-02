/*
 * BOXCLIP - XMS (HIMEM.SYS) extended memory, for clipboard text too big for
 * conventional memory
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef XMS_H
#define XMS_H

#include <stdint.h>

/** Why big transfers can't use XMS here, or 0 if they can.
 *
 *  The host writes into the block by *physical* address.  HIMEM.SYS hands
 *  out physical addresses, but Windows, OS/2, NT and other multitaskers
 *  virtualize XMS, so the address a DOS box gets back is not the real one.
 *  Writing tens of megabytes to the wrong physical memory would crash the
 *  VM, so in those environments we refuse rather than guess. */
const char *xms_unusable_reason(void);

/** Largest free XMS block in bytes (0 if none). */
uint32_t xms_largest_free(void);

/** Allocates and locks a block.  Returns 0 on success with the handle and
 *  physical address filled in. */
int xms_alloc_locked(uint32_t bytes, uint16_t *handle, uint32_t *phys);

/** Unlocks and frees a block from xms_alloc_locked. */
void xms_release(uint16_t handle);

/** Copies bytes (even count) from an XMS block into conventional memory. */
int xms_copy_down(uint16_t handle, uint32_t offset, void __far *dst, uint32_t bytes);

#endif
