/*
 * BOXPASTE - type the VirtualBox host clipboard into any DOS program
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Installer and unloader.  The resident part is in pastetsr.c; this part is
 * given back to DOS when BOXPASTE goes resident.
 *
 *   BOXPASTE               load with the default hotkey, Ctrl+Alt+V
 *   BOXPASTE /K:ALT+F12    choose the hotkey
 *   BOXPASTE /B:16         paste buffer in KB (default 8)
 *   BOXPASTE /R:4          keys typed per timer tick (1-15, default 15)
 *   BOXPASTE /L            stay in conventional memory (default: upper memory
 *                          when there is room)
 *   BOXPASTE /X:STRIP      characters outside the code page: CONVERT (default,
 *                          look-alikes), STRIP or RAW (UTF-8).  Changes a
 *                          loaded copy too.  SET BOXCLIP=/X:mode sets a default.
 *   BOXPASTE /U            unload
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
#include "translit.h"
#include "dosmem.h"

/* Test builds for shells without 2> (DOSBox): messages to stdout. */
#ifdef BOXPASTE_TEST
#undef stderr
#define stderr stdout
#endif

#define BOXPASTE_VERSION "1.7"

#define DEFAULT_BUF_KB  8
#define MAX_BUF_KB      48

extern uint8_t __far *plat_dos_pool;
extern unsigned plat_dos_area;

static uint32_t linear(const void __far *p)
{
	return ((uint32_t)FP_SEG(p) << 4) + FP_OFF(p);
}

static void usage(void)
{
	fputs(
		"BOXPASTE " BOXPASTE_VERSION " - type the VirtualBox host clipboard into DOS programs\n"
		"\n"
		"  BOXPASTE            Load; press Ctrl+Alt+V in any program to paste\n"
		"  BOXPASTE /K:keys    Choose the hotkey, e.g. /K:ALT+F12 or /K:CTRL+SHIFT+P\n"
		"                      (CTRL, ALT, SHIFT plus a letter, digit or F1-F12)\n"
		"  BOXPASTE /B:n       Paste buffer of n KB (2-48, default 8; holds n*512 chars)\n"
		"  BOXPASTE /R:n       Keys typed per timer tick (1-15, default 15)\n"
		"  BOXPASTE /L         Stay in conventional memory (default: load high)\n"
		"  BOXPASTE /X:mode    Characters the code page lacks: CONVERT to look-alikes\n"
		"                      (default), STRIP them or RAW (UTF-8 bytes).  Also\n"
		"                      changes a loaded BOXPASTE.  SET BOXCLIP=/X:mode sets\n"
		"                      the default.\n"
		"  BOXPASTE /U         Unload\n"
		"\n"
		"Press the hotkey again while pasting to stop.  When nothing can be typed,\n"
		"BOXPASTE beeps and shows the reason at the top right of the screen.\n",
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

/* A block of upper memory, or 0 if there is none big enough. */
static uint16_t alloc_umb(uint16_t paras)
{
	union REGS r;
	uint16_t old_strategy, seg = 0;
	uint8_t old_link;

	r.w.ax = 0x5800;                            /* get allocation strategy */
	int86(0x21, &r, &r);
	if (r.w.cflag) {
		return 0;                               /* DOS < 5 */
	}
	old_strategy = r.w.ax;
	r.w.ax = 0x5802;                            /* get UMB link state */
	int86(0x21, &r, &r);
	old_link = r.h.al;

	r.w.ax = 0x5803;                            /* link UMBs */
	r.w.bx = 1;
	int86(0x21, &r, &r);
	r.w.ax = 0x5801;                            /* best fit, upper memory only */
	r.w.bx = 0x41;
	int86(0x21, &r, &r);

	r.h.ah = 0x48;
	r.w.bx = paras;
	int86(0x21, &r, &r);
	if (!r.w.cflag) {
		seg = r.w.ax;
	}

	r.w.ax = 0x5801;
	r.w.bx = old_strategy;
	int86(0x21, &r, &r);
	r.w.ax = 0x5803;
	r.w.bx = old_link;
	int86(0x21, &r, &r);

	if (seg && seg < 0xA000) {                  /* got low memory after all */
		_dos_freemem(seg);
		seg = 0;
	}
	return seg;
}

static void set_psp(uint16_t psp)
{
	union REGS r;

	r.h.ah = 0x50;
	r.w.bx = psp;
	int86(0x21, &r, &r);
}

/* --- unload ---------------------------------------------------------------- */

static int unload(void)
{
	tsrdata_t __far *t = find_resident();

	if (!t) {
		fputs("BOXPASTE: not loaded\n", stderr);
		return 1;
	}
	if (_dos_getvect(0x08) != t->self08 || _dos_getvect(0x09) != t->self09) {
		fputs("BOXPASTE: can't unload: a program loaded after it uses the same\n"
		      "         interrupts.  Unload that one first.\n", stderr);
		return 1;
	}
	_disable();
	_dos_setvect(0x08, t->old08);
	_dos_setvect(0x09, t->old09);
	t->feed_len = 0;
	t->pend_len = 0;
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
	fputs("BOXPASTE unloaded.\n", stderr);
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
	int do_unload = 0, load_low = 0, i, mode = -1, others = 0;
	vbox_t vb;
	int32_t rc;
	const uint16_t *cp;
	uint32_t buf_lin;
	uint16_t buf_seg, env;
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
		case 'X':
			mode = xl_parse_mode(val);
			if (mode < 0) {
				fputs("BOXPASTE: /X must be CONVERT, STRIP or RAW\n", stderr);
				return 1;
			}
			break;
		case 'L':
			load_low = 1;
			others = 1;
			break;
		case 'K':
			if (parse_hotkey(val, &scan, &mods)) {
				fprintf(stderr, "BOXPASTE: can't use hotkey \"%s\".  Use CTRL and/or ALT\n"
				                "         (optionally SHIFT) plus a letter, digit or F1-F12.\n", val);
				return 1;
			}
			others = 1;
			break;
		case 'B':
			buf_kb = (unsigned)atoi(val);
			if (buf_kb < 2 || buf_kb > MAX_BUF_KB) {
				fputs("BOXPASTE: /B must be 2-48 (KB)\n", stderr);
				return 1;
			}
			others = 1;
			break;
		case 'R':
			rate = (unsigned)atoi(val);
			if (rate < 1 || rate > 15) {
				fputs("BOXPASTE: /R must be 1-15\n", stderr);
				return 1;
			}
			others = 1;
			break;
		default:
			usage();
			return a[1] == '?' ? 0 : 1;
		}
	}

	if (do_unload) {
		return unload();
	}
	{
		tsrdata_t __far *t = find_resident();

		if (t && mode >= 0 && !others) {
			t->mode = (uint8_t)mode;
			fprintf(stderr, "BOXPASTE: characters outside the code page: %s\n",
			        xl_mode_names[mode]);
			return 0;
		}
		if (t) {
			fputs("BOXPASTE is already loaded (BOXPASTE /U unloads it; /X can change\n"
			      "        a loaded copy).\n", stderr);
			return 1;
		}
	}
	if (mode < 0) {
		mode = xl_env_mode();
		if (mode < 0) {
			mode = XL_CONVERT;
		}
	}
	if (windows_enhanced()) {
		fputs("BOXPASTE: load it before Windows (e.g. in AUTOEXEC.BAT).  In a Windows\n"
		      "         DOS box, the window's Edit > Paste types the clipboard.\n", stderr);
		return 1;
	}

	{
		uint16_t psp = _psp, new_psp, delta, res_paras, buf_paras, total;
		uint32_t res_bytes = linear(&res_end) + 1 - ((uint32_t)psp << 4);

		res_paras = (uint16_t)((res_bytes + 15) >> 4);
		buf_paras = (uint16_t)(((uint32_t)buf_kb * 1024u + 15) >> 4);
		total = res_paras + buf_paras;

		/* Upper memory if there is room (and we aren't there already). */
		new_psp = psp;
		if (!load_low && psp < 0xA000) {
			uint16_t umb = alloc_umb(total);

			if (umb) {
				new_psp = umb;
			}
		}
		delta = new_psp - psp;

		/* Everything below is set up for where the resident part will finally
		 * live: a far pointer into our image maps to the same offset, delta
		 * paragraphs further on. */
#define RELOC(p) MK_FP(FP_SEG(p) + delta, FP_OFF(p))

		plat_dos_pool = (uint8_t __far *)RELOC(tsr.pool);
		plat_dos_area = TSR_AREA_SIZE;
#ifdef BOXPASTE_TEST
		/* Test builds (DOSBox): no device; exercise install/unload only. */
		memset(&vb, 0, sizeof(vb));
		vb.slot[VBOX_SLOT_CALL] = plat_dos_pool;
		rc = 0;
#else
		rc = vbox_open(&vb);
#endif
		if (rc < 0) {
			if (new_psp != psp) {
				_dos_freemem(new_psp);
			}
			fputs(rc == -1 ? "BOXPASTE: VirtualBox guest device not found\n"
			               : "BOXPASTE: couldn't set up the VirtualBox guest device\n", stderr);
			return 1;
		}
		tsr.iobase = vb.iobase;
		tsr.slot = (uint8_t __far *)vb.slot[VBOX_SLOT_CALL];
		tsr.slot_phys = vb.slot_phys[VBOX_SLOT_CALL];
		tsr.vds_locked = vb.vds_locked;
		_fmemcpy(tsr.vds_dds, vb.vds_dds, sizeof(tsr.vds_dds));

		/* Paste buffer: right after the resident part. */
		buf_seg = new_psp + res_paras;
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
		tsr.marker = 1;
		tsr.psp = new_psp;
		tsr.feed_pos = tsr.feed_len = 0;
		tsr.pend_pos = tsr.pend_len = 0;
		tsr.mode = (uint8_t)mode;
		tsr.pending = 0;
		tsr.hot_mods = mods;
		tsr.hot_scan = scan;

		tsr.self08 = (isr_t)RELOC(tsr_int08);
		tsr.self09 = (isr_t)RELOC(tsr_int09);
		tsr.old08 = _dos_getvect(0x08);
		tsr.old09 = _dos_getvect(0x09);
		tsr_old08 = tsr.old08;                  /* used by the stubs */
		tsr_old09 = tsr.old09;

		/* Give back the environment block. */
		env = *(uint16_t __far *)MK_FP(psp, 0x2C);
		if (env) {
			_dos_freemem(env);
			*(uint16_t __far *)MK_FP(psp, 0x2C) = 0;
		}

		if (new_psp != psp) {
			/* Copy PSP and resident part up, and make the new block its own. */
			uint8_t __far *new_mcb = (uint8_t __far *)MK_FP(new_psp - 1, 0);
			uint8_t __far *old_mcb = (uint8_t __far *)MK_FP(psp - 1, 0);

			_fmemcpy(MK_FP(new_psp, 0), MK_FP(psp, 0), (unsigned)res_bytes);
			*(uint16_t __far *)(new_mcb + 1) = new_psp;
			_fmemcpy(new_mcb + 8, old_mcb + 8, 8);
		}

		printf("BOXPASTE " BOXPASTE_VERSION " loaded %s: press %s to type the host clipboard\n"
		       "(%u KB buffer, about %u characters).  BOXPASTE /U unloads.\n",
		       new_psp >= 0xA000 ? "high" : "low",
		       key_name(mods, scan, name), buf_kb, buf_kb * 512u);
		if (mode != XL_CONVERT) {
			printf("Characters outside the code page: %s.\n", xl_mode_names[mode]);
		}
		fflush(stdout);                         /* _dos_keep doesn't flush */
		fflush(stderr);

		_disable();
		_dos_setvect(0x08, (isr_t)RELOC(tsr_int08));
		_dos_setvect(0x09, (isr_t)RELOC(tsr_int09));
		_enable();
#undef RELOC

		if (new_psp != psp) {
			/* Become the copy, free the original, stay resident.  Nothing may
			 * allocate memory between freeing and the keep call. */
			set_psp(new_psp);
			_dos_freemem(psp);
		}
		_dos_keep(0, total);
	}
	return 0;
}
