/*
 * BOXCLIP - code page <-> UTF-16 conversion
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef XLAT_H
#define XLAT_H

#include <stdint.h>

/* --- Code pages --- */

/** Upper-half table for a code page, or 0 if BOXCLIP doesn't know it. */
const uint16_t *cp_table(uint16_t cp);

/** One code page byte to UTF-16. */
uint16_t cp_to_uni(const uint16_t *hi, uint8_t b);

/** One UTF-16 unit to the code page, with a few look-alike fallbacks;
 *  '?' when there is nothing close. */
uint8_t uni_to_cp(const uint16_t *hi, uint16_t u);

#endif
