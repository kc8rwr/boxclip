/*
 * BOXCLIP - file transfers with the host clipboard (DOS and Windows 3.x)
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef VBFILES_H
#define VBFILES_H

#include <stdint.h>
#include "shcl.h"

#define FILES_OK        0
#define FILES_NONE      1       /* nothing to do: no files on the host clipboard */
#define FILES_ERROR     2

/** Receiving: called for every item, before it is saved (or with list_only,
 *  instead).  name is the host's name in item_cp, shortn the DOS name it
 *  gets (fit: it is the same name), size 0 for folders. */
typedef void (*vbf_item_fn)(const char *name, const char *shortn, int fit,
                            int depth, int is_dir, uint32_t size);

typedef struct {
	const uint16_t *cp;     /* DOS code page table for names */
	int list_only;          /* /L: list, don't save */
	int overwrite;          /* /O: replace existing files */
	int quiet;              /* /Q: no per-file output */
	int verbose;            /* /V: show every host request */
	volatile int *brk;      /* set to stop */
	const char *dest;       /* receive into this folder ("" or ending in '\';
	                           0 = current directory) */
	int (*confirm)(const char *dospath);    /* an existing file: 1 replace,
	                                           0 skip, -1 stop; 0 = overwrite */
	uint32_t *formats;      /* in: host formats if known (0 = wait for the
	                           report); out: the last report seen */
	vbf_item_fn item;       /* see above; with quiet, nothing is printed */
	const uint16_t *item_cp;    /* code page for item names (0 = cp) */
	int no_parent;          /* top-level folders: save what is inside them
	                           straight into dest, not the folders themselves */
} vbfiles_opts_t;

/* --- on the caller's connection (opened with SHCL_GF_TRANSFERS) --- */

/** Saves (or lists) the files copied on the host.  @returns FILES_xxx. */
int files_receive_on(shcl_t *s, const vbfiles_opts_t *o);

/** Offers files and folders (wildcards allowed) on the host clipboard.
 *  Returns 0 after printing why not. */
typedef struct vbf_tx vbf_tx_t;
vbf_tx_t *files_offer(shcl_t *s, const vbfiles_opts_t *o, int argc, const char *const *argv);

/** Handles one peeked host message for the offer.  Returns 0 if it was a
 *  transfer message (answered), VBF_OTHER if not (left in the queue). */
#define VBF_OTHER       1
int files_serve(vbf_tx_t *t, uint32_t msg, uint32_t cparms);

unsigned files_offer_count(const vbf_tx_t *t);

/** Ends an offer; report prints what was sent. */
void files_offer_end(vbf_tx_t *t, int report);

/* --- DOS: own connection --- */

/** Saves (or lists) the files copied on the host.  @returns FILES_xxx. */
int files_receive(const vbfiles_opts_t *o);

/** Puts the named files and folders on the host clipboard and serves the
 *  host until a key is pressed.  @returns FILES_xxx. */
int files_send(const vbfiles_opts_t *o, int argc, char **argv);

/** A size for people: "512 bytes", "48.13 KB", "3.40 MB", "1.25 GB". */
void vbf_size(char *out, uint64_t n);

/* --- platform hooks (DOS: vbfiles.c; Windows: boxclipw.c) --- */

#define VBF_OUT         0       /* progress, results */
#define VBF_ERR         1       /* problems */

/** Text in the DOS code page; pieces of a line until its '\n'. */
void vbf_print(int kind, const char *fmt, ...);

/** Called often during long operations (Windows: keeps the UI alive). */
void vbf_poll(void);

/** A buffer the host can reach by linear address: returns a handle (0 on
 *  failure) that is also the linear address of its first byte. */
uint32_t vbf_mem_alloc(uint32_t cb);
void __far *vbf_mem_ptr(uint32_t blk, uint32_t off);
void vbf_mem_free(uint32_t blk);

#endif
