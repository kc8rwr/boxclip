/*
 * VBPASTE - type the VirtualBox host clipboard into any DOS program
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Installer and unloader.  The resident part is in pastetsr.c; this part is
 * given back to DOS when VBPASTE goes resident.
 *
 *   VBPASTE               load with the default hotkey, Ctrl+Alt+V
 *   VBPASTE /K:ALT+F12    choose the hotkey
 *   VBPASTE /B:16         paste buffer in KB (default 8)
 *   VBPASTE /R:4          keys typed per timer tick (1-15, default 15)
 *   VBPASTE /U            unload
 */

#include <conio.h>
#include <ctype.h>
#include <dos.h>
#include <i86.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pastetsr.h"
#include "vbox.h"
#include "xlat.h"
#include "dosmem.h"

/* Test builds for shells without 2> (DOSBox): messages to stdout. */
#ifdef VBPASTE_TEST
#undef stderr
#define stderr stdout
#endif

#define VBPASTE_VERSION "1.3"

#define DEFAULT_BUF_KB  8
#define MAX_BUF_KB      48

extern uint8_t __far *plat_dos_pool;

static uint32_t linear(const void __far *p)
{
	return ((uint32_t)FP_SEG(p) << 4) + FP_OFF(p);
}

static void usage(void)
{
	fputs(
		"VBPASTE " VBPASTE_VERSION " - type the VirtualBox host clipboard into DOS programs\n"
		"\n"
		"  VBPASTE            Load; press Ctrl+Alt+V in any program to paste\n"
		"  VBPASTE /K:keys    Choose the hotkey, e.g. /K:ALT+F12 or /K:CTRL+SHIFT+P\n"
		"                     (CTRL, ALT, SHIFT plus a letter, digit or F1-F12)\n"
		"  VBPASTE /B:n       Paste buffer of n KB (2-48, default 8; holds n*512 chars)\n"
		"  VBPASTE /R:n       Keys typed per timer tick (1-15, default 15)\n"
		"  VBPASTE /U         Unload\n"
		"\n"
		"Press the hotkey again while pasting to stop.  Beeps: 1 = nothing to paste\n"
		"(or a Windows DOS box: use the window's Edit > Paste there), 2 = text too big\n"
		"for the buffer, 3 = no host clipboard.\n",
		stderr);
}

/* --- hotkey parsing ------------------------------------------------------- */

static const char letters_scan[26] = {
	0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
	0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C
};

static int parse_hotkey(const char *spec, uint8_t *scan, uint8_t *mods)
{
	char buf[40], *tok;

	if (strlen(spec) >= sizeof(buf)) {
		return -1;
	}
	strcpy(buf, spec);
	strupr(buf);
	*scan = 0;
	*mods = 0;
	for (tok = strtok(buf, "+-"); tok; tok = strtok(NULL, "+-")) {
		if (!strcmp(tok, "CTRL") || !strcmp(tok, "CONTROL")) {
			*mods |= MOD_CTRL;
		} else if (!strcmp(tok, "ALT")) {
			*mods |= MOD_ALT;
		} else if (!strcmp(tok, "SHIFT")) {
			*mods |= MOD_SHIFT;
		} else if (*scan) {
			return -1;                          /* two keys */
		} else if (tok[0] >= 'A' && tok[0] <= 'Z' && !tok[1]) {
			*scan = (uint8_t)letters_scan[tok[0] - 'A'];
		} else if (tok[0] >= '1' && tok[0] <= '9' && !tok[1]) {
			*scan = (uint8_t)(0x02 + tok[0] - '1');
		} else if (tok[0] == '0' && !tok[1]) {
			*scan = 0x0B;
		} else if (tok[0] == 'F' && tok[1]) {
			int n = atoi(tok + 1);

			if (n >= 1 && n <= 10) {
				*scan = (uint8_t)(0x3B + n - 1);
			} else if (n == 11) {
				*scan = 0x57;
			} else if (n == 12) {
				*scan = 0x58;
			} else {
				return -1;
			}
		} else {
			return -1;
		}
	}
	if (!*scan) {
		return -1;
	}
	/* A bare letter or Shift+letter would eat ordinary typing. */
	if (!(*mods & (MOD_CTRL | MOD_ALT)) && !(*scan >= 0x3B && *scan <= 0x58)) {
		return -1;
	}
	return 0;
}

/* --- finding a resident copy ---------------------------------------------- */

static tsrdata_t __far *find_resident(void)
{
	union REGS r;
	struct SREGS s;
	uint16_t mcb, psp_self = _psp;
	uint32_t off = linear(&tsr) - ((uint32_t)psp_self << 4);
	uint8_t old_link;
	tsrdata_t __far *found = 0;

	segread(&s);
	r.h.ah = 0x52;                              /* list of lists */
	int86x(0x21, &r, &r, &s);
	mcb = *(uint16_t __far *)MK_FP(s.es, r.w.bx - 2);

	r.w.ax = 0x5802;                            /* UMB link state */
	int86(0x21, &r, &r);
	old_link = r.h.al;
	r.w.ax = 0x5803;
	r.w.bx = 1;
	int86(0x21, &r, &r);

	for (;;) {
		uint8_t sig = *(uint8_t __far *)MK_FP(mcb, 0);
		uint16_t owner = *(uint16_t __far *)MK_FP(mcb, 1);
		uint16_t size = *(uint16_t __far *)MK_FP(mcb, 3);

		if (sig != 'M' && sig != 'Z') {
			break;
		}
		if (owner == mcb + 1 && owner != psp_self &&
		    (uint32_t)size * 16 > off + sizeof(tsrdata_t)) {
			tsrdata_t __far *t = (tsrdata_t __far *)
				MK_FP(owner + (uint16_t)(off >> 4), (uint16_t)(off & 15));

			if (!_fmemcmp(t->magic, TSR_MAGIC, 8) && t->psp == owner) {
				found = t;
				break;
			}
		}
		if (sig == 'Z') {
			break;
		}
		mcb += size + 1;
	}

	r.w.ax = 0x5803;
	r.w.bx = old_link;
	int86(0x21, &r, &r);
	return found;
}

static int windows_enhanced(void)
{
	union REGS r;

	r.w.ax = 0x1600;
	int86(0x2F, &r, &r);
	return r.h.al != 0x00 && r.h.al != 0x80;
}

/* --- unload ---------------------------------------------------------------- */

static int unload(void)
{
	tsrdata_t __far *t = find_resident();

	if (!t) {
		fputs("VBPASTE: not loaded\n", stderr);
		return 1;
	}
	if (_dos_getvect(0x08) != t->self08 || _dos_getvect(0x09) != t->self09) {
		fputs("VBPASTE: can't unload: a program loaded after it uses the same\n"
		      "         interrupts.  Unload that one first.\n", stderr);
		return 1;
	}
	_disable();
	_dos_setvect(0x08, t->old08);
	_dos_setvect(0x09, t->old09);
	t->feed_len = 0;
	_enable();
	outp(0x61, inp(0x61) & 0xFC);              /* speaker off, just in case */

	if (t->vds_locked) {
		union REGS r;
		struct SREGS s;

		segread(&s);
		r.w.ax = 0x8104;                        /* VDS unlock */
		r.w.dx = 0;
		s.es = FP_SEG(t->vds_dds);
		r.w.di = FP_OFF(t->vds_dds);
		int86x(0x4B, &r, &r, &s);
	}
	_dos_freemem(t->psp);
	fputs("VBPASTE unloaded.\n", stderr);
	return 0;
}

/* --- install --------------------------------------------------------------- */

static const char *key_name(uint8_t mods, uint8_t scan, char *buf)
{
	int i;

	buf[0] = 0;
	if (mods & MOD_CTRL) strcat(buf, "Ctrl+");
	if (mods & MOD_ALT) strcat(buf, "Alt+");
	if (mods & MOD_SHIFT) strcat(buf, "Shift+");
	for (i = 0; i < 26; i++) {
		if ((uint8_t)letters_scan[i] == scan) {
			char k[2] = { 0, 0 };
			k[0] = (char)('A' + i);
			strcat(buf, k);
			return buf;
		}
	}
	if (scan >= 0x02 && scan <= 0x0B) {
		char k[2] = { 0, 0 };
		k[0] = scan == 0x0B ? '0' : (char)('1' + scan - 0x02);
		strcat(buf, k);
	} else if (scan >= 0x3B && scan <= 0x44) {
		sprintf(buf + strlen(buf), "F%d", scan - 0x3B + 1);
	} else if (scan == 0x57) {
		strcat(buf, "F11");
	} else if (scan == 0x58) {
		strcat(buf, "F12");
	}
	return buf;
}

int main(int argc, char **argv)
{
	uint8_t scan = 0x2F, mods = MOD_CTRL | MOD_ALT;   /* Ctrl+Alt+V */
	unsigned buf_kb = DEFAULT_BUF_KB, rate = 15;
	int do_unload = 0, i;
	vbox_t vb;
	int32_t rc;
	const uint16_t *cp;
	uint32_t buf_lin;
	uint16_t buf_seg, paras, env;
	char name[24];

	for (i = 1; i < argc; i++) {
		const char *a = argv[i], *val;

		if (a[0] != '/' && a[0] != '-') {
			usage();
			return 1;
		}
		val = (a[2] == ':') ? a + 3 : a + 2;
		switch (toupper((unsigned char)a[1])) {
		case 'U':
			do_unload = 1;
			break;
		case 'K':
			if (parse_hotkey(val, &scan, &mods)) {
				fprintf(stderr, "VBPASTE: can't use hotkey \"%s\".  Use CTRL and/or ALT\n"
				                "         (optionally SHIFT) plus a letter, digit or F1-F12.\n", val);
				return 1;
			}
			break;
		case 'B':
			buf_kb = (unsigned)atoi(val);
			if (buf_kb < 2 || buf_kb > MAX_BUF_KB) {
				fputs("VBPASTE: /B must be 2-48 (KB)\n", stderr);
				return 1;
			}
			break;
		case 'R':
			rate = (unsigned)atoi(val);
			if (rate < 1 || rate > 15) {
				fputs("VBPASTE: /R must be 1-15\n", stderr);
				return 1;
			}
			break;
		default:
			usage();
			return a[1] == '?' ? 0 : 1;
		}
	}

	if (do_unload) {
		return unload();
	}
	if (find_resident()) {
		fputs("VBPASTE is already loaded (VBPASTE /U unloads it).\n", stderr);
		return 1;
	}
	if (windows_enhanced()) {
		fputs("VBPASTE: load it before Windows (e.g. in AUTOEXEC.BAT).  In a Windows\n"
		      "         DOS box, the window's Edit > Paste types the clipboard.\n", stderr);
		return 1;
	}

	/* Find the device and lock the resident request area. */
	plat_dos_pool = tsr.pool;
#ifdef VBPASTE_TEST
	/* Test builds (DOSBox): no device; exercise install/unload only. */
	memset(&vb, 0, sizeof(vb));
	vb.slot[VBOX_SLOT_CALL] = tsr.pool;
	rc = 0;
#else
	rc = vbox_open(&vb);
#endif
	if (rc < 0) {
		fputs(rc == -1 ? "VBPASTE: VirtualBox guest device not found\n"
		               : "VBPASTE: couldn't set up the VirtualBox guest device\n", stderr);
		return 1;
	}
	tsr.iobase = vb.iobase;
	tsr.slot = (uint8_t __far *)vb.slot[VBOX_SLOT_CALL];
	tsr.slot_phys = vb.slot_phys[VBOX_SLOT_CALL];
	tsr.vds_locked = vb.vds_locked;
	_fmemcpy(tsr.vds_dds, vb.vds_dds, sizeof(tsr.vds_dds));

	/* Paste buffer: right after the resident part. */
	buf_seg = (uint16_t)((linear(&res_end) + 1 + 15) >> 4);
	buf_lin = (uint32_t)buf_seg << 4;
	tsr.buf = (uint8_t __far *)MK_FP(buf_seg, 0);
	tsr.buf_lin = buf_lin;
	tsr.buf_size = (uint16_t)(buf_kb * 1024u);

	cp = cp_table(dos_codepage());
	if (!cp) {
		cp = cp_table(437);
	}
	_fmemcpy(tsr.cp, cp, sizeof(tsr.cp));
	tsr.rate = (uint8_t)rate;
	tsr.psp = _psp;
	tsr.feed_pos = tsr.feed_len = 0;
	tsr.pending = 0;

	/* Give back the environment block. */
	env = *(uint16_t __far *)MK_FP(_psp, 0x2C);
	if (env) {
		_dos_freemem(env);
		*(uint16_t __far *)MK_FP(_psp, 0x2C) = 0;
	}

	printf("VBPASTE " VBPASTE_VERSION " loaded: press %s to type the host clipboard\n"
	       "(%u KB buffer, about %u characters).  VBPASTE /U unloads.\n",
	       key_name(mods, scan, name), buf_kb, buf_kb * 512u);

	paras = (uint16_t)(((buf_lin + tsr.buf_size + 15) >> 4) - _psp);

	tsr.self08 = tsr_int08;
	tsr.self09 = tsr_int09;
	tsr.old08 = _dos_getvect(0x08);
	tsr.old09 = _dos_getvect(0x09);
	_disable();
	_dos_setvect(0x08, tsr_int08);
	_dos_setvect(0x09, tsr_int09);
	tsr.hot_mods = mods;
	tsr.hot_scan = scan;                        /* armed last */
	_enable();

	fflush(stdout);                             /* _dos_keep doesn't flush */
	fflush(stderr);
	_dos_keep(0, paras);
	return 0;
}
