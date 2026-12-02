/*
 * BOXCLIP - the Windows clipboard from a DOS box (INT 2Fh/17xxh)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Used when BOXCLIP runs in a Windows enhanced-mode DOS box while the BOXCLIPW
 * agent holds the host connection: BOXCLIP then works on the Windows
 * clipboard and the agent carries it to and from the host.
 */

#ifndef WINCLIP_H
#define WINCLIP_H

#include <stdint.h>

/** True if the Windows clipboard can be reached from this DOS box. */
int winclip_available(void);

/** Replaces the Windows clipboard with OEM (DOS code page) text.
 *  The text at lin must be NUL terminated; len excludes the NUL. */
int winclip_put_text(uint32_t lin, uint32_t len);

/** Size in bytes of the OEM text on the Windows clipboard (0 if none). */
uint32_t winclip_text_size(void);

/** Copies the OEM text (winclip_text_size bytes) to lin.  0 on success. */
int winclip_get_text(uint32_t lin);

#endif
