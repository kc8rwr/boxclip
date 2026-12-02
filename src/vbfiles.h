/*
 * VBCLIP - receive files from the host clipboard (DOS)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef VBFILES_H
#define VBFILES_H

#include <stdint.h>

#define FILES_OK        0
#define FILES_NONE      1       /* nothing to do: no files on the host clipboard */
#define FILES_ERROR     2

typedef struct {
	const uint16_t *cp;     /* DOS code page table for names */
	int list_only;          /* /L: list, don't save */
	int overwrite;          /* /O: replace existing files */
	int quiet;              /* /Q: no per-file output */
	volatile int *brk;      /* set by Ctrl-C */
} vbfiles_opts_t;

/** Saves (or lists) the files copied on the host into the current
 *  directory.  @returns FILES_xxx. */
int files_receive(const vbfiles_opts_t *o);

#endif
