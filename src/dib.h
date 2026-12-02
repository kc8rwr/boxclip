/*
 * BOXCLIP - DIB (device-independent bitmap) conversion for Windows 3.x
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * VirtualBox exchanges images as a "packed DIB": a BMP file without its
 * 14-byte file header.  What a modern host produces often uses features
 * Windows 3.1 doesn't know: V4/V5 headers, 16/32 bits per pixel, bit field
 * masks, alpha, top-down row order.  dib_normalize() rewrites any of those
 * into a classic DIB Windows 3.1 can use: 40-byte header, bottom-up rows,
 * 1/4/8 bpp with palette (or RLE4/RLE8) passed through, everything else as
 * 24 bpp.  Alpha is blended over white.
 *
 * Plain C with no Windows dependencies, so it can be tested on any system.
 */

#ifndef DIB_H
#define DIB_H

#include <stdint.h>

#ifndef DIB_HUGE
#  if defined(__WATCOMC__) && defined(_M_I86)
#    define DIB_HUGE __huge
#  else
#    define DIB_HUGE
#  endif
#endif

#define DIB_HEADER_SIZE 40

/** Size of the normalized form of the packed DIB at in (cb bytes).
 *  @returns 0 and sets *out_size, or -1 if the data isn't a usable DIB. */
int dib_normalized_size(const uint8_t DIB_HUGE *in, uint32_t cb, uint32_t *out_size);

/** Writes the normalized DIB to out, which must hold the size reported by
 *  dib_normalized_size().  @returns 0, or -1 if the data isn't usable. */
int dib_normalize(const uint8_t DIB_HUGE *in, uint32_t cb, uint8_t DIB_HUGE *out);

/** Total size of a packed DIB that already has a classic header (header,
 *  palette and bits), e.g. from the Windows clipboard; 0 if not valid. */
uint32_t dib_packed_size(const uint8_t DIB_HUGE *dib, uint32_t cb);

#endif
