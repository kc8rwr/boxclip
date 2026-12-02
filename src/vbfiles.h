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
	int verbose;            /* /V: show every host request */
	volatile int *brk;      /* set by Ctrl-C */
} vbfiles_opts_t;

/** Saves (or lists) the files copied on the host into the current
 *  directory.  @returns FILES_xxx. */
int files_receive(const vbfiles_opts_t *o);

/** Puts the named files and folders (wildcards allowed) on the host
 *  clipboard and serves the host until a key is pressed.  @returns FILES_xxx. */
int files_send(const vbfiles_opts_t *o, int argc, char **argv);

#endif
