/*
 * BOXCLIP - DOS memory blocks addressed by linear address, DOS code page
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef DOSMEM_H
#define DOSMEM_H

#include <stdint.h>

/* --- Conventional memory blocks addressed by linear address --- */

/** Largest block DOS can give us, in bytes. */
uint32_t dos_maxfree(void);

/** Allocates a DOS memory block.  Returns its linear address, or 0. */
uint32_t dos_alloc(uint32_t bytes);

/** Frees a block from dos_alloc. */
void dos_free(uint32_t lin);

/** Normalized far pointer for a linear address (valid for 64K - 16 bytes). */
void __far *lin_ptr(uint32_t lin);

/** Active DOS code page (INT 21h/6601h), or 437 if DOS can't say. */
uint16_t dos_codepage(void);

#endif
