/*
 * BOXCLIP - text-mode dialogs for the installer, in the style of MS-DOS
 * Edit, QBasic and the DOS Shell.
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Draws straight into text-mode video memory (80x25, colour or mono),
 * reads the keyboard through the BIOS and the mouse through INT 33h when a
 * mouse driver is loaded.
 */

#include <bios.h>
#include <ctype.h>
#include <dos.h>
#include <i86.h>
#include <string.h>
#include "tui.h"

#define COLS        80
#define ROWS        25

/* Colour roles, with colour and mono attributes. */
enum { A_DESK, A_BAR, A_STATUS, A_DLG, A_HOT, A_DIM, A_EDIT, A_SEL, A_SELDIM, A_SHADOW,
       A_BARFILL, A_BARDONE, A_N };
static const unsigned char g_colour[A_N] = {
	0x17, 0x70, 0x30, 0x70, 0x7F, 0x78, 0x1F, 0x1F, 0x07, 0x08, 0x70, 0x71
};
static const unsigned char g_monopal[A_N] = {
	0x07, 0x70, 0x70, 0x70, 0x7F, 0x70, 0x0F, 0x0F, 0x07, 0x07, 0x70, 0x70
};
static const unsigned char *g_pal = g_colour;

static unsigned short __far *g_vid;
static int g_mouse, g_mono, g_old_mode;
static char g_title[60];

/* Screens saved under dialogs. */
#define SAVES 4
static unsigned short g_save[SAVES][COLS * ROWS];
static int g_nsave;

/* ---------------------------------------------------------- low level */

static void mouse_show(int on)
{
	union REGS r;

	if (g_mouse) {
		r.w.ax = on ? 1 : 2;
		int86(0x33, &r, &r);
	}
}

static void cursor_at(int x, int y)
{
	union REGS r;

	r.h.ah = 0x02;
	r.h.bh = 0;
	r.h.dh = (unsigned char)y;
	r.h.dl = (unsigned char)x;
	int86(0x10, &r, &r);
}

static void cursor_show(int on)
{
	union REGS r;

	r.h.ah = 0x01;
	r.w.cx = on ? (g_mono ? 0x0B0C : 0x0607) : 0x2000;
	int86(0x10, &r, &r);
}

static void put(int x, int y, int ch, int role)
{
	if (x >= 0 && x < COLS && y >= 0 && y < ROWS) {
		g_vid[y * COLS + x] = (unsigned short)(g_pal[role] << 8 | (unsigned char)ch);
	}
}

static void fill(int x, int y, int w, int h, int ch, int role)
{
	int i, j;

	for (j = 0; j < h; j++) {
		for (i = 0; i < w; i++) {
			put(x + i, y + j, ch, role);
		}
	}
}

static int text(int x, int y, const char *s, int role)
{
	int n = 0;

	while (*s) {
		put(x + n++, y, *s++, role);
	}
	return n;
}

/* A label with its &hotkey letter highlighted; returns its width. */
static int label(int x, int y, const char *s, int role, int hot)
{
	int n = 0;

	for (; *s; s++) {
		if (*s == '&' && s[1]) {
			s++;
			put(x + n++, y, *s, hot ? A_HOT : role);
		} else {
			put(x + n++, y, *s, role);
		}
	}
	return n;
}

static int label_len(const char *s)
{
	int n = 0;

	for (; *s; s++) {
		if (*s == '&' && s[1]) {
			s++;
		}
		n++;
	}
	return n;
}

static int hotkey_of(const char *s)
{
	const char *p = s ? strchr(s, '&') : 0;

	return p && p[1] ? toupper((unsigned char)p[1]) : 0;
}

/* The shadow: what is under it darkens, keeping its characters. */
static void shadow(int x, int y, int w, int h)
{
	int i, j;

	for (j = y + 1; j <= y + h; j++) {
		for (i = x + 2; i < x + w + 2; i++) {
			if ((j == y + h || i >= x + w) && i < COLS && j < ROWS) {
				g_vid[j * COLS + i] = (unsigned short)(g_pal[A_SHADOW] << 8 |
				                                       (g_vid[j * COLS + i] & 0xFF));
			}
		}
	}
}

static void frame(int x, int y, int w, int h, int role)
{
	int i;

	put(x, y, 0xDA, role);
	put(x + w - 1, y, 0xBF, role);
	put(x, y + h - 1, 0xC0, role);
	put(x + w - 1, y + h - 1, 0xD9, role);
	for (i = 1; i < w - 1; i++) {
		put(x + i, y, 0xC4, role);
		put(x + i, y + h - 1, 0xC4, role);
	}
	for (i = 1; i < h - 1; i++) {
		put(x, y + i, 0xB3, role);
		put(x + w - 1, y + i, 0xB3, role);
	}
}

static void window(const char *title, int x, int y, int w, int h)
{
	fill(x, y, w, h, ' ', A_DLG);
	frame(x, y, w, h, A_DLG);
	if (title && *title) {
		int n = (int)strlen(title) + 2;

		put(x + (w - n) / 2, y, ' ', A_DLG);
		text(x + (w - n) / 2 + 1, y, title, A_DLG);
		put(x + (w - n) / 2 + n - 1, y, ' ', A_DLG);
	}
	shadow(x, y, w, h);
}

static void save_screen(void)
{
	if (g_nsave < SAVES) {
		_fmemcpy(g_save[g_nsave], g_vid, sizeof(g_save[0]));
	}
	g_nsave++;
}

static void restore_screen(void)
{
	if (--g_nsave < SAVES) {
		mouse_show(0);
		_fmemcpy(g_vid, g_save[g_nsave], sizeof(g_save[0]));
		mouse_show(1);
	}
}

/* --------------------------------------------------------------- input */

#define K_TAB       0x0009
#define K_STAB      0x0F00
#define K_ENTER     0x000D
#define K_ESC       0x001B
#define K_BKSP      0x0008
#define K_UP        0x4800
#define K_DOWN      0x5000
#define K_LEFT      0x4B00
#define K_RIGHT     0x4D00
#define K_HOME      0x4700
#define K_END       0x4F00
#define K_DEL       0x5300
#define K_PGUP      0x4900
#define K_PGDN      0x5100

/* A key (ASCII in the low byte, or 0 and the scan code high), or a mouse
 * click (K_CLICK, position in g_mx/g_my); waits for one. */
#define K_CLICK     0xFFFF
static int g_mx, g_my, g_mdouble;
static unsigned g_mbuttons;
static unsigned long g_last_click;
static int g_last_x = -1, g_last_y = -1;

static unsigned long now_ticks(void)
{
	return *(unsigned long __far *)MK_FP(0x40, 0x6C);
}

#ifdef TUI_TEST
/* Test builds only: keys come from TUIKEYS.TXT and {P} dumps the screen to
 * SCRn.BIN, so the dialogs can be checked without a person at the keys.
 * {T} Tab, {S} Shift+Tab, {E} Enter, {X} Esc, {U}{D}{L}{R} arrows,
 * {B} Backspace, {Ax} Alt+x.  At the end of the script: Esc. */
#include <stdio.h>
static int test_key(void)
{
	static FILE *f;
	static int opened, shots;
	int c;

	if (!opened) {
		opened = 1;
		f = fopen("TUIKEYS.TXT", "rb");
	}
	for (;;) {
		c = f ? fgetc(f) : EOF;
		if (c == EOF) {
			return K_ESC;
		}
		if (c == '\r' || c == '\n') {
			continue;
		}
		if (c != '{') {
			return c;
		}
		c = fgetc(f);
		if (c == 'A') {
			static const char rows[] = "QWERTYUIOP\0\0\0\0ASDFGHJKL\0\0\0\0\0ZXCVBNM";
			int l = toupper(fgetc(f)), i;

			fgetc(f);
			for (i = 0; i < (int)sizeof(rows); i++) {
				if (rows[i] == l) {
					return (0x10 + i) << 8;
				}
			}
			continue;
		}
		fgetc(f);                       /* '}' */
		switch (c) {
		case 'T': return K_TAB;
		case 'S': return K_STAB;
		case 'E': return K_ENTER;
		case 'X': return K_ESC;
		case 'U': return K_UP;
		case 'D': return K_DOWN;
		case 'L': return K_LEFT;
		case 'R': return K_RIGHT;
		case 'B': return K_BKSP;
		case 'P': {
			char name[16];
			FILE *o;

			sprintf(name, "SCR%d.BIN", shots++);
			o = fopen(name, "wb");
			if (o) {
				unsigned short __far *v = g_vid;
				int i;

				for (i = 0; i < COLS * ROWS; i++) {
					fputc(v[i] & 0xFF, o);
					fputc(v[i] >> 8, o);
				}
				fclose(o);
			}
			continue;
		}
		}
	}
}
#endif

static int get_event(void)
{
#ifdef TUI_TEST
	return test_key();
#endif
	for (;;) {
		if (_bios_keybrd(_KEYBRD_READY)) {
			unsigned k = _bios_keybrd(_KEYBRD_READ);

			if ((k & 0xFF) == 0xE0) {
				k &= 0xFF00;            /* grey keys on enhanced keyboards */
			}
			return (k & 0xFF) ? (int)(k & 0xFF) : (int)(k & 0xFF00);
		}
		if (g_mouse) {
			union REGS r;

			r.w.ax = 3;
			int86(0x33, &r, &r);
			if ((r.w.bx & 1) && !(g_mbuttons & 1)) {
				unsigned long t = now_ticks();

				g_mbuttons = r.w.bx;
				g_mx = r.w.cx / 8;
				g_my = r.w.dx / 8;
				g_mdouble = g_mx == g_last_x && g_my == g_last_y && t - g_last_click < 9;
				g_last_click = g_mdouble ? 0 : t;
				g_last_x = g_mx;
				g_last_y = g_my;
				return K_CLICK;
			}
			g_mbuttons = r.w.bx;
		}
	}
}

/* Alt+letter scan codes, Q..P, A..L, Z..M. */
static int alt_letter(int k)
{
	static const char rows[] = "QWERTYUIOP\0\0\0\0ASDFGHJKL\0\0\0\0\0ZXCVBNM";
	int sc = k >> 8;

	if ((k & 0xFF) || sc < 0x10 || sc > 0x32) {
		return 0;
	}
	return rows[sc - 0x10];
}

/* ------------------------------------------------------------- dialogs */

static ctl_t *g_c;
static int g_n, g_x0, g_y0, g_focus;
static int g_cur, g_off, g_fresh;       /* edit: cursor, scroll, select-all */
static int g_top[16];                   /* list: first row shown */

static int focusable(int i)
{
	return g_c[i].type != C_TEXT && !(g_c[i].flags & (F_DISABLED | F_HIDDEN));
}

static int width_of(const ctl_t *c)
{
	switch (c->type) {
	case C_EDIT:
	case C_LIST:
		return c->w;
	case C_CHECK:
	case C_RADIO:
		return 4 + label_len(c->label);
	case C_BUTTON:
		return 4 + label_len(c->label);
	}
	return label_len(c->label);
}

/* The button Enter presses now: the focused one, else the default. */
static int active_button(void)
{
	int i;

	if (g_c[g_focus].type == C_BUTTON) {
		return g_focus;
	}
	for (i = 0; i < g_n; i++) {
		if (g_c[i].type == C_BUTTON && (g_c[i].flags & F_DEFAULT)) {
			return i;
		}
	}
	return -1;
}

static void draw_ctl(int i)
{
	ctl_t *c = &g_c[i];
	int x = g_x0 + c->x, y = g_y0 + c->y;
	int dim = (c->flags & F_DISABLED) != 0;
	int role = dim ? A_DIM : A_DLG;

	if (c->flags & F_HIDDEN) {
		return;
	}
	switch (c->type) {
	case C_TEXT:
		if (c->flags & F_UPPER) {       /* F_UPPER on text: no hotkey parsing */
			text(x, y, c->label, role);
		} else {
			label(x, y, c->label, role, !dim);
		}
		break;

	case C_EDIT: {
		int k, len = (int)strlen(c->buf);

		if (i != g_focus) {
			int er = dim ? A_DIM : A_EDIT;

			fill(x, y, c->w, 1, ' ', er);
			for (k = 0; k < c->w && k < len; k++) {
				put(x + k, y, c->buf[k], er);
			}
		} else {
			if (g_cur < g_off) {
				g_off = g_cur;
			}
			if (g_cur - g_off > c->w - 1) {
				g_off = g_cur - (c->w - 1);
			}
			fill(x, y, c->w, 1, ' ', A_EDIT);
			for (k = 0; k < c->w && g_off + k < len; k++) {
				put(x + k, y, c->buf[g_off + k], g_fresh ? A_DLG : A_EDIT);
			}
		}
		break;
	}

	case C_CHECK:
		text(x, y, *c->val ? "[X]" : "[ ]", role);
		label(x + 4, y, c->label, role, !dim);
		break;

	case C_RADIO:
		text(x, y, "( )", role);
		if (*c->val == c->id) {
			put(x + 1, y, 0x07, role);
		}
		label(x + 4, y, c->label, role, !dim);
		break;

	case C_BUTTON: {
		int act = i == active_button();
		int n = label_len(c->label);

		put(x, y, '<', act ? A_HOT : role);
		put(x + 1, y, ' ', role);
		label(x + 2, y, c->label, role, !dim);
		put(x + 2 + n, y, ' ', role);
		put(x + 3 + n, y, '>', act ? A_HOT : role);
		break;
	}

	case C_LIST: {
		int r, top = g_top[i], sel = *c->val;

		frame(x - 1, y - 1, c->w + 2, c->h + 2, role);
		if (sel < top) {
			top = sel;
		}
		if (sel >= top + c->h) {
			top = sel - c->h + 1;
		}
		g_top[i] = top;
		for (r = 0; r < c->h; r++) {
			int it = top + r, rr = role;

			if (it == sel) {
				rr = i == g_focus ? A_SEL : A_SELDIM;
			}
			fill(x, y + r, c->w, 1, ' ', rr);
			if (it < c->nitems) {
				const char *s = c->items[it];
				int k;

				for (k = 0; k < c->w - 2 && s[k]; k++) {
					put(x + 1 + k, y + r, s[k], rr);
				}
			}
		}
		break;
	}
	}
}

static void place_cursor(void)
{
	ctl_t *c = &g_c[g_focus];
	int x = g_x0 + c->x, y = g_y0 + c->y;

	switch (c->type) {
	case C_EDIT:
		cursor_at(x + g_cur - g_off, y);
		cursor_show(1);
		return;
	case C_CHECK:
	case C_RADIO:
		cursor_at(x + 1, y);
		cursor_show(1);
		return;
	case C_BUTTON:
		cursor_at(x + 2, y);
		cursor_show(1);
		return;
	}
	cursor_show(0);
}

static void draw_all(void)
{
	int i;

	mouse_show(0);
	for (i = 0; i < g_n; i++) {
		draw_ctl(i);
	}
	place_cursor();
	mouse_show(1);
}

static void set_focus(int i)
{
	g_focus = i;
	if (g_c[i].type == C_EDIT) {
		g_cur = (int)strlen(g_c[i].buf);
		g_off = 0;
		g_fresh = 1;
	}
}

/* Next focusable control in direction d; a radio group counts as one stop,
 * entered at its selected button. */
static void move_focus(int d)
{
	int i = g_focus, k;
	int *grp = g_c[g_focus].type == C_RADIO ? g_c[g_focus].val : 0;

	for (k = 0; k < g_n; k++) {
		i = (i + d + g_n) % g_n;
		if (!focusable(i) || (grp && g_c[i].type == C_RADIO && g_c[i].val == grp)) {
			continue;
		}
		if (g_c[i].type == C_RADIO) {
			int j;

			for (j = 0; j < g_n; j++) {
				if (g_c[j].type == C_RADIO && g_c[j].val == g_c[i].val &&
				    *g_c[j].val == g_c[j].id && focusable(j)) {
					i = j;
					break;
				}
			}
		}
		set_focus(i);
		return;
	}
}

/* Up/down within a radio group. */
static void radio_step(int d)
{
	int i = g_focus, k;

	for (k = 0; k < g_n; k++) {
		i = (i + d + g_n) % g_n;
		if (g_c[i].type == C_RADIO && g_c[i].val == g_c[g_focus].val && focusable(i)) {
			*g_c[i].val = g_c[i].id;
			set_focus(i);
			return;
		}
	}
}

/* Presses button i (validation permitting); returns 1 if the dialog ends. */
static int g_result;
static tui_check_fn g_check;

static int press(int i)
{
	if (i < 0 || g_c[i].type != C_BUTTON || (g_c[i].flags & F_DISABLED)) {
		return 0;
	}
	if (g_check && !(g_c[i].flags & F_CANCEL)) {
		int f = g_check(g_c[i].id);

		if (f >= 0) {
			set_focus(f);
			return 0;
		}
	}
	g_result = g_c[i].id;
	return 1;
}

static int default_button(void)
{
	int i;

	for (i = 0; i < g_n; i++) {
		if (g_c[i].type == C_BUTTON && (g_c[i].flags & F_DEFAULT)) {
			return i;
		}
	}
	return -1;
}

/* The control a hotkey letter belongs to, acted on.  Returns 1 if the
 * dialog ends. */
static int do_hotkey(int ch)
{
	int i;

	for (i = 0; i < g_n; i++) {
		if ((g_c[i].flags & (F_DISABLED | F_HIDDEN)) || hotkey_of(g_c[i].label) != ch ||
		    (g_c[i].type == C_TEXT && (g_c[i].flags & F_UPPER))) {
			continue;
		}
		switch (g_c[i].type) {
		case C_TEXT:
			g_focus = i;
			move_focus(1);
			return 0;
		case C_CHECK:
			set_focus(i);
			*g_c[i].val = !*g_c[i].val;
			return 0;
		case C_RADIO:
			set_focus(i);
			*g_c[i].val = g_c[i].id;
			return 0;
		case C_BUTTON:
			set_focus(i);
			return press(i);
		default:
			set_focus(i);
			return 0;
		}
	}
	return 0;
}

static int edit_key(ctl_t *c, int k)
{
	int len = (int)strlen(c->buf);

	switch (k) {
	case K_LEFT:
		g_fresh = 0;
		if (g_cur > 0) {
			g_cur--;
		}
		return 1;
	case K_RIGHT:
		g_fresh = 0;
		if (g_cur < len) {
			g_cur++;
		}
		return 1;
	case K_HOME:
		g_fresh = 0;
		g_cur = 0;
		return 1;
	case K_END:
		g_fresh = 0;
		g_cur = len;
		return 1;
	case K_BKSP:
		if (g_fresh) {
			c->buf[0] = '\0';
			g_cur = 0;
		} else if (g_cur > 0) {
			memmove(c->buf + g_cur - 1, c->buf + g_cur, (size_t)(len - g_cur + 1));
			g_cur--;
		}
		g_fresh = 0;
		return 1;
	case K_DEL:
		if (g_fresh) {
			c->buf[0] = '\0';
			g_cur = 0;
		} else if (g_cur < len) {
			memmove(c->buf + g_cur, c->buf + g_cur + 1, (size_t)(len - g_cur));
		}
		g_fresh = 0;
		return 1;
	}
	if (k >= 0x20 && k < 0x100 && k != 0x7F) {
		if (g_fresh) {
			c->buf[0] = '\0';
			len = 0;
			g_cur = 0;
			g_fresh = 0;
		}
		if (len < c->size - 1) {
			memmove(c->buf + g_cur + 1, c->buf + g_cur, (size_t)(len - g_cur + 1));
			c->buf[g_cur++] = (char)((c->flags & F_UPPER) ? toupper(k) : k);
		}
		return 1;
	}
	return 0;
}

/* A mouse click at g_mx/g_my; returns 1 if the dialog ends. */
static int click(void)
{
	int i;

	for (i = 0; i < g_n; i++) {
		ctl_t *c = &g_c[i];
		int x = g_x0 + c->x, y = g_y0 + c->y, h = c->type == C_LIST ? c->h : 1;

		if (!focusable(i) && c->type != C_TEXT) {
			continue;
		}
		if (g_mx < x || g_mx >= x + width_of(c) || g_my < y || g_my >= y + h) {
			continue;
		}
		switch (c->type) {
		case C_TEXT:
			if (hotkey_of(c->label) && !(c->flags & F_UPPER)) {
				g_focus = i;
				move_focus(1);
			}
			return 0;
		case C_EDIT:
			set_focus(i);
			g_fresh = 0;
			g_cur = g_off + (g_mx - x);
			if (g_cur > (int)strlen(c->buf)) {
				g_cur = (int)strlen(c->buf);
			}
			return 0;
		case C_CHECK:
			set_focus(i);
			*c->val = !*c->val;
			return 0;
		case C_RADIO:
			set_focus(i);
			*c->val = c->id;
			return 0;
		case C_BUTTON:
			set_focus(i);
			draw_all();
			return press(i);
		case C_LIST: {
			int it = g_top[i] + (g_my - y);

			set_focus(i);
			if (it < c->nitems) {
				int same = *c->val == it;

				*c->val = it;
				if (same && g_mdouble && (c->flags & F_ACTIVATE)) {
					return press(default_button());
				}
			}
			return 0;
		}
		}
	}
	return 0;
}

int tui_dialog(const char *title, int w, int h, ctl_t *c, int n, int focus, tui_check_fn check)
{
	ctl_t *sc = g_c;
	tui_check_fn schk = g_check;
	int sn = g_n, sx = g_x0, sy = g_y0, sf = g_focus, i, done = 0, sep = 0;
	int scur = g_cur, soff = g_off, sfresh = g_fresh, stop[16];

	memcpy(stop, g_top, sizeof(stop));

	g_c = c;
	g_n = n;
	g_check = check;
	g_x0 = (COLS - w) / 2;
	g_y0 = (ROWS - h) / 2;
	memset(g_top, 0, sizeof(g_top));
	save_screen();
	mouse_show(0);
	window(title, g_x0, g_y0, w, h);
	for (i = 0; i < n; i++) {
		if (c[i].type == C_BUTTON && c[i].y == h - 2) {
			sep = 1;
		}
	}
	if (sep) {                              /* the line above the buttons */
		put(g_x0, g_y0 + h - 3, 0xC3, A_DLG);
		fill(g_x0 + 1, g_y0 + h - 3, w - 2, 1, 0xC4, A_DLG);
		put(g_x0 + w - 1, g_y0 + h - 3, 0xB4, A_DLG);
	}
	mouse_show(1);
	if (focus < 0 || focus >= n || !focusable(focus)) {
		for (focus = 0; focus < n && !focusable(focus); focus++) {
		}
	}
	set_focus(focus);

	while (!done) {
		ctl_t *f;
		int k, ch;

		draw_all();
		k = get_event();
		f = &g_c[g_focus];
		if (k == K_CLICK) {
			done = click();
			continue;
		}
		if (k == K_ESC) {
			for (i = 0; i < n; i++) {
				if (c[i].type == C_BUTTON && (c[i].flags & F_CANCEL)) {
					g_result = c[i].id;
					done = 1;
				}
			}
			continue;
		}
		if (k == K_TAB) {
			move_focus(1);
			continue;
		}
		if (k == K_STAB) {
			move_focus(-1);
			continue;
		}
		if (k == K_ENTER) {
			done = press(active_button());
			continue;
		}
		if ((ch = alt_letter(k)) != 0) {
			done = do_hotkey(ch);
			continue;
		}
		if (f->type == C_EDIT && edit_key(f, k)) {
			continue;
		}
		switch (k) {
		case K_UP:
		case K_DOWN:
			if (f->type == C_LIST) {
				int d = k == K_UP ? -1 : 1;

				if (*f->val + d >= 0 && *f->val + d < f->nitems) {
					*f->val += d;
				}
			} else if (f->type == C_RADIO) {
				radio_step(k == K_UP ? -1 : 1);
			} else {
				move_focus(k == K_UP ? -1 : 1);
			}
			continue;
		case K_LEFT:
		case K_RIGHT:
			if (f->type == C_RADIO) {
				radio_step(k == K_LEFT ? -1 : 1);
			} else if (f->type != C_LIST) {
				move_focus(k == K_LEFT ? -1 : 1);
			}
			continue;
		case K_HOME:
		case K_PGUP:
			if (f->type == C_LIST) {
				*f->val = 0;
			}
			continue;
		case K_END:
		case K_PGDN:
			if (f->type == C_LIST) {
				*f->val = f->nitems - 1;
			}
			continue;
		case ' ':
			if (f->type == C_CHECK) {
				*f->val = !*f->val;
			} else if (f->type == C_RADIO) {
				*f->val = f->id;
			} else if (f->type == C_BUTTON) {
				done = press(g_focus);
			}
			continue;
		}
		if (k > ' ' && k < 0x80 && f->type != C_EDIT) {
			done = do_hotkey(toupper(k));
		}
	}

	cursor_show(0);
	restore_screen();
	i = g_result;
	g_c = sc;
	g_n = sn;
	g_x0 = sx;
	g_y0 = sy;
	g_focus = sf;
	g_check = schk;
	g_cur = scur;
	g_off = soff;
	g_fresh = sfresh;
	memcpy(g_top, stop, sizeof(g_top));
	return i;
}

/* ------------------------------------------------------- message boxes */

/* Splits s into lines of at most w columns at spaces ('\n' forces a
 * break); returns how many, at most max. */
static int wrap(const char *s, int w, char lines[][72], int max)
{
	int n = 0;

	while (*s && n < max) {
		int len = 0, cut = -1;

		while (s[len] && s[len] != '\n' && len < w) {
			if (s[len] == ' ') {
				cut = len;
			}
			len++;
		}
		if (s[len] && s[len] != '\n' && s[len] != ' ' && cut > 0) {
			len = cut;
		}
		memcpy(lines[n], s, (size_t)len);
		lines[n][len] = '\0';
		n++;
		s += len;
		if (*s == '\n' || *s == ' ') {
			s++;
		}
	}
	return n;
}

int tui_msg(const char *title, const char *msg, const char *buttons)
{
	static char lines[14][72], names[4][24];
	static ctl_t c[18];
	int nl, nb = 0, i, w = 0, bw = 0, x, h;
	const char *p = buttons;

	nl = wrap(msg, 60, lines, 14);
	while (*p && nb < 4) {
		size_t k = strcspn(p, "|");

		if (k > sizeof(names[0]) - 1) {
			k = sizeof(names[0]) - 1;
		}
		memcpy(names[nb], p, k);
		names[nb][k] = '\0';
		bw += label_len(names[nb]) + 4 + (nb ? 2 : 0);
		nb++;
		p += k;
		if (*p) {
			p++;
		}
	}
	for (i = 0; i < nl; i++) {
		if ((int)strlen(lines[i]) > w) {
			w = (int)strlen(lines[i]);
		}
	}
	if (bw > w) {
		w = bw;
	}
	w += 6;
	if (w < 30) {
		w = 30;
	}
	h = nl + 6;
	memset(c, 0, sizeof(c));
	for (i = 0; i < nl; i++) {
		c[i].type = C_TEXT;
		c[i].x = 3;
		c[i].y = 2 + i;
		c[i].label = lines[i];
		c[i].flags = F_UPPER;           /* literal text */
	}
	x = (w - bw) / 2;
	for (i = 0; i < nb; i++) {
		ctl_t *b = &c[nl + i];

		b->type = C_BUTTON;
		b->x = x;
		b->y = h - 2;
		b->label = names[i];
		b->id = i;
		b->flags = (i == 0 ? F_DEFAULT : 0) | (i == nb - 1 ? F_CANCEL : 0);
		x += label_len(names[i]) + 6;
	}
	return tui_dialog(title, w, h, c, nl + nb, nl, 0);
}

/* ---------------------------------------------------------- log window */

#define LOG_W       70
#define LOG_H       19
#define LOG_ROWS    (LOG_H - 7)
static char g_log[LOG_ROWS][72];
static int g_logx, g_logy, g_lognl;

static void log_draw(void)
{
	int i;

	mouse_show(0);
	for (i = 0; i < LOG_ROWS; i++) {
		fill(g_logx + 2, g_logy + 1 + i, LOG_W - 4, 1, ' ', A_DLG);
		text(g_logx + 2, g_logy + 1 + i, g_log[i], A_DLG);
	}
	mouse_show(1);
}

void tui_log_open(const char *title)
{
	save_screen();
	g_logx = (COLS - LOG_W) / 2;
	g_logy = (ROWS - LOG_H) / 2;
	memset(g_log, 0, sizeof(g_log));
	g_lognl = 0;
	mouse_show(0);
	window(title, g_logx, g_logy, LOG_W, LOG_H);
	put(g_logx, g_logy + LOG_H - 3, 0xC3, A_DLG);
	fill(g_logx + 1, g_logy + LOG_H - 3, LOG_W - 2, 1, 0xC4, A_DLG);
	put(g_logx + LOG_W - 1, g_logy + LOG_H - 3, 0xB4, A_DLG);
	mouse_show(1);
	cursor_show(0);
}

void tui_log(const char *line)
{
	static char parts[8][72];
	int n = wrap(*line ? line : " ", LOG_W - 6, parts, 8), i;

	for (i = 0; i < n; i++) {
		if (g_lognl == LOG_ROWS) {
			memmove(g_log[0], g_log[1], sizeof(g_log[0]) * (LOG_ROWS - 1));
			g_lognl--;
		}
		strcpy(g_log[g_lognl++], i ? "  " : "");
		strcat(g_log[g_lognl - 1], parts[i]);
	}
	log_draw();
}

void tui_progress(int done, int total)
{
	int w = LOG_W - 4, k = total ? (int)((long)done * w / total) : w, y = g_logy + LOG_H - 5;

	mouse_show(0);
	fill(g_logx + 2, y, k, 1, 0xDB, A_BARDONE);
	fill(g_logx + 2 + k, y, w - k, 1, 0xB0, A_BARFILL);
	mouse_show(1);
}

void tui_log_wait(const char *final)
{
	ctl_t ok;
	int bx = g_logx + LOG_W / 2 - 4, by = g_logy + LOG_H - 2, k;

	if (final) {
		tui_log("");
		tui_log(final);
	}
	mouse_show(0);
	text(bx, by, "<", A_HOT);
	label(bx + 1, by, " &OK ", A_DLG, 1);
	text(bx + 5, by, ">", A_HOT);
	mouse_show(1);
	cursor_at(bx + 2, by);
	cursor_show(1);
	memset(&ok, 0, sizeof(ok));
	for (;;) {
		k = get_event();
		if (k == K_ENTER || k == K_ESC || k == ' ' || toupper(k & 0xFF) == 'O' || alt_letter(k) == 'O') {
			break;
		}
		if (k == K_CLICK && g_my == by && g_mx >= bx && g_mx <= bx + 5) {
			break;
		}
	}
	cursor_show(0);
	restore_screen();
}

/* --------------------------------------------------------------- setup */

void tui_status(const char *s)
{
	int x = 1;

	mouse_show(0);
	fill(0, ROWS - 1, COLS, 1, ' ', A_STATUS);
	for (; *s && x < COLS - 1; s++) {
		if (*s == '|') {
			put(x + 1, ROWS - 1, 0xB3, A_STATUS);
			x += 3;
		} else {
			put(x++, ROWS - 1, *s, A_STATUS);
		}
	}
	mouse_show(1);
}

static void desktop(void)
{
	int n = (int)strlen(g_title);

	fill(0, 0, COLS, 1, ' ', A_BAR);
	text((COLS - n) / 2, 0, g_title, A_BAR);
	fill(0, 1, COLS, ROWS - 2, ' ', A_DESK);
}

void tui_init(const char *title)
{
	union REGS r;

	r.h.ah = 0x0F;
	int86(0x10, &r, &r);
	g_old_mode = r.h.al & 0x7F;
	g_mono = g_old_mode == 7;
	if (!g_mono && g_old_mode != 3 && g_old_mode != 2) {
		r.w.ax = 0x0003;
		int86(0x10, &r, &r);
	}
	if (g_mono) {
		g_pal = g_monopal;
	}
	g_vid = (unsigned short __far *)MK_FP(g_mono ? 0xB000 : 0xB800, 0);
	if (!g_mono) {
		r.w.ax = 0x1003;                /* bright backgrounds, no blinking */
		r.h.bl = 0;
		int86(0x10, &r, &r);
	}

	r.w.ax = 0;
	int86(0x33, &r, &r);
	g_mouse = r.w.ax == 0xFFFF;

	strncpy(g_title, title, sizeof(g_title) - 1);
	cursor_show(0);
	desktop();
	tui_status("");
	mouse_show(1);
}

void tui_done(void)
{
	union REGS r;
	int i;

	mouse_show(0);
	if (g_mouse) {
		r.w.ax = 0;
		int86(0x33, &r, &r);
	}
	for (i = 0; i < COLS * ROWS; i++) {
		g_vid[i] = 0x0720;
	}
	if (!g_mono) {
		r.w.ax = 0x1003;
		r.h.bl = 1;
		int86(0x10, &r, &r);
	}
	cursor_at(0, 0);
	cursor_show(1);
}
