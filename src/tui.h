/*
 * BOXCLIP - text-mode dialogs for the installer, in the style of MS-DOS
 * Edit, QBasic and the DOS Shell: blue desktop, grey dialogs with shadows,
 * keyboard and mouse.
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef TUI_H
#define TUI_H

/* Control types */
#define C_TEXT      0       /* a label; with a &hotkey it focuses the next control */
#define C_EDIT      1       /* one-line text field: buf, size */
#define C_CHECK     2       /* [X] label: *val 0/1 */
#define C_RADIO     3       /* (o) label: sets *val = id */
#define C_BUTTON    4       /* < label >: ends the dialog, returning id */
#define C_LIST      5       /* items[nitems], h rows: *val = selected index */

/* Flags */
#define F_DEFAULT   0x01    /* button: Enter presses it */
#define F_CANCEL    0x02    /* button: Esc presses it */
#define F_DISABLED  0x04    /* drawn dimmed, can't be focused */
#define F_HIDDEN    0x08    /* not drawn at all */
#define F_UPPER     0x10    /* edit: type in upper case */
#define F_ACTIVATE  0x20    /* list: double-click or Enter presses the default button */

typedef struct {
	int type, x, y, w;          /* inside the dialog's frame; w: edit/list width */
	const char *label;          /* '&' marks the hotkey letter */
	char *buf;                  /* C_EDIT */
	int size;
	int *val;                   /* C_CHECK, C_RADIO, C_LIST */
	int id;                     /* C_RADIO: value; C_BUTTON: result */
	const char *const *items;   /* C_LIST */
	int nitems, h;
	int flags;
} ctl_t;

/* Validates before a button other than the cancel one closes the dialog:
 * returns the control to focus to keep it open, or -1 to close. */
typedef int (*tui_check_fn)(int id);

void tui_init(const char *title);
void tui_done(void);
void tui_status(const char *text);          /* bottom line; '|' separates */

/* A centred dialog; returns the pressed button's id. */
int tui_dialog(const char *title, int w, int h, ctl_t *c, int n, int focus, tui_check_fn check);

/* A message box: text wrapped to fit ('\n' breaks lines), buttons
 * separated by '|' ("&Continue|E&xit").  Returns the button's index. */
int tui_msg(const char *title, const char *text, const char *buttons);

/* A log window: lines scroll up, with an optional progress bar. */
void tui_log_open(const char *title);
void tui_log(const char *line);
void tui_progress(int done, int total);
void tui_log_wait(const char *final);       /* shows final text and OK; waits */

#endif
