/*
 * BOXCLIP - HTML <-> RTF conversion for the Windows 3.x clipboard
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The VirtualBox host offers formatted text as HTML (UTF-8).  Windows 3.x
 * word processors (WordPerfect, Word for Windows, Ami Pro) exchange it as
 * "Rich Text Format".  These converters keep bold, italic, underline
 * (single/double), strike-through, superscript/subscript, small/all caps,
 * font names and sizes, text and background colour, links, headings,
 * paragraphs with indents, spacing and alignment, lists and tables.
 * Images and page layout are dropped.
 *
 * The RTF written uses only what RTF 1.0-era readers (Word 2/6, WordPerfect
 * 6/7, Ami Pro) know, plus \highlight beside \cb for newer readers;
 * unknown control words are skipped by every RTF reader.  Nested tables are
 * flattened, since RTF of that age can't nest them.
 *
 * Both functions run in two passes: call with out == 0 to get the size
 * (including the terminating NUL), allocate, and call again.
 *
 * Plain C with no Windows dependencies, so it can be tested on any system.
 */

#ifndef RTF_H
#define RTF_H

#include <stdint.h>

#ifndef RTF_HUGE
#  if defined(__WATCOMC__) && defined(_M_I86)
#    define RTF_HUGE __huge
#  else
#    define RTF_HUGE
#  endif
#endif

/** HTML (UTF-8, or UTF-16LE with a byte order mark) to RTF in the Windows
 *  code page cp (upper-half table hi).  @returns bytes written to out
 *  including the NUL, or the size needed when out is 0. */
/* What html_to_rtf() does with characters outside the code page (XL_*). */
extern unsigned rtf_xl_mode;

uint32_t html_to_rtf(const uint8_t RTF_HUGE *in, uint32_t cb, uint8_t RTF_HUGE *out,
                     const uint16_t *hi, uint16_t cp);

/** Number of visible characters the HTML holds (0 for HTML that is only
 *  an image, as browsers put on the clipboard with "Copy Image"). */
uint32_t html_text_length(const uint8_t RTF_HUGE *in, uint32_t cb, const uint16_t *hi);

/** RTF (code page table hi for \'hh and 8-bit text) to a UTF-8 HTML
 *  document.  @returns bytes written including the NUL, or the size needed. */
uint32_t rtf_to_html(const uint8_t RTF_HUGE *in, uint32_t cb, uint8_t RTF_HUGE *out,
                     const uint16_t *hi);

#endif
