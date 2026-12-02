/*
 * VBCLIP - DOS memory helpers and code page <-> UTF-16 conversion
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef XLAT_H
#define XLAT_H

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

/* --- Code pages --- */

/** Active DOS code page (INT 21h/6601h), or 437 if DOS can't say. */
uint16_t dos_codepage(void);

/** Upper-half table for a code page, or 0 if VBCLIP doesn't know it. */
const uint16_t *cp_table(uint16_t cp);

/** One code page byte to UTF-16. */
uint16_t cp_to_uni(const uint16_t *hi, uint8_t b);

/** One UTF-16 unit to the code page, with a few look-alike fallbacks;
 *  '?' when there is nothing close. */
uint8_t uni_to_cp(const uint16_t *hi, uint16_t u);

#endif
