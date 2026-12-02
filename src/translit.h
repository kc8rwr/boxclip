/*
 * BOXCLIP - Unicode to guest code page, with look-alikes
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef TRANSLIT_H
#define TRANSLIT_H

#include <stdint.h>

/* What to do with characters the guest's code page doesn't have. */
#define XL_CONVERT      0               /* closest ASCII look-alike, else '?' */
#define XL_STRIP        1               /* leave them out */
#define XL_RAW          2               /* the host's UTF-8 bytes, unchanged */
#define XL_MODES        3

/* Longest output for one character. */
#define XL_MAX          4

/* Writes the guest form of UTF-16 unit u to out (room for XL_MAX bytes) and
 * returns the byte count, which may be 0.  When u is a high surrogate, lo is
 * the unit after it: if that is the matching low surrogate the caller skips
 * it.  hi is the code page's upper half (cp_table()).  Line ends are left to
 * the caller. */
unsigned xl_char(const uint16_t *hi, uint16_t u, uint16_t lo, unsigned mode, uint8_t *out);

/* True when (u, lo) is a surrogate pair that xl_char() took as one. */
#define XL_PAIR(u, lo)  ((u) >= 0xD800 && (u) <= 0xDBFF && (lo) >= 0xDC00 && (lo) <= 0xDFFF)

/* Mode names for switches and WIN.INI: "Convert", "Strip", "Raw" (xlat.c). */
int xl_parse_mode(const char *s);       /* -1 if unknown; any start of a name,
                                           case-insensitive */
/* DOS: /X:mode in the BOXCLIP environment variable, or -1. */
int xl_env_mode(void);
extern const char *const xl_mode_names[XL_MODES];

#endif
