/*
 * BOXCLIP - HTML <-> RTF conversion for the Windows 3.x clipboard
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * See rtf.h.  Neither converter is a full parser: they read what browsers,
 * office suites and Windows 3.x word processors put on the clipboard and
 * skip anything they don't understand.  State is kept in static variables
 * rather than on the stack (BOXCLIPW has a small stack).
 */

#include <string.h>
#include "rtf.h"
#include "xlat.h"
#include "translit.h"

#define H RTF_HUGE

/* ================================================================= output */

static uint8_t H *o_p;
static uint32_t o_n;

static void put(char c)
{
	if (o_p) {
		o_p[o_n] = (uint8_t)c;
	}
	o_n++;
}

static void puts_(const char *s)
{
	while (*s) {
		put(*s++);
	}
}

static void put_num(long v)
{
	char buf[12];
	int i = 0;
	unsigned long u;

	if (v < 0) {
		put('-');
		u = (unsigned long)-v;
	} else {
		u = (unsigned long)v;
	}
	do {
		buf[i++] = (char)('0' + u % 10);
		u /= 10;
	} while (u);
	while (i) {
		put(buf[--i]);
	}
}

static void put_hex2(unsigned b)
{
	static const char hex[] = "0123456789abcdef";

	put(hex[(b >> 4) & 15]);
	put(hex[b & 15]);
}

static void put_utf8(uint32_t u)
{
	if (u < 0x80) {
		put((char)u);
	} else if (u < 0x800) {
		put((char)(0xC0 | (u >> 6)));
		put((char)(0x80 | (u & 0x3F)));
	} else if (u < 0x10000UL) {
		put((char)(0xE0 | (u >> 12)));
		put((char)(0x80 | ((u >> 6) & 0x3F)));
		put((char)(0x80 | (u & 0x3F)));
	} else {
		put((char)(0xF0 | (u >> 18)));
		put((char)(0x80 | ((u >> 12) & 0x3F)));
		put((char)(0x80 | ((u >> 6) & 0x3F)));
		put((char)(0x80 | (u & 0x3F)));
	}
}

static int lower(int c)
{
	return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int is_alpha(int c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int is_digit(int c)
{
	return c >= '0' && c <= '9';
}

static int is_space(uint32_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}

/* ============================================================ HTML -> RTF */

/* --- input: UTF-8 or UTF-16LE, decoded to code points --- */

static const uint8_t H *i_p;
static uint32_t i_pos, i_len;
static int i_utf16;

static uint32_t next_cp(void)
{
	uint32_t c;
	int extra, k;

	if (i_utf16) {
		uint32_t lo;

		if (i_pos + 1 >= i_len) {
			i_pos = i_len;
			return 0;
		}
		c = i_p[i_pos] | ((uint32_t)i_p[i_pos + 1] << 8);
		i_pos += 2;
		if (c >= 0xD800 && c <= 0xDBFF && i_pos + 1 < i_len) {
			lo = i_p[i_pos] | ((uint32_t)i_p[i_pos + 1] << 8);
			if (lo >= 0xDC00 && lo <= 0xDFFF) {
				i_pos += 2;
				c = 0x10000UL + ((c - 0xD800) << 10) + (lo - 0xDC00);
			}
		}
		return c;
	}
	if (i_pos >= i_len) {
		return 0;
	}
	c = i_p[i_pos++];
	if (c < 0x80) {
		return c;
	}
	if ((c & 0xE0) == 0xC0) {
		extra = 1;
		c &= 0x1F;
	} else if ((c & 0xF0) == 0xE0) {
		extra = 2;
		c &= 0x0F;
	} else if ((c & 0xF8) == 0xF0) {
		extra = 3;
		c &= 0x07;
	} else {
		return 0xFFFD;
	}
	for (k = 0; k < extra; k++) {
		if (i_pos >= i_len || (i_p[i_pos] & 0xC0) != 0x80) {
			return 0xFFFD;
		}
		c = (c << 6) | (i_p[i_pos++] & 0x3F);
	}
	return c;
}

static uint32_t peek_cp(void)
{
	uint32_t save = i_pos, c = next_cp();

	i_pos = save;
	return c;
}

static int at_end(void)
{
	return i_pos >= i_len || (i_utf16 && i_pos + 1 >= i_len);
}

/* --- entities --- */

/* Names of U+00A0 to U+00FF, in order. */
static const char *const latin1_names[96] = {
	"nbsp", "iexcl", "cent", "pound", "curren", "yen", "brvbar", "sect",
	"uml", "copy", "ordf", "laquo", "not", "shy", "reg", "macr",
	"deg", "plusmn", "sup2", "sup3", "acute", "micro", "para", "middot",
	"cedil", "sup1", "ordm", "raquo", "frac14", "frac12", "frac34", "iquest",
	"Agrave", "Aacute", "Acirc", "Atilde", "Auml", "Aring", "AElig", "Ccedil",
	"Egrave", "Eacute", "Ecirc", "Euml", "Igrave", "Iacute", "Icirc", "Iuml",
	"ETH", "Ntilde", "Ograve", "Oacute", "Ocirc", "Otilde", "Ouml", "times",
	"Oslash", "Ugrave", "Uacute", "Ucirc", "Uuml", "Yacute", "THORN", "szlig",
	"agrave", "aacute", "acirc", "atilde", "auml", "aring", "aelig", "ccedil",
	"egrave", "eacute", "ecirc", "euml", "igrave", "iacute", "icirc", "iuml",
	"eth", "ntilde", "ograve", "oacute", "ocirc", "otilde", "ouml", "divide",
	"oslash", "ugrave", "uacute", "ucirc", "uuml", "yacute", "thorn", "yuml"
};

static const struct { const char *name; uint16_t u; } other_names[] = {
	{ "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' },
	{ "ndash", 0x2013 }, { "mdash", 0x2014 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 },
	{ "sbquo", 0x201A }, { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "bdquo", 0x201E },
	{ "dagger", 0x2020 }, { "Dagger", 0x2021 }, { "bull", 0x2022 }, { "hellip", 0x2026 },
	{ "permil", 0x2030 }, { "prime", 0x2032 }, { "Prime", 0x2033 }, { "lsaquo", 0x2039 },
	{ "rsaquo", 0x203A }, { "euro", 0x20AC }, { "trade", 0x2122 }, { "minus", 0x2212 },
	{ "ensp", 0x2002 }, { "emsp", 0x2003 }, { "thinsp", 0x2009 }, { "zwnj", 0x200C },
	{ "zwj", 0x200D }, { "lrm", 0x200E }, { "rlm", 0x200F }, { "OElig", 0x152 },
	{ "oelig", 0x153 }, { "Scaron", 0x160 }, { "scaron", 0x161 }, { "Yuml", 0x178 },
	{ "fnof", 0x192 }, { "circ", 0x2C6 }, { "tilde", 0x2DC }, { "larr", 0x2190 },
	{ "rarr", 0x2192 }, { "uarr", 0x2191 }, { "darr", 0x2193 }, { "nbsp", 0xA0 },
	{ 0, 0 }
};

static uint32_t entity_value(const char *name)
{
	int i;

	for (i = 0; other_names[i].name; i++) {
		if (!strcmp(name, other_names[i].name)) {
			return other_names[i].u;
		}
	}
	for (i = 0; i < 96; i++) {
		if (!strcmp(name, latin1_names[i])) {
			return 0xA0 + (uint32_t)i;
		}
	}
	return 0;
}

/* Called after '&'.  Returns the character, or '&' (input left alone) if it
 * isn't an entity we know. */
static uint32_t read_entity(void)
{
	uint32_t save = i_pos, c, v = 0;
	char name[12];
	int n = 0;

	c = next_cp();
	if (c == '#') {
		int hex = 0, digits = 0;

		c = next_cp();
		if (c == 'x' || c == 'X') {
			hex = 1;
			c = next_cp();
		}
		for (;;) {
			int d;

			if (is_digit((int)c)) {
				d = (int)c - '0';
			} else if (hex && lower((int)c) >= 'a' && lower((int)c) <= 'f') {
				d = lower((int)c) - 'a' + 10;
			} else {
				break;
			}
			if (v < 0x110000UL) {
				v = v * (hex ? 16 : 10) + (uint32_t)d;
			}
			digits++;
			c = next_cp();
		}
		if (!digits) {
			i_pos = save;
			return '&';
		}
		if (c != ';' && c != 0) {
			i_pos -= i_utf16 ? 2 : 1;   /* c was ASCII: one unit back */
		}
		if (v == 0 || v >= 0x110000UL) {
			v = 0xFFFD;
		}
		/* Windows-1252 numbers that pages sometimes use for quotes etc. */
		if (v >= 0x80 && v < 0xA0) {
			static const uint16_t w1252[32] = {
				0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
				0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
				0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
				0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178
			};
			v = w1252[v - 0x80] ? w1252[v - 0x80] : 0xFFFD;
		}
		return v;
	}
	while (n < 10 && (is_alpha((int)c) || is_digit((int)c))) {
		name[n++] = (char)c;
		c = next_cp();
	}
	name[n] = '\0';
	v = n ? entity_value(name) : 0;
	if (!v) {
		i_pos = save;
		return '&';
	}
	if (c != ';') {
		i_pos -= (c && c < 0x80) ? (i_utf16 ? 2 : 1) : 0;
		if (c >= 0x80) {
			/* Rare: re-read from the start of the name to be exact. */
			uint32_t want = (uint32_t)n;

			i_pos = save;
			while (want--) {
				next_cp();
			}
		}
	}
	return v;
}

/* --- element table --- */

enum {
	K_INLINE,       /* formatting only */
	K_BLOCK,        /* starts/ends a paragraph */
	K_LIST,         /* ul / ol */
	K_ITEM,         /* li */
	K_PRE,
	K_CELL,         /* td / th */
	K_ROW,          /* tr */
	K_TABLE,
	K_SKIP,         /* contents ignored (head, svg, ...) */
	K_RAW,          /* contents ignored up to the end tag (script, style, ...) */
	K_VOID,         /* no end tag (img, meta, ...) */
	K_BR,
	K_HR,
	K_OTHER         /* no effect of its own, but nests (span, a, font, ...) */
};

/* Paragraph spacing styles. */
enum { SP_NONE, SP_PARA, SP_HEAD };

/* Generic fonts: the first three entries of the RTF font table. */
enum { F_SERIF, F_MONO, F_SANS };

typedef struct {
	const char *name;
	uint8_t kind;
	int8_t bold, italic, under, strike;
	int8_t vpos;            /* 1 super, 2 sub, 0 normal, -1 unchanged */
	int8_t font;            /* F_xxx, -1 unchanged */
	uint8_t size;           /* half points, 0 unchanged */
	uint8_t space;          /* SP_xxx */
} elem_t;

#define U -1
static const elem_t elems[] = {
	/* name       kind      b  i  u  s  v  f       size sp */
	{ "b",        K_INLINE, 1, U, U, U, U, U,      0, 0 },
	{ "strong",   K_INLINE, 1, U, U, U, U, U,      0, 0 },
	{ "i",        K_INLINE, U, 1, U, U, U, U,      0, 0 },
	{ "em",       K_INLINE, U, 1, U, U, U, U,      0, 0 },
	{ "cite",     K_INLINE, U, 1, U, U, U, U,      0, 0 },
	{ "var",      K_INLINE, U, 1, U, U, U, U,      0, 0 },
	{ "dfn",      K_INLINE, U, 1, U, U, U, U,      0, 0 },
	{ "address",  K_BLOCK,  U, 1, U, U, U, U,      0, 0 },
	{ "u",        K_INLINE, U, U, 1, U, U, U,      0, 0 },
	{ "ins",      K_INLINE, U, U, 1, U, U, U,      0, 0 },
	{ "s",        K_INLINE, U, U, U, 1, U, U,      0, 0 },
	{ "strike",   K_INLINE, U, U, U, 1, U, U,      0, 0 },
	{ "del",      K_INLINE, U, U, U, 1, U, U,      0, 0 },
	{ "sup",      K_INLINE, U, U, U, U, 1, U,      0, 0 },
	{ "sub",      K_INLINE, U, U, U, U, 2, U,      0, 0 },
	{ "code",     K_INLINE, U, U, U, U, U, F_MONO, 0, 0 },
	{ "tt",       K_INLINE, U, U, U, U, U, F_MONO, 0, 0 },
	{ "kbd",      K_INLINE, U, U, U, U, U, F_MONO, 0, 0 },
	{ "samp",     K_INLINE, U, U, U, U, U, F_MONO, 0, 0 },
	{ "small",    K_INLINE, U, U, U, U, U, U,      20, 0 },
	{ "big",      K_INLINE, U, U, U, U, U, U,      28, 0 },
	{ "mark",     K_INLINE, U, U, U, U, U, U,      0, 0 },
	{ "h1",       K_BLOCK,  1, U, U, U, U, U,      36, SP_HEAD },
	{ "h2",       K_BLOCK,  1, U, U, U, U, U,      30, SP_HEAD },
	{ "h3",       K_BLOCK,  1, U, U, U, U, U,      26, SP_HEAD },
	{ "h4",       K_BLOCK,  1, U, U, U, U, U,      24, SP_HEAD },
	{ "h5",       K_BLOCK,  1, U, U, U, U, U,      20, SP_HEAD },
	{ "h6",       K_BLOCK,  1, U, U, U, U, U,      18, SP_HEAD },
	{ "p",        K_BLOCK,  U, U, U, U, U, U,      0, SP_PARA },
	{ "div",      K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "blockquote", K_BLOCK, U, U, U, U, U, U,     0, SP_PARA },
	{ "center",   K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "section",  K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "article",  K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "header",   K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "footer",   K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "main",     K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "nav",      K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "aside",    K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "figure",   K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "figcaption", K_BLOCK, U, U, U, U, U, U,     0, 0 },
	{ "dl",       K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "dt",       K_BLOCK,  1, U, U, U, U, U,      0, 0 },
	{ "dd",       K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "caption",  K_BLOCK,  1, U, U, U, U, U,      0, 0 },
	{ "form",     K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "fieldset", K_BLOCK,  U, U, U, U, U, U,      0, 0 },
	{ "legend",   K_BLOCK,  1, U, U, U, U, U,      0, 0 },
	{ "table",    K_TABLE,  U, U, U, U, U, U,      0, 0 },
	{ "ul",       K_LIST,   U, U, U, U, U, U,      0, 0 },
	{ "ol",       K_LIST,   U, U, U, U, U, U,      0, 0 },
	{ "menu",     K_LIST,   U, U, U, U, U, U,      0, 0 },
	{ "dir",      K_LIST,   U, U, U, U, U, U,      0, 0 },
	{ "li",       K_ITEM,   U, U, U, U, U, U,      0, 0 },
	{ "pre",      K_PRE,    U, U, U, U, U, F_MONO, 0, 0 },
	{ "listing",  K_PRE,    U, U, U, U, U, F_MONO, 0, 0 },
	{ "xmp",      K_PRE,    U, U, U, U, U, F_MONO, 0, 0 },
	{ "td",       K_CELL,   U, U, U, U, U, U,      0, 0 },
	{ "th",       K_CELL,   1, U, U, U, U, U,      0, 0 },
	{ "tr",       K_ROW,    U, U, U, U, U, U,      0, 0 },
	{ "head",     K_SKIP,   U, U, U, U, U, U,      0, 0 },
	{ "svg",      K_SKIP,   U, U, U, U, U, U,      0, 0 },
	{ "math",     K_SKIP,   U, U, U, U, U, U,      0, 0 },
	{ "select",   K_SKIP,   U, U, U, U, U, U,      0, 0 },
	{ "object",   K_SKIP,   U, U, U, U, U, U,      0, 0 },
	{ "noscript", K_SKIP,   U, U, U, U, U, U,      0, 0 },
	{ "template", K_SKIP,   U, U, U, U, U, U,      0, 0 },
	{ "script",   K_RAW,    U, U, U, U, U, U,      0, 0 },
	{ "style",    K_RAW,    U, U, U, U, U, U,      0, 0 },
	{ "title",    K_RAW,    U, U, U, U, U, U,      0, 0 },
	{ "textarea", K_RAW,    U, U, U, U, U, U,      0, 0 },
	{ "br",       K_BR,     U, U, U, U, U, U,      0, 0 },
	{ "hr",       K_HR,     U, U, U, U, U, U,      0, 0 },
	{ "img",      K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "meta",     K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "link",     K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "input",    K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "wbr",      K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "col",      K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "area",     K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "base",     K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "source",   K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "embed",    K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "param",    K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ "track",    K_VOID,   U, U, U, U, U, U,      0, 0 },
	{ 0,          K_OTHER,  U, U, U, U, U, U,      0, 0 }   /* anything else */
};

static const elem_t *find_elem(const char *name)
{
	const elem_t *e;

	for (e = elems; e->name; e++) {
		if (!strcmp(name, e->name)) {
			break;
		}
	}
	return e;
}

/* --- open element stack --- */

#define MAX_DEPTH 40
#define NOSET (-32767)          /* paragraph measurement not given */

typedef struct {
	char name[12];
	uint8_t kind;
	int8_t bold, italic, under, strike, vpos;
	int8_t dbl;             /* double underline: 1 yes, 0 no, -1 unchanged */
	int8_t caps;            /* 1 all caps, 2 small caps, 0 none, -1 unchanged */
	int8_t font;            /* RTF font index, -1 unchanged */
	int8_t color;           /* colour table index, 0 automatic, -1 unchanged */
	int8_t bg;              /* background colour index, 0 none, -1 unchanged */
	uint8_t size, space;
	int8_t align;           /* 0 left, 1 centre, 2 right, 3 justify, -1 unchanged */
	uint8_t flags;
	int16_t counter;        /* ol: last item number */
	int16_t li, ri, fi, sb, sa, sl;     /* twips, or NOSET */
} open_t;

/* open_t.flags */
#define FL_LINK     1           /* this <a> started the current link */
#define FL_REALROW  2           /* a row of a real RTF table */
#define FL_BORDER   4           /* <table>: draw cell borders */
#define FL_HIDDEN   8           /* display:none, visibility:hidden, hidden */

static open_t st[MAX_DEPTH];
static int depth;
static int skip_depth;          /* inside K_SKIP elements */

/* Character state written to the RTF so far. */
typedef struct {
	int8_t bold, italic, under, strike, vpos, caps, font, color, bg;
	uint8_t size;
} chars_t;

static chars_t cur;

/* Paragraph state. */
static int para_open;           /* a paragraph has been started ... */
static int par_pending;         /* ... and still needs its \par */
static int need_break;          /* next content starts a new paragraph */
static int pending_space;       /* collapsed white space before the next text */
static int line_empty;          /* nothing written since the last line start */
static int item_mark;           /* bullet/number pending: 0 none, -1 bullet, n */
static int row_cells;           /* cells in the current tab-separated row */
static int pre_skip_nl;         /* drop a newline right after <pre> */

static const uint16_t *g_hi;
unsigned rtf_xl_mode = XL_CONVERT;
static int collecting;          /* first pass: gather colours, fonts, tables */
static uint32_t g_textn;        /* visible characters written */

static int in_pre(void)
{
	int k;

	for (k = depth - 1; k >= 0; k--) {
		if (st[k].kind == K_PRE) {
			return 1;
		}
	}
	return 0;
}

/* --- colours ---
 * The colour and font tables come first in the RTF, and a table's cell
 * positions come before its cells, so html_to_rtf() reads the HTML once
 * to collect all that, then again to write. */

#define MAX_COLORS 32

static uint32_t colors[MAX_COLORS];     /* 0xRRGGBB */
static int ncolors;

static const struct { const char *name; uint32_t rgb; } color_names[] = {
	{ "black", 0x000000UL }, { "silver", 0xC0C0C0UL }, { "gray", 0x808080UL },
	{ "grey", 0x808080UL }, { "white", 0xFFFFFFUL }, { "maroon", 0x800000UL },
	{ "red", 0xFF0000UL }, { "purple", 0x800080UL }, { "fuchsia", 0xFF00FFUL },
	{ "magenta", 0xFF00FFUL }, { "green", 0x008000UL }, { "lime", 0x00FF00UL },
	{ "olive", 0x808000UL }, { "yellow", 0xFFFF00UL }, { "navy", 0x000080UL },
	{ "blue", 0x0000FFUL }, { "teal", 0x008080UL }, { "aqua", 0x00FFFFUL },
	{ "cyan", 0x00FFFFUL }, { "orange", 0xFFA500UL }, { "brown", 0xA52A2AUL },
	{ "pink", 0xFFC0CBUL }, { "darkred", 0x8B0000UL }, { "darkgreen", 0x006400UL },
	{ "darkblue", 0x00008BUL }, { "darkgray", 0xA9A9A9UL }, { "darkgrey", 0xA9A9A9UL },
	{ "lightgray", 0xD3D3D3UL }, { "lightgrey", 0xD3D3D3UL }, { "gold", 0xFFD700UL },
	{ "darkorange", 0xFF8C00UL }, { "indigo", 0x4B0082UL }, { "violet", 0xEE82EEUL },
	{ "crimson", 0xDC143CUL }, { "royalblue", 0x4169E1UL }, { "steelblue", 0x4682B4UL },
	{ "forestgreen", 0x228B22UL }, { "seagreen", 0x2E8B57UL }, { "dimgray", 0x696969UL },
	{ "lightyellow", 0xFFFFE0UL }, { "lightblue", 0xADD8E6UL }, { "lightgreen", 0x90EE90UL },
	{ 0, 0 }
};

static int hex_val(int c)
{
	c = lower(c);
	return is_digit(c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

/* Reads a CSS colour (lower case).  @returns 1 and sets *rgb, or 0. */
static int parse_color(const char *v, uint32_t *rgb)
{
	int k, d[6];

	while (*v == ' ') {
		v++;
	}
	if (*v == '#') {
		v++;
		for (k = 0; k < 6 && hex_val(v[k]) >= 0; k++) {
			d[k] = hex_val(v[k]);
		}
		if (k == 6) {
			*rgb = ((uint32_t)(d[0] * 16 + d[1]) << 16) | ((uint32_t)(d[2] * 16 + d[3]) << 8) |
			       (uint32_t)(d[4] * 16 + d[5]);
			return 1;
		}
		if (k == 3 || k == 4) {         /* #rgb, #rgba */
			*rgb = ((uint32_t)(d[0] * 17) << 16) | ((uint32_t)(d[1] * 17) << 8) |
			       (uint32_t)(d[2] * 17);
			return 1;
		}
		return 0;
	}
	if (!strncmp(v, "rgb", 3)) {
		long c[4];
		int n = 0;

		v += 3;
		if (*v == 'a') {
			v++;
		}
		while (*v == ' ') {
			v++;
		}
		if (*v++ != '(') {
			return 0;
		}
		while (n < 4) {
			long x = 0;
			int pct = 0, any = 0, frac = 0;

			while (*v == ' ' || *v == ',' || *v == '/') {
				v++;
			}
			while (is_digit(*v)) {
				x = x * 10 + (*v++ - '0');
				any = 1;
				if (x > 100000L) {
					x = 100000L;
				}
			}
			if (*v == '.') {
				v++;
				if (is_digit(*v)) {
					frac = *v - '0';
					any = 1;
				}
				while (is_digit(*v)) {
					v++;
				}
			}
			if (*v == '%') {
				pct = 1;
				v++;
			}
			if (!any) {
				break;
			}
			if (n == 3) {
				/* alpha: fully transparent means no colour */
				if (x == 0 && (pct || frac == 0)) {
					return 0;
				}
			} else {
				if (pct) {
					x = x * 255 / 100;
				}
				c[n] = x > 255 ? 255 : x;
			}
			n++;
		}
		if (n < 3) {
			return 0;
		}
		*rgb = ((uint32_t)c[0] << 16) | ((uint32_t)c[1] << 8) | (uint32_t)c[2];
		return 1;
	}
	for (k = 0; color_names[k].name; k++) {
		size_t len = strlen(color_names[k].name);

		if (!strncmp(v, color_names[k].name, len) &&
		    (v[len] == '\0' || v[len] == ' ' || v[len] == '!' || v[len] == ';')) {
			*rgb = color_names[k].rgb;
			return 1;
		}
	}
	return 0;
}

/* Colour table index for rgb (1-based; 0 is "automatic", used for black).
 * While collecting, new colours are added; once the table is full, or
 * when writing, the nearest colour is used. */
static int8_t color_index(uint32_t rgb)
{
	int k, best = 0;
	long best_d = 0x7FFFFFFFL;

	if (rgb == 0) {
		return 0;
	}
	for (k = 0; k < ncolors; k++) {
		if (colors[k] == rgb) {
			return (int8_t)(k + 1);
		}
	}
	if (collecting && ncolors < MAX_COLORS) {
		colors[ncolors++] = rgb;
		return (int8_t)ncolors;
	}
	for (k = 0; k < ncolors; k++) {
		long dr = (long)((colors[k] >> 16) & 255) - (long)((rgb >> 16) & 255);
		long dg = (long)((colors[k] >> 8) & 255) - (long)((rgb >> 8) & 255);
		long db = (long)(colors[k] & 255) - (long)(rgb & 255);
		long dd = dr * dr + dg * dg + db * db;

		if (dd < best_d) {
			best_d = dd;
			best = k + 1;
		}
	}
	return (int8_t)best;
}

/* --- fonts --- */

#define MAX_FONTS_OUT 16
#define FONT_NAME 32

static char font_names[MAX_FONTS_OUT][FONT_NAME];
static const char *font_fam[MAX_FONTS_OUT];
static int nfonts;

static int ci_equal(const char *a, const char *b)
{
	while (*a && lower(*a) == lower(*b)) {
		a++;
		b++;
	}
	return lower(*a) == lower(*b);
}

static int ci_equal_n(const char *a, const char *b, size_t n)
{
	while (n && *a && lower(*a) == lower(*b)) {
		a++;
		b++;
		n--;
	}
	return n == 0 || lower(*a) == lower(*b);
}

static int ci_contains(const char *s, const char *w)
{
	size_t n = strlen(w);

	for (; *s; s++) {
		size_t k;

		for (k = 0; k < n && lower(s[k]) == w[k]; k++) {
		}
		if (k == n) {
			return 1;
		}
	}
	return 0;
}

static void fonts_reset(void)
{
	strcpy(font_names[F_SERIF], "Times New Roman");
	font_fam[F_SERIF] = "froman";
	strcpy(font_names[F_MONO], "Courier New");
	font_fam[F_MONO] = "fmodern";
	strcpy(font_names[F_SANS], "Arial");
	font_fam[F_SANS] = "fswiss";
	nfonts = 3;
}

/* The RTF font family of a font, guessed from its name. */
static const char *guess_family(const char *name, int *generic)
{
	static const char *const mono[] = { "mono", "courier", "consol", "fixed", "terminal", "code", 0 };
	static const char *const sans[] = { "sans", "arial", "helvetica", "verdana", "tahoma", "segoe",
	                                    "calibri", "roboto", "inter", "geneva", "trebuchet",
	                                    "univers", "futura", "frutiger", "gill", "lucida grande", 0 };
	static const char *const serif[] = { "serif", "times", "georgia", "garamond", "cambria",
	                                     "book", "palatino", "baskerville", "roman", "minion", 0 };
	int k;

	for (k = 0; mono[k]; k++) {
		if (ci_contains(name, mono[k])) {
			*generic = F_MONO;
			return "fmodern";
		}
	}
	for (k = 0; sans[k]; k++) {
		if (ci_contains(name, sans[k])) {
			*generic = F_SANS;
			return "fswiss";
		}
	}
	for (k = 0; serif[k]; k++) {
		if (ci_contains(name, serif[k])) {
			*generic = F_SERIF;
			return "froman";
		}
	}
	*generic = F_SERIF;
	return "fnil";
}

/* Font table index for a CSS font-family list (original case), or -1. */
static int8_t font_index(const char *list)
{
	char name[FONT_NAME];

	while (*list) {
		int n = 0, k, generic;
		const char *fam;

		while (*list == ' ' || *list == ',' || *list == '"' || *list == '\'') {
			list++;
		}
		while (*list && *list != ',') {
			if (*list != '"' && *list != '\'' && n < FONT_NAME - 1) {
				name[n++] = *list;
			}
			list++;
		}
		while (n && name[n - 1] == ' ') {
			n--;
		}
		name[n] = '\0';
		if (!n) {
			continue;
		}
		if (ci_equal(name, "serif")) return F_SERIF;
		if (ci_equal(name, "sans-serif")) return F_SANS;
		if (ci_equal(name, "monospace")) return F_MONO;
		if (name[0] == '-' || ci_equal(name, "system-ui") || ci_equal(name, "blinkmacsystemfont") ||
		    !strncmp(name, "ui-", 3) || ci_equal(name, "cursive") || ci_equal(name, "fantasy") ||
		    ci_equal(name, "emoji") || ci_equal(name, "math") || ci_contains(name, "emoji") ||
		    ci_equal(name, "inherit") || ci_equal(name, "initial")) {
			continue;               /* not a real font name */
		}
		for (k = 0; name[k]; k++) {
			if ((unsigned char)name[k] >= 0x80 || name[k] == ';' || name[k] == '\\' ||
			    name[k] == '{' || name[k] == '}') {
				break;
			}
		}
		if (name[k]) {
			continue;               /* can't go in an RTF font table */
		}
		for (k = 0; k < nfonts; k++) {
			if (ci_equal(font_names[k], name)) {
				return (int8_t)k;
			}
		}
		fam = guess_family(name, &generic);
		if (collecting && nfonts < MAX_FONTS_OUT) {
			strcpy(font_names[nfonts], name);
			font_fam[nfonts] = fam;
			return (int8_t)nfonts++;
		}
		return (int8_t)generic;
	}
	return -1;
}

/* --- CSS lengths --- */

/* Reads a CSS length; *v advances past it.  @returns 1 and sets *tw (twips),
 * or 0 for auto, percentages and the like. */
static int parse_length(const char **v, long *tw)
{
	const char *s = *v;
	long whole = 0, frac = 0, div = 1;
	int neg = 0, any = 0;

	while (*s == ' ') {
		s++;
	}
	if (*s == '-') {
		neg = 1;
		s++;
	}
	while (is_digit(*s)) {
		whole = whole * 10 + (*s++ - '0');
		any = 1;
		if (whole > 100000L) {
			whole = 100000L;
		}
	}
	if (*s == '.') {
		s++;
		while (is_digit(*s)) {
			if (div < 1000) {
				frac = frac * 10 + (*s - '0');
				div *= 10;
			}
			s++;
			any = 1;
		}
	}
	if (!any) {
		while (*s && *s != ' ') {
			s++;
		}
		*v = s;
		return 0;
	}
	/* value in thousandths */
	whole = whole * 1000 + frac * 1000 / div;
	if (!strncmp(s, "pt", 2)) {
		*tw = whole * 20 / 1000;
	} else if (!strncmp(s, "px", 2)) {
		*tw = whole * 15 / 1000;
	} else if (!strncmp(s, "in", 2)) {
		*tw = whole * 1440 / 1000;
	} else if (!strncmp(s, "cm", 2)) {
		*tw = whole * 567 / 1000;
	} else if (!strncmp(s, "mm", 2)) {
		*tw = whole * 57 / 1000;
	} else if (!strncmp(s, "em", 2) || !strncmp(s, "rem", 3)) {
		*tw = whole * 240 / 1000;       /* 12 pt text */
	} else if (whole == 0 && (*s == '\0' || *s == ' ' || *s == '!')) {
		*tw = 0;
	} else {
		while (*s && *s != ' ') {
			s++;
		}
		*v = s;
		return 0;
	}
	while (*s && *s != ' ') {
		s++;
	}
	*v = s;
	if (*tw > 14400) {
		*tw = 14400;
	}
	if (neg) {
		*tw = -*tw;
	}
	return 1;
}

static int16_t one_length(const char *v)
{
	long tw;

	return parse_length(&v, &tw) ? (int16_t)tw : (int16_t)NOSET;
}

/* --- style attribute --- */

/* Parses a CSS style attribute for the properties we keep. */
static void apply_style(open_t *e, const char *s)
{
	char prop[24], val[96], orig[96];
	int n, block = e->kind != K_INLINE && e->kind != K_OTHER;

	while (*s) {
		while (*s == ' ' || *s == ';' || *s == '\t' || *s == '\n' || *s == '\r') {
			s++;
		}
		n = 0;
		while (*s && *s != ':' && *s != ';') {
			if (n < (int)sizeof(prop) - 1 && *s != ' ') {
				prop[n++] = (char)lower(*s);
			}
			s++;
		}
		prop[n] = '\0';
		if (*s != ':') {
			continue;
		}
		s++;
		while (*s == ' ') {
			s++;
		}
		n = 0;
		while (*s && *s != ';') {
			if (n < (int)sizeof(val) - 1) {
				orig[n] = *s;
				val[n++] = (char)lower(*s);
			}
			s++;
		}
		val[n] = orig[n] = '\0';

		if (!strcmp(prop, "font-weight")) {
			if (strstr(val, "bold") || strstr(val, "600") || strstr(val, "700") ||
			    strstr(val, "800") || strstr(val, "900")) {
				e->bold = 1;
			} else if (strstr(val, "normal") || strstr(val, "400") ||
			           strstr(val, "300") || strstr(val, "lighter")) {
				e->bold = 0;
			}
		} else if (!strcmp(prop, "font-style")) {
			e->italic = (strstr(val, "italic") || strstr(val, "oblique")) ? 1 : 0;
		} else if (!strcmp(prop, "text-decoration") || !strcmp(prop, "text-decoration-line")) {
			if (strstr(val, "underline")) {
				e->under = 1;
			}
			if (strstr(val, "line-through")) {
				e->strike = 1;
			}
			if (strstr(val, "double")) {
				e->dbl = 1;
			}
			if (strstr(val, "none")) {
				e->under = 0;
				e->strike = 0;
			}
		} else if (!strcmp(prop, "text-decoration-style")) {
			e->dbl = strstr(val, "double") ? 1 : 0;
		} else if (!strcmp(prop, "vertical-align")) {
			if (strstr(val, "super")) {
				e->vpos = 1;
			} else if (strstr(val, "sub")) {
				e->vpos = 2;
			} else if (strstr(val, "baseline")) {
				e->vpos = 0;
			}
		} else if (!strcmp(prop, "font-variant") || !strcmp(prop, "font-variant-caps")) {
			if (strstr(val, "small-caps")) {
				e->caps = 2;
			} else if (strstr(val, "normal")) {
				e->caps = 0;
			}
		} else if (!strcmp(prop, "text-transform")) {
			if (strstr(val, "uppercase")) {
				e->caps = 1;
			} else if (strstr(val, "none")) {
				e->caps = 0;
			}
		} else if (!strcmp(prop, "font-family")) {
			int8_t f = font_index(orig);

			if (f >= 0) {
				e->font = f;
			}
		} else if (!strcmp(prop, "font-size")) {
			/* Absolute sizes only; em/% are relative and skipped. */
			long tw;
			const char *v = val;

			if (parse_length(&v, &tw) && !strstr(val, "em")) {
				long half = tw / 10;

				if (half >= 8 && half <= 144) {
					e->size = (uint8_t)half;
				}
			}
		} else if (!strcmp(prop, "color")) {
			uint32_t rgb;

			if (parse_color(val, &rgb)) {
				e->color = color_index(rgb);
			}
		} else if (!strcmp(prop, "background-color") || !strcmp(prop, "background")) {
			uint32_t rgb;

			if (!block) {
				if (strstr(val, "transparent") || strstr(val, "none")) {
					e->bg = 0;
				} else if (parse_color(val, &rgb)) {
					e->bg = rgb == 0xFFFFFFUL ? 0 : color_index(rgb);
				}
			}
		} else if ((!strcmp(prop, "display") && strstr(val, "none")) ||
		           (!strcmp(prop, "visibility") && (strstr(val, "hidden") || strstr(val, "collapse")))) {
			e->flags |= FL_HIDDEN;
		} else if (!strcmp(prop, "text-align")) {
			if (strstr(val, "center")) {
				e->align = 1;
			} else if (strstr(val, "right")) {
				e->align = 2;
			} else if (strstr(val, "justify")) {
				e->align = 3;
			} else if (strstr(val, "left")) {
				e->align = 0;
			}
		} else if (block) {
			/* Paragraph measurements. */
			if (!strcmp(prop, "margin-left") || !strcmp(prop, "padding-left")) {
				int16_t t = one_length(val);

				if (t != NOSET) {
					e->li = (int16_t)((e->li == NOSET ? 0 : e->li) + t);
				}
			} else if (!strcmp(prop, "margin-right")) {
				e->ri = one_length(val);
			} else if (!strcmp(prop, "text-indent")) {
				e->fi = one_length(val);
			} else if (!strcmp(prop, "margin-top")) {
				e->sb = one_length(val);
			} else if (!strcmp(prop, "margin-bottom")) {
				e->sa = one_length(val);
			} else if (!strcmp(prop, "margin")) {
				/* 1 to 4 values: top right bottom left */
				long m[4];
				int got = 0, ok[4];
				const char *v = val;

				while (got < 4 && *v) {
					ok[got] = parse_length(&v, &m[got]);
					got++;
					while (*v == ' ') {
						v++;
					}
				}
				if (got == 1) {
					m[1] = m[2] = m[3] = m[0];
					ok[1] = ok[2] = ok[3] = ok[0];
				} else if (got == 2) {
					m[2] = m[0];
					ok[2] = ok[0];
					m[3] = m[1];
					ok[3] = ok[1];
				} else if (got == 3) {
					m[3] = m[1];
					ok[3] = ok[1];
				}
				if (got) {
					if (ok[0]) e->sb = (int16_t)m[0];
					if (ok[1]) e->ri = (int16_t)m[1];
					if (ok[2]) e->sa = (int16_t)m[2];
					if (ok[3]) e->li = (int16_t)m[3];
				}
			} else if (!strcmp(prop, "line-height")) {
				const char *v = val;
				long tw;
				uint8_t size = e->size ? e->size : 24;

				if (parse_length(&v, &tw)) {
					e->sl = (int16_t)tw;
				} else {
					/* A plain factor (1.5) or percentage (150%). */
					long whole = 0, frac = 0;

					v = val;
					while (is_digit(*v)) {
						whole = whole * 10 + (*v++ - '0');
					}
					if (*v == '.') {
						v++;
						if (is_digit(*v)) {
							frac = *v - '0';
						}
						while (is_digit(*v)) {
							v++;
						}
					}
					if (*v == '%') {
						/* percent: whole is the number */
						e->sl = (int16_t)(whole * size * 10 / 100);
					} else if (whole || frac) {
						e->sl = (int16_t)((whole * 10 + frac) * size);
					}
				}
			}
		}
	}
}

/* --- character formatting --- */

/* Writes control words for any character property that changed. */
static void sync_chars(void)
{
	chars_t w;
	int8_t dbl = 0;
	int k;

	w.bold = w.italic = w.under = w.strike = w.vpos = w.caps = 0;
	w.font = F_SERIF;
	w.color = w.bg = 0;
	w.size = 24;
	for (k = 0; k < depth; k++) {
		const open_t *e = &st[k];

		if (e->bold >= 0) w.bold = e->bold;
		if (e->italic >= 0) w.italic = e->italic;
		if (e->under >= 0) w.under = e->under;
		if (e->dbl >= 0) dbl = e->dbl;
		if (e->strike >= 0) w.strike = e->strike;
		if (e->vpos >= 0) w.vpos = e->vpos;
		if (e->caps >= 0) w.caps = e->caps;
		if (e->font >= 0) w.font = e->font;
		if (e->size) w.size = e->size;
		if (e->color >= 0) w.color = e->color;
		if (e->bg >= 0) w.bg = e->bg;
	}
	if (w.under && dbl) {
		w.under = 2;
	}
	if (!memcmp(&w, &cur, sizeof(w))) {
		return;
	}
	if (w.bold != cur.bold) puts_(w.bold ? "\\b" : "\\b0");
	if (w.italic != cur.italic) puts_(w.italic ? "\\i" : "\\i0");
	if (w.under != cur.under) puts_(w.under == 2 ? "\\uldb" : w.under ? "\\ul" : "\\ulnone");
	if (w.strike != cur.strike) puts_(w.strike ? "\\strike" : "\\strike0");
	if (w.vpos != cur.vpos) puts_(w.vpos == 1 ? "\\super" : w.vpos == 2 ? "\\sub" : "\\nosupersub");
	if (w.caps != cur.caps) {
		if (cur.caps == 1) puts_("\\caps0");
		if (cur.caps == 2) puts_("\\scaps0");
		if (w.caps == 1) puts_("\\caps");
		if (w.caps == 2) puts_("\\scaps");
	}
	if (w.font != cur.font) {
		puts_("\\f");
		put_num(w.font);
	}
	if (w.size != cur.size) {
		puts_("\\fs");
		put_num(w.size);
	}
	if (w.color != cur.color) {
		puts_("\\cf");
		put_num(w.color);
	}
	if (w.bg != cur.bg) {
		/* \cb is the RTF 1.0 background; \highlight is what Word 97 and
		 * later (and LibreOffice) read.  Readers skip words they don't
		 * know, so both are safe for older programs. */
		puts_("\\cb");
		put_num(w.bg);
		puts_("\\highlight");
		put_num(w.bg);
	}
	put(' ');
	cur = w;
}

/* --- links ---
 * A link is an RTF field: {\field{\*\fldinst HYPERLINK "url"}{\fldrslt text}}.
 * Programs that don't know the field show the text.  Formatting set inside
 * the field's group ends with it, so the character state is saved. */

static char link_url[256];
static int link_state;          /* 0 none, 1 waiting for text, 2 field open */
static chars_t link_saved;

static void link_open(void)
{
	const char *u;

	if (link_state != 1) {
		return;
	}
	puts_("{\\field{\\*\\fldinst HYPERLINK \"");
	for (u = link_url; *u; u++) {
		unsigned char ch = (unsigned char)*u;

		if (ch == '\\' || ch == '{' || ch == '}') {
			put('\\');
			put((char)ch);
		} else if (ch == '"') {
			puts_("%22");
		} else if (ch < 0x20 || ch >= 0x80) {
			puts_("\\'");
			put_hex2(ch);
		} else {
			put((char)ch);
		}
	}
	puts_("\"}{\\fldrslt ");
	link_saved = cur;
	link_state = 2;
}

/* Ends the field; with resume, a later paragraph continues the link. */
static void link_close(int resume)
{
	if (link_state == 2) {
		puts_("}}");
		cur = link_saved;
	}
	link_state = (resume && link_state) ? 1 : 0;
}

/* --- tables ---
 * The outermost HTML table becomes an RTF table: \trowd and one \cellx per
 * cell (equal widths, wider for colspan), cell text in \intbl paragraphs
 * ended by \cell, and \row.  RTF of this age can't nest tables, so tables
 * inside a cell, and rows beyond what the first pass recorded, fall back to
 * cells separated by tabs. */

#define MAX_ROWS 400
#define MAX_CELLS 2000
#define MAX_ROW_CELLS 31
#define TABLE_WIDTH 9360L       /* twips: 6.5 inches */

static uint8_t row_ncells[MAX_ROWS];
static uint16_t row_first[MAX_ROWS];
static uint8_t cell_span[MAX_CELLS];
static int nrows, ncells;

static int tables_open;         /* K_TABLE elements open */
static int row_seq;             /* real rows seen (both passes) */
static int cur_row;             /* first pass: row being counted, or -1 */
static int in_row;              /* writing a real row */
static int row_defined;         /* its cells */
static int cell_i;              /* cells started in it */
static int in_cell;
static int cell_has_para;
static int g_colspan;           /* colspan attribute of the current tag */

static void end_cell(void)
{
	link_close(1);
	if (!cell_has_para) {
		puts_("\\pard\\intbl ");
	}
	puts_("\\cell ");
	in_cell = 0;
	para_open = par_pending = need_break = 0;
	pending_space = 0;
}

static void start_row(int border)
{
	int n, k, units = 0;
	long x = 0, unit_w;

	if (collecting) {
		cur_row = nrows < MAX_ROWS ? nrows++ : -1;
		if (cur_row >= 0) {
			row_first[cur_row] = (uint16_t)ncells;
			row_ncells[cur_row] = 0;
		}
		return;
	}
	n = row_seq < nrows ? row_ncells[row_seq] : 0;
	k = row_seq < nrows ? row_first[row_seq] : 0;
	row_seq++;
	if (!n) {
		return;                         /* unknown or empty row: plain lines */
	}
	link_close(1);
	if (par_pending) {
		puts_("\\par\r\n");
	}
	para_open = par_pending = need_break = 0;
	pending_space = 0;

	puts_("\\trowd\\trgaph108\\trleft-108");
	for (cell_i = 0; cell_i < n; cell_i++) {
		units += cell_span[k + cell_i];
	}
	unit_w = TABLE_WIDTH / units;
	for (cell_i = 0; cell_i < n; cell_i++) {
		x += unit_w * cell_span[k + cell_i];
		if (border) {
			puts_("\\clbrdrt\\brdrs\\brdrw10\\clbrdrl\\brdrs\\brdrw10"
			      "\\clbrdrb\\brdrs\\brdrw10\\clbrdrr\\brdrs\\brdrw10");
		}
		puts_("\\cellx");
		put_num(x);
	}
	puts_("\r\n");
	in_row = 1;
	row_defined = n;
	cell_i = 0;
	in_cell = 0;
}

static void end_row(void)
{
	if (in_cell) {
		end_cell();
	}
	while (cell_i < row_defined) {
		puts_("\\pard\\intbl\\cell ");
		cell_i++;
	}
	puts_("\\row\r\n");
	in_row = in_cell = 0;
	para_open = par_pending = need_break = 0;
	pending_space = 0;
}

/* Returns 1 if the cell became a real RTF cell. */
static int start_cell(void)
{
	if (collecting) {
		if (cur_row >= 0 && row_ncells[cur_row] < MAX_ROW_CELLS && ncells < MAX_CELLS) {
			cell_span[ncells++] = (uint8_t)g_colspan;
			row_ncells[cur_row]++;
		}
		return 1;
	}
	if (!in_row || cell_i >= row_defined) {
		return 0;
	}
	if (in_cell) {
		end_cell();
	}
	cell_i++;
	in_cell = 1;
	cell_has_para = 0;
	para_open = par_pending = need_break = 0;
	return 1;
}

/* --- paragraphs --- */

/* Starts a paragraph if one is due: \par, then the paragraph properties. */
static void start_para(void)
{
	int k, lists = 0, quotes = 0, space = 0;
	int8_t align = 0;
	long li, ri = 0, fi = NOSET, sb = NOSET, sa = NOSET, sl = NOSET, extra = 0;

	if (para_open && !need_break) {
		return;
	}
	if (in_row && !in_cell) {
		start_cell();                   /* stray text in a row */
	}
	link_close(1);
	if (par_pending) {
		puts_("\\par\r\n");
	}
	para_open = 1;
	par_pending = 1;
	need_break = 0;
	line_empty = 1;
	pending_space = 0;

	for (k = 0; k < depth; k++) {
		const open_t *e = &st[k];

		if (e->kind == K_LIST) {
			lists++;
		} else if (!strcmp(e->name, "blockquote") || !strcmp(e->name, "dd")) {
			quotes++;
		}
		if (e->align >= 0) align = e->align;
		if (e->space) space = e->space;
		if (e->li != NOSET) extra += e->li;
		if (e->ri != NOSET) ri += e->ri;
		if (e->fi != NOSET) fi = e->fi;
		if (e->sb != NOSET) sb = e->sb;
		if (e->sa != NOSET) sa = e->sa;
		if (e->sl != NOSET) sl = e->sl;
	}
	if (sb == NOSET) sb = space == SP_HEAD ? 240 : 0;
	if (sa == NOSET) sa = space ? 120 : 0;

	puts_("\\pard");
	if (in_cell) {
		puts_("\\intbl");
		cell_has_para = 1;
	}
	if (align == 1) {
		puts_("\\qc");
	} else if (align == 2) {
		puts_("\\qr");
	} else if (align == 3) {
		puts_("\\qj");
	}
	if (sb > 0) {
		puts_("\\sb");
		put_num(sb);
	}
	if (sa > 0) {
		puts_("\\sa");
		put_num(sa);
	}
	if (sl != NOSET && sl > 0) {
		puts_("\\sl");
		put_num(sl);
	}
	li = 360L * (lists + quotes) + extra;
	if (li < 0) {
		li = 0;
	}
	if (ri > 0) {
		puts_("\\ri");
		put_num(ri);
	}
	if (item_mark && lists) {
		puts_("\\fi-360\\li");
		put_num(li);
		puts_("\\tx");
		put_num(li);
	} else {
		if (li) {
			puts_("\\li");
			put_num(li);
		}
		if (fi != NOSET && fi) {
			puts_("\\fi");
			put_num(fi);
		}
	}
	put(' ');
	if (item_mark) {
		sync_chars();
		if (item_mark < 0) {
			puts_("\\bullet");
		} else {
			put_num(item_mark);
			put('.');
		}
		puts_("\\tab ");
		item_mark = 0;
	}
}

static void block_boundary(void)
{
	if (para_open) {
		need_break = 1;
	}
	pending_space = 0;
}

/* One character of text. */
static void text_char(uint32_t c)
{
	uint8_t b;

	if (skip_depth) {
		return;
	}
	if (in_pre()) {
		if (c == '\r') {
			return;
		}
		if (c == '\n') {
			if (pre_skip_nl) {
				pre_skip_nl = 0;
				return;
			}
			start_para();
			need_break = 1;     /* even an empty line is a paragraph */
			return;
		}
		pre_skip_nl = 0;
	} else if (is_space(c)) {
		if (para_open && !need_break && !line_empty) {
			pending_space = 1;
		}
		return;
	}

	start_para();
	if (pending_space) {
		/* Written before any formatting change, so "a <b>b</b>" doesn't
		 * get a bold space. */
		if (cur.under || cur.strike || cur.vpos || cur.bg) {
			sync_chars();
		}
		put(' ');
		pending_space = 0;
	}
	link_open();
	sync_chars();
	line_empty = 0;
	g_textn++;

	switch (c) {
	case '\\': puts_("\\\\"); return;
	case '{': puts_("\\{"); return;
	case '}': puts_("\\}"); return;
	case '\t': puts_("\\tab "); return;
	case 0xA0: puts_("\\~"); return;
	case 0xAD: puts_("\\-"); return;
	case 0x200B: case 0x200C: case 0x200D: case 0x200E: case 0x200F: case 0xFEFF:
		return;                         /* invisible */
	}
	if (c < 0x20) {
		return;
	}
	if (c < 0x80) {
		put((char)c);
		return;
	}
	b = c < 0x10000UL ? uni_to_cp(g_hi, (uint16_t)c) : '?';
	if (b >= 0x80 && cp_to_uni(g_hi, b) == c) {
		puts_("\\'");
		put_hex2(b);
		return;
	}
	/* Not in the code page: RTF's own names for the common ones. */
	if (rtf_xl_mode == XL_CONVERT) {
		switch (c) {
		case 0x2013: puts_("\\endash "); return;
		case 0x2014: puts_("\\emdash "); return;
		case 0x2018: puts_("\\lquote "); return;
		case 0x2019: puts_("\\rquote "); return;
		case 0x201C: puts_("\\ldblquote "); return;
		case 0x201D: puts_("\\rdblquote "); return;
		case 0x2022: puts_("\\bullet "); return;
		}
	}
	{
		uint8_t x[XL_MAX];
		uint16_t u = (uint16_t)c, lo = 0;
		unsigned k, n;

		if (c >= 0x10000UL) {
			u = (uint16_t)(0xD800 + ((c - 0x10000UL) >> 10));
			lo = (uint16_t)(0xDC00 + (c & 0x3FF));
		}
		n = xl_char(g_hi, u, lo, rtf_xl_mode, x);
		for (k = 0; k < n; k++) {
			if (x[k] >= 0x80) {
				puts_("\\'");
				put_hex2(x[k]);
			} else if (x[k] == '\\' || x[k] == '{' || x[k] == '}') {
				put('\\');
				put((char)x[k]);
			} else if (x[k] == '\n') {
				puts_("\\line ");
			} else if (x[k] >= 0x20) {
				put((char)x[k]);
			}
		}
	}
}

/* --- elements --- */

/* Pops open elements down to and including index k. */
static void pop_to(int k)
{
	while (depth > k) {
		open_t *e = &st[--depth];

		if (e->flags & FL_HIDDEN) {
			if (skip_depth) {
				skip_depth--;
			}
			continue;                   /* it had no other effect */
		}
		if (e->flags & FL_LINK) {
			link_close(0);
		}
		switch (e->kind) {
		case K_BLOCK: case K_LIST: case K_ITEM: case K_PRE:
			block_boundary();
			break;
		case K_ROW:
			if (e->flags & FL_REALROW) {
				if (!collecting && in_row) {
					end_row();
				}
				cur_row = -1;
			} else {
				block_boundary();
			}
			break;
		case K_TABLE:
			if (tables_open) {
				tables_open--;
			}
			block_boundary();
			break;
		case K_SKIP:
			if (skip_depth) {
				skip_depth--;
			}
			break;
		}
	}
}

/* Index of the innermost open element named name, searching down to (not
 * past) an element of one of the boundary kinds; -1 if none. */
static int find_open(const char *name, const char *name2, int bkind1, int bkind2)
{
	int k;

	for (k = depth - 1; k >= 0; k--) {
		if (!strcmp(st[k].name, name) || (name2 && !strcmp(st[k].name, name2))) {
			return k;
		}
		if (st[k].kind == bkind1 || st[k].kind == bkind2) {
			break;
		}
	}
	return -1;
}

/* Attributes of the current tag. */
static char g_attr[256];        /* style, plus face= and color= */
static char g_align[12];
static char g_href[256];
static int g_border;            /* border=: -1 absent, else the number */
static int g_hidden;            /* hidden attribute */

/* Skips to after the end tag "</name" ... ">" (script, style, title). */
static void skip_raw(const char *name)
{
	size_t n = strlen(name), k;

	while (!at_end()) {
		if (next_cp() != '<') {
			continue;
		}
		if (peek_cp() != '/') {
			continue;
		}
		next_cp();
		for (k = 0; k < n; k++) {
			if ((uint32_t)lower((int)peek_cp()) != (uint32_t)name[k]) {
				break;
			}
			next_cp();
		}
		if (k == n) {
			while (!at_end() && next_cp() != '>') {
			}
			return;
		}
	}
}

/* The nearest open table: its border flag. */
static int table_border(void)
{
	int k;

	for (k = depth - 1; k >= 0; k--) {
		if (st[k].kind == K_TABLE) {
			return (st[k].flags & FL_BORDER) != 0;
		}
	}
	return 1;
}

static void start_tag(const char *name, int self_close)
{
	const elem_t *d = find_elem(name);
	open_t *e;
	int k, real = 0;

	if (skip_depth && d->kind != K_SKIP) {
		if (d->kind == K_RAW) {
			skip_raw(name);
		}
		return;
	}

	switch (d->kind) {
	case K_RAW:
		if (!self_close) {
			skip_raw(name);
		}
		return;
	case K_VOID:
		return;
	case K_BR:
		start_para();
		if (!need_break) {
			sync_chars();
			puts_("\\line ");
			line_empty = 1;
			pending_space = 0;
		}
		return;
	case K_HR:
		block_boundary();
		start_para();
		puts_("\\brdrb\\brdrs\\brdrw10 ");
		block_boundary();
		return;
	case K_ITEM:
		k = find_open("li", 0, K_LIST, K_LIST);
		if (k >= 0) {
			pop_to(k);
		}
		break;
	case K_CELL:
		k = find_open("td", "th", K_ROW, K_TABLE);
		if (k >= 0) {
			pop_to(k);
		}
		break;
	case K_ROW:
		k = find_open("tr", 0, K_TABLE, K_TABLE);
		if (k >= 0) {
			pop_to(k);
		}
		break;
	case K_BLOCK:
		if (!strcmp(name, "p") || name[0] == 'h') {
			/* A new paragraph or heading closes an open p. */
			k = find_open("p", 0, K_ITEM, K_CELL);
			if (k >= 0) {
				pop_to(k);
			}
		}
		break;
	}

	if (self_close) {
		return;                         /* <span/>, <p/> ... nothing inside */
	}
	if (depth >= MAX_DEPTH) {
		return;                         /* too deep: formatting ignored */
	}
	e = &st[depth++];
	strncpy(e->name, name, sizeof(e->name) - 1);
	e->name[sizeof(e->name) - 1] = '\0';
	e->kind = d->kind;
	e->bold = d->bold;
	e->italic = d->italic;
	e->under = d->under;
	e->strike = d->strike;
	e->vpos = d->vpos;
	e->font = d->font;
	e->size = d->size;
	e->space = d->space;
	e->dbl = e->caps = e->color = e->bg = -1;
	e->align = !strcmp(name, "center") ? 1 : -1;
	e->flags = 0;
	e->counter = 0;
	e->li = e->ri = e->fi = e->sb = e->sa = e->sl = NOSET;
	if (!strcmp(name, "mark")) {
		e->bg = color_index(0xFFFF00UL);
	}
	if (!strcmp(name, "a") && g_href[0] && link_state == 0) {
		/* Links look like links: blue and underlined, unless styled. */
		e->under = 1;
		e->color = color_index(0x0000FFUL);
		e->flags |= FL_LINK;
		strcpy(link_url, g_href);
		link_state = 1;
	}
	if (g_align[0]) {
		if (!strcmp(g_align, "center")) {
			e->align = 1;
		} else if (!strcmp(g_align, "right")) {
			e->align = 2;
		} else if (!strcmp(g_align, "justify")) {
			e->align = 3;
		} else if (!strcmp(g_align, "left")) {
			e->align = 0;
		}
	}
	if (g_attr[0]) {
		apply_style(e, g_attr);
	}
	if (g_hidden) {
		e->flags |= FL_HIDDEN;
	}
	if (e->flags & FL_HIDDEN) {
		/* Hidden: its contents are skipped, and it doesn't start a
		 * paragraph, row or link. */
		if (e->flags & FL_LINK) {
			link_state = 0;
		}
		e->flags = FL_HIDDEN;
		skip_depth++;
		return;
	}

	switch (d->kind) {
	case K_SKIP:
		skip_depth++;
		break;
	case K_BLOCK: case K_LIST:
		block_boundary();
		break;
	case K_TABLE:
		block_boundary();
		tables_open++;
		if (g_border != 0) {
			e->flags |= FL_BORDER;      /* borders unless border="0" */
		}
		break;
	case K_ROW:
		if (tables_open == 1) {
			real = 1;
			if (collecting) {
				start_row(0);
			} else {
				start_row(table_border());
				real = in_row;
			}
		}
		if (real) {
			e->flags |= FL_REALROW;
		} else {
			block_boundary();
			row_cells = 0;
		}
		break;
	case K_PRE:
		block_boundary();
		pre_skip_nl = 1;
		break;
	case K_ITEM:
		block_boundary();
		item_mark = -1;
		for (k = depth - 2; k >= 0; k--) {
			if (st[k].kind == K_LIST) {
				if (!strcmp(st[k].name, "ol")) {
					item_mark = ++st[k].counter;
				}
				break;
			}
		}
		break;
	case K_CELL:
		k = find_open("tr", 0, K_TABLE, K_TABLE);
		if (k >= 0 && (st[k].flags & FL_REALROW) && start_cell()) {
			break;
		}
		/* Not a real cell: separate from the previous one with a tab. */
		if (row_cells++ && para_open && !need_break) {
			sync_chars();
			puts_("\\tab ");
			line_empty = 1;
			pending_space = 0;
		}
		break;
	}
}

static void end_tag(const char *name)
{
	const elem_t *d = find_elem(name);
	int k;

	if (d->kind == K_BR) {
		start_tag("br", 1);         /* </br> is treated as <br> */
		return;
	}
	for (k = depth - 1; k >= 0; k--) {
		if (!strcmp(st[k].name, name)) {
			pop_to(k);
			return;
		}
		/* An end tag doesn't reach past an open table. */
		if (st[k].kind == K_TABLE && d->kind != K_TABLE) {
			return;
		}
	}
	/* Unmatched end tag: ignored. */
}

/* Decodes &amp; and a few other entities in an attribute value, in place. */
static void decode_attr(char *s)
{
	char *o = s;

	while (*s) {
		if (*s == '&') {
			if (!strncmp(s, "&amp;", 5)) { *o++ = '&'; s += 5; continue; }
			if (!strncmp(s, "&quot;", 6)) { *o++ = '"'; s += 6; continue; }
			if (!strncmp(s, "&lt;", 4)) { *o++ = '<'; s += 4; continue; }
			if (!strncmp(s, "&gt;", 4)) { *o++ = '>'; s += 4; continue; }
			if (!strncmp(s, "&#39;", 5)) { *o++ = '\''; s += 5; continue; }
		}
		*o++ = *s++;
	}
	*o = '\0';
}

/* Called after '<'.  Reads a tag (or comment, doctype ...) and acts on it.
 * Returns 0 if the '<' doesn't start a tag (it is then plain text). */
static int read_tag(void)
{
	uint32_t c = peek_cp();
	char name[12];
	int n = 0, closing = 0, self_close = 0;

	if (c == '!') {
		next_cp();
		if (peek_cp() == '-') {
			/* Comment: up to "-->". */
			int dashes = 0;

			while (!at_end()) {
				c = next_cp();
				if (c == '>' && dashes >= 2) {
					break;
				}
				dashes = (c == '-') ? dashes + 1 : 0;
			}
			return 1;
		}
		while (!at_end() && next_cp() != '>') {
		}
		return 1;
	}
	if (c == '?') {
		while (!at_end() && next_cp() != '>') {
		}
		return 1;
	}
	if (c == '/') {
		closing = 1;
		next_cp();
		c = peek_cp();
	}
	if (!is_alpha((int)c)) {
		if (closing) {
			while (!at_end() && next_cp() != '>') {
			}
			return 1;
		}
		return 0;
	}
	while (is_alpha((int)c) || is_digit((int)c) || c == '-' || c == ':') {
		if (n < (int)sizeof(name) - 1) {
			name[n++] = (char)lower((int)c);
		}
		next_cp();
		c = peek_cp();
	}
	name[n] = '\0';

	/* Attributes: style, align, face, color, href, colspan, border. */
	g_attr[0] = '\0';
	g_align[0] = '\0';
	g_href[0] = '\0';
	g_colspan = 1;
	g_border = -1;
	g_hidden = 0;
	for (;;) {
		char an[8], num[8];
		int an_n = 0, which;

		while (!at_end() && is_space(peek_cp())) {
			next_cp();
		}
		if (at_end()) {
			break;
		}
		c = next_cp();
		if (c == '>') {
			break;
		}
		if (c == '/') {
			if (peek_cp() == '>') {
				next_cp();
				self_close = 1;
				break;
			}
			continue;
		}
		while (c && c != '=' && c != '>' && !is_space(c) && c != '/') {
			if (an_n < (int)sizeof(an) - 1) {
				an[an_n++] = (char)lower((int)c);
			}
			c = next_cp();
		}
		an[an_n] = '\0';
		while (is_space(c)) {
			c = next_cp();
		}
		if (c == '>') {
			if (!strcmp(an, "border")) {
				g_border = 1;           /* bare "border" */
			}
			if (!strcmp(an, "hidden")) {
				g_hidden = 1;
			}
			break;
		}
		if (c == '/') {
			if (peek_cp() == '>') {
				next_cp();
				self_close = 1;
				break;
			}
			continue;
		}
		if (c != '=') {
			/* Attribute without a value; c starts the next one. */
			if (!strcmp(an, "border")) {
				g_border = 1;
			}
			if (!strcmp(an, "hidden")) {
				g_hidden = 1;
			}
			if (c == 0) {
				break;                  /* end of input */
			}
			i_pos -= (c < 0x80) ? (i_utf16 ? 2 : 1) : 0;
			continue;
		}
		/* which: 1 style, 2 align, 3 face/color (appended to style),
		 * 4 href, 5 colspan/border (numbers) */
		if (!strcmp(an, "hidden")) {
			g_hidden = 1;
		}
		which = !strcmp(an, "style") ? 1 : !strcmp(an, "align") ? 2 : !strcmp(an, "href") ? 4 :
		        (!strcmp(an, "colspan") || !strcmp(an, "border")) ? 5 : 0;
		if (!strcmp(an, "face") || !strcmp(an, "color")) {
			size_t len = strlen(g_attr);
			const char *prop = an[0] == 'f' ? ";font-family:" : ";color:";

			if (len + strlen(prop) + 1 < sizeof(g_attr)) {
				strcpy(g_attr + len, prop);
			}
			which = 3;
		}
		c = next_cp();
		while (is_space(c)) {
			c = next_cp();
		}
		{
			char *dst = 0;
			int cap = 0, dn = 0;

			switch (which) {
			case 1:
				dst = g_attr;
				cap = (int)sizeof(g_attr) - 1;
				dn = (int)strlen(g_attr);
				if (dn && dn < cap) {
					g_attr[dn++] = ';';
				}
				break;
			case 2:
				dst = g_align;
				cap = (int)sizeof(g_align) - 1;
				break;
			case 3:
				dst = g_attr;
				cap = (int)sizeof(g_attr) - 1;
				dn = (int)strlen(g_attr);
				break;
			case 4:
				dst = g_href;
				cap = (int)sizeof(g_href) - 1;
				break;
			case 5:
				dst = num;
				cap = (int)sizeof(num) - 1;
				break;
			}

			if (c == '"' || c == '\'') {
				uint32_t q = c;

				while (!at_end() && (c = next_cp()) != q) {
					if (dst && dn < cap && c < 0x80 && c >= 0x20) {
						dst[dn++] = (char)(which == 2 ? lower((int)c) : (int)c);
					}
				}
			} else {
				while (c && c != '>' && !is_space(c)) {
					if (dst && dn < cap && c < 0x80) {
						dst[dn++] = (char)(which == 2 ? lower((int)c) : (int)c);
					}
					c = next_cp();
				}
				if (c == '>') {
					i_pos -= i_utf16 ? 2 : 1;
				}
			}
			if (dst) {
				dst[dn] = '\0';
			}
			if (which == 4) {
				decode_attr(g_href);
				if (!strncmp(g_href, "javascript:", 11)) {
					g_href[0] = '\0';
				}
			} else if (which == 5) {
				int v = 0, k;

				for (k = 0; is_digit(num[k]) && v < 1000; k++) {
					v = v * 10 + (num[k] - '0');
				}
				if (an[0] == 'c') {
					g_colspan = v < 1 ? 1 : v > 10 ? 10 : v;
				} else {
					g_border = v;
				}
			}
		}
	}

	if (closing) {
		end_tag(name);
	} else {
		start_tag(name, self_close);
	}
	return 1;
}

/* Compares the start of the (possibly far) input with a near string. */
static int starts_with(const uint8_t H *p, const char *s)
{
	while (*s) {
		if (*p++ != (uint8_t)*s++) {
			return 0;
		}
	}
	return 1;
}

static const char *charset_for(uint16_t cp)
{
	switch (cp) {
	case 1250: return "238";
	case 1251: return "204";
	case 1253: return "161";
	case 1254: return "162";
	case 1255: return "177";
	case 1256: return "178";
	case 1257: return "186";
	}
	return "0";
}

/* Resets the converter to the start of the input. */
static void html_reset(const uint8_t H *in, uint32_t cb)
{
	i_p = in;
	i_len = cb;
	i_pos = 0;
	depth = 0;
	skip_depth = 0;
	para_open = par_pending = need_break = pending_space = 0;
	line_empty = 1;
	item_mark = row_cells = pre_skip_nl = 0;
	memset(&cur, 0, sizeof(cur));
	cur.font = F_SERIF;
	cur.size = 24;
	link_state = 0;
	tables_open = row_seq = 0;
	cur_row = -1;
	in_row = in_cell = cell_has_para = 0;
	row_defined = cell_i = 0;

	/* Encoding: UTF-16LE with a byte order mark, or UTF-16LE without one
	 * (some programs; spotted by a zero high byte), otherwise UTF-8. */
	i_utf16 = 0;
	if (cb >= 2 && in[0] == 0xFF && in[1] == 0xFE) {
		i_utf16 = 1;
		i_pos = 2;
	} else if (cb >= 4 && in[0] != 0 && in[1] == 0 && in[3] == 0) {
		i_utf16 = 1;
	} else if (cb >= 3 && in[0] == 0xEF && in[1] == 0xBB && in[2] == 0xBF) {
		i_pos = 3;
	}
	/* A Windows CF_HTML header ("Version:0.9 StartHTML:...") before the
	 * markup is skipped along with any other text before the first tag. */
	if (!i_utf16 && i_pos + 8 <= cb && starts_with(in + i_pos, "Version:")) {
		while (i_pos < cb && in[i_pos] != '<') {
			i_pos++;
		}
	}
}

static void html_body(void)
{
	while (!at_end()) {
		uint32_t c = next_cp();

		if (c == 0) {
			if (i_utf16 || i_pos >= i_len) {
				break;                  /* terminating NUL */
			}
			continue;
		}
		if (c == '<') {
			if (read_tag()) {
				continue;
			}
		} else if (c == '&') {
			c = read_entity();
		}
		text_char(c);
	}
	pop_to(0);                          /* close links, rows ... */
	link_close(0);
}

uint32_t html_to_rtf(const uint8_t H *in, uint32_t cb, uint8_t H *out,
                     const uint16_t *hi, uint16_t cp)
{
	const char *cs = charset_for(cp);
	int k;

	g_hi = hi;

	/* Pass 1: collect colours, fonts and table shapes. */
	ncolors = 0;
	nrows = ncells = 0;
	fonts_reset();
	collecting = 1;
	o_p = 0;
	html_reset(in, cb);
	html_body();
	collecting = 0;

	/* Pass 2: write. */
	o_p = out;
	o_n = 0;
	g_textn = 0;
	html_reset(in, cb);

	puts_("{\\rtf1\\ansi\\ansicpg");
	put_num(cp);
	puts_("\\deff0{\\fonttbl");
	for (k = 0; k < nfonts; k++) {
		puts_("{\\f");
		put_num(k);
		put('\\');
		puts_(font_fam[k]);
		puts_("\\fcharset");
		puts_(cs);
		put(' ');
		puts_(font_names[k]);
		puts_(";}");
	}
	put('}');
	if (ncolors) {
		puts_("{\\colortbl;");
		for (k = 0; k < ncolors; k++) {
			puts_("\\red");
			put_num((long)((colors[k] >> 16) & 255));
			puts_("\\green");
			put_num((long)((colors[k] >> 8) & 255));
			puts_("\\blue");
			put_num((long)(colors[k] & 255));
			put(';');
		}
		put('}');
	}
	puts_("\r\n\\f0\\fs24 ");

	html_body();

	puts_("}");
	put('\0');
	return o_n;
}

uint32_t html_text_length(const uint8_t H *in, uint32_t cb, const uint16_t *hi)
{
	html_to_rtf(in, cb, 0, hi, 1252);
	return g_textn;
}

/* ============================================================ RTF -> HTML */

#define RTF_MAX_DEPTH 64
#define MAX_FONTS 64
#define RTF_MAX_COLORS 64

typedef struct {
	uint8_t bold, italic, under, strike, vpos, mono, caps;
	uint8_t skip;           /* destination whose text is ignored */
	uint8_t uc;             /* bytes to skip after \u */
	uint8_t in_fonttbl, in_colortbl, in_fldinst;
	uint8_t in_object;      /* in an OLE \\object: only its \\result shows */
	uint8_t size;           /* half points */
	uint8_t sym;            /* 1 Symbol, 2 Wingdings-like, 3 other symbol font */
	uint8_t intbl;          /* paragraph is in a table */
	uint8_t hidden;         /* \\v: hidden text */
	int8_t align;
	int16_t font;
	int16_t color, bg;      /* colour table indexes, 0 automatic */
	int16_t link;           /* link number, 0 none */
	int16_t li, ri, fi, sb, sa, sl;     /* twips */
} rstate_t;

static rstate_t rs[RTF_MAX_DEPTH];
static int rdepth, rover;               /* stack depth; levels beyond the stack */
static rstate_t r;                      /* current state */

/* Font table. */
static char rfont_name[MAX_FONTS][FONT_NAME];
static uint8_t rfont_fam[MAX_FONTS];    /* 0 unknown, 1 serif, 2 sans, 3 mono */
static uint8_t font_sym[MAX_FONTS];
static int deff;
static int cur_fontdef;                 /* font being defined in \fonttbl */
static int fname_n;
static int fname_charset2;              /* \fcharset2: symbol font */

/* Colour table. */
static uint32_t rcolors[RTF_MAX_COLORS];        /* 0xRRGGBB, or 0xFFFFFFFF auto */
static int nrcolors;
static long col_r, col_g, col_b;
static int col_set;

/* Fields. */
static char fld_inst[160];
static int fld_n;
static char h_url[256];
static int link_seq;

/* HTML output state. */
static int h_para;                      /* <p> is open */
static int h_open_b, h_open_i, h_open_u, h_open_s, h_open_v, h_open_span, h_open_a;
static char h_span[200];                /* style of the open span */
static int h_last_space;
static int h_para_text;                 /* text written in the open paragraph */
static int skip_bytes;                  /* still to skip after \u */
static uint32_t pending_high;           /* high surrogate from \u */
static int t_open, tr_open, td_open;    /* table elements open */

static long rtf_color(int c)
{
	if (c <= 0 || c >= nrcolors || rcolors[c] == 0xFFFFFFFFUL) {
		return -1;
	}
	return (long)rcolors[c];
}

/* --- string building for style attributes --- */

static char *sb_p;
static int sb_left;

static void sb_add(const char *s)
{
	while (*s && sb_left > 1) {
		*sb_p++ = *s++;
		sb_left--;
	}
	*sb_p = '\0';
}

static void sb_num(long v)
{
	char buf[12];
	int i = 0, neg = v < 0;
	unsigned long u = neg ? (unsigned long)-v : (unsigned long)v;

	do {
		buf[i++] = (char)('0' + u % 10);
		u /= 10;
	} while (u);
	if (neg) {
		buf[i++] = '-';
	}
	while (i && sb_left > 1) {
		*sb_p++ = buf[--i];
		sb_left--;
	}
	*sb_p = '\0';
}

static void sb_twips(const char *prop, long tw)
{
	sb_add(prop);
	sb_num(tw / 20);
	if (tw % 20) {
		long f = (tw < 0 ? -tw : tw) % 20;

		sb_add(".");
		sb_num(f * 10 / 20);
	}
	sb_add("pt;");
}

static void sb_color(const char *prop, long rgb)
{
	static const char hex[] = "0123456789abcdef";
	char buf[8];
	int k;

	buf[0] = '#';
	for (k = 0; k < 6; k++) {
		buf[1 + k] = hex[(rgb >> (20 - 4 * k)) & 15];
	}
	buf[7] = '\0';
	sb_add(prop);
	sb_add(buf);
	sb_add(";");
}

/* --- HTML output --- */

static void close_inline(void)
{
	if (h_open_v) { puts_(h_open_v == 1 ? "</sup>" : "</sub>"); h_open_v = 0; }
	if (h_open_s) { puts_("</s>"); h_open_s = 0; }
	if (h_open_u) { puts_("</u>"); h_open_u = 0; }
	if (h_open_i) { puts_("</i>"); h_open_i = 0; }
	if (h_open_b) { puts_("</b>"); h_open_b = 0; }
	if (h_open_span) { puts_("</span>"); h_open_span = 0; }
}

static void close_anchor(void)
{
	close_inline();
	if (h_open_a) {
		puts_("</a>");
		h_open_a = 0;
	}
}

static void close_table(void)
{
	if (td_open) { puts_("</td>"); td_open = 0; }
	if (tr_open) { puts_("</tr>\n"); tr_open = 0; }
	if (t_open) { puts_("</table>\n"); t_open = 0; }
}

/* Opens or closes table elements to match the paragraph's \intbl. */
static void table_containers(void)
{
	if (!r.intbl) {
		close_table();
		return;
	}
	if (!t_open) {
		puts_("<table border=\"1\" style=\"border-collapse:collapse\">\n");
		t_open = 1;
	}
	if (!tr_open) {
		puts_("<tr>");
		tr_open = 1;
	}
	if (!td_open) {
		puts_("<td>");
		td_open = 1;
	}
}

static void open_para(void)
{
	char style[160];

	if (h_para) {
		return;
	}
	table_containers();
	sb_p = style;
	sb_left = sizeof(style);
	/* Explicit units and line height: LibreOffice ignores a unitless
	 * "margin:0" and would add its own paragraph spacing. */
	if (r.sb > 0) {
		sb_twips("margin-top:", r.sb);
	} else {
		sb_add("margin-top:0pt;");
	}
	if (r.sa > 0) {
		sb_twips("margin-bottom:", r.sa);
	} else {
		sb_add("margin-bottom:0pt;");
	}
	if (r.li > 0) sb_twips("margin-left:", r.li);
	if (r.ri > 0) sb_twips("margin-right:", r.ri);
	if (r.fi) sb_twips("text-indent:", r.fi);
	if (r.sl) {
		sb_twips("line-height:", r.sl < 0 ? -r.sl : r.sl);
	} else {
		sb_add("line-height:100%;");
	}
	if (r.align == 1) sb_add("text-align:center;");
	if (r.align == 2) sb_add("text-align:right;");
	if (r.align == 3) sb_add("text-align:justify;");
	sb_p[-1] = '\0';                    /* drop the last ';' */
	puts_("<p style=\"");
	puts_(style);
	puts_("\">");
	h_para = 1;
	h_para_text = 0;
	h_last_space = 1;                   /* a leading space must be kept */
}

static void put_attr(const char *s)
{
	for (; *s; s++) {
		switch (*s) {
		case '&': puts_("&amp;"); break;
		case '"': puts_("&quot;"); break;
		case '<': puts_("&lt;"); break;
		default: put(*s);
		}
	}
}

static void sync_inline(void)
{
	char style[200];
	long col = rtf_color(r.color), bg = rtf_color(r.bg);

	sb_p = style;
	sb_left = sizeof(style);
	style[0] = '\0';
	if (r.size != 24) {
		sb_add("font-size:");
		sb_num(r.size / 2);
		if (r.size & 1) {
			sb_add(".5");
		}
		sb_add("pt;");
	}
	if (r.font >= 0 && r.font < MAX_FONTS && rfont_name[r.font][0] && !r.sym) {
		static const char *const generic[] = { "", "serif", "sans-serif", "monospace" };

		sb_add("font-family:'");
		sb_add(rfont_name[r.font]);
		sb_add("'");
		if (rfont_fam[r.font]) {
			sb_add(",");
			sb_add(generic[rfont_fam[r.font]]);
		}
		sb_add(";");
	} else if (r.mono) {
		sb_add("font-family:monospace;");
	}
	if (col >= 0) sb_color("color:", col);
	if (bg >= 0) sb_color("background-color:", bg);
	if (r.caps == 1) sb_add("text-transform:uppercase;");
	if (r.caps == 2) sb_add("font-variant:small-caps;");
	if (r.under == 2) sb_add("text-decoration:underline double;");

	if (h_open_a == r.link && h_open_b == r.bold && h_open_i == r.italic &&
	    h_open_u == (r.under == 1) && h_open_s == r.strike && h_open_v == r.vpos &&
	    h_open_span == (style[0] != 0) && (!style[0] || !strcmp(style, h_span))) {
		return;
	}
	if (h_open_a != r.link) {
		close_anchor();
		if (r.link) {
			puts_("<a href=\"");
			put_attr(h_url);
			puts_("\">");
			h_open_a = r.link;
		}
	} else {
		close_inline();
	}
	if (style[0]) {
		puts_("<span style=\"");
		puts_(style);
		puts_("\">");
		h_open_span = 1;
		strcpy(h_span, style);
	}
	if (r.bold) { puts_("<b>"); h_open_b = 1; }
	if (r.italic) { puts_("<i>"); h_open_i = 1; }
	if (r.under == 1) { puts_("<u>"); h_open_u = 1; }
	if (r.strike) { puts_("<s>"); h_open_s = 1; }
	if (r.vpos) { puts_(r.vpos == 1 ? "<sup>" : "<sub>"); h_open_v = r.vpos; }
}

static void end_para(void)
{
	if (!h_para) {
		open_para();                    /* empty paragraph */
		puts_("<br>");
	}
	close_anchor();
	puts_("</p>\n");
	h_para = 0;
}

static void h_end_cell(void)
{
	r.intbl = 1;
	if (h_para) {
		close_anchor();
		puts_("</p>");
		h_para = 0;
	} else {
		table_containers();             /* empty cell */
	}
	if (td_open) {
		puts_("</td>");
		td_open = 0;
	}
}

static void h_end_row(void)
{
	if (h_para) {
		close_anchor();
		puts_("</p>");
		h_para = 0;
	}
	if (td_open) {
		puts_("</td>");
		td_open = 0;
	}
	if (tr_open) {
		puts_("</tr>\n");
		tr_open = 0;
	}
}

/* One Unicode character of document text. */
static void out_char(uint32_t u)
{
	if (r.skip) {
		return;
	}
	if (r.hidden && !r.in_fldinst && !r.in_fonttbl) {
		return;                         /* \\v hidden text */
	}
	if (r.in_fldinst) {
		if (u >= 0x20 && u < 0x80 && fld_n < (int)sizeof(fld_inst) - 1) {
			fld_inst[fld_n++] = (char)u;
		}
		return;
	}
	if (r.in_fonttbl) {
		if (u == ';') {
			if (cur_fontdef >= 0 && cur_fontdef < MAX_FONTS) {
				char *nm = rfont_name[cur_fontdef];

				nm[fname_n] = '\0';
				while (fname_n && nm[fname_n - 1] == ' ') {
					nm[--fname_n] = '\0';
				}
				if (rfont_fam[cur_fontdef] == 0 || ci_contains(nm, "courier")) {
					int generic;

					if (strcmp(guess_family(nm, &generic), "fnil")) {
						rfont_fam[cur_fontdef] = (uint8_t)(generic == F_MONO ? 3 :
						                                   generic == F_SANS ? 2 : 1);
					}
				}
				font_sym[cur_fontdef] = (uint8_t)(ci_equal(nm, "symbol") ? 1 :
				    (ci_contains(nm, "wingdings") || ci_contains(nm, "webdings") ||
				     ci_contains(nm, "dingbats") || fname_charset2) ? 2 :
				    ci_contains(nm, "symbol") ? 3 : 0);
			}
			fname_n = 0;
		} else if (cur_fontdef >= 0 && cur_fontdef < MAX_FONTS && fname_n < FONT_NAME - 1 &&
		           u >= 0x20 && u < 0x80 && u != '\'' && u != '"' && u != '<' && u != '&') {
			rfont_name[cur_fontdef][fname_n++] = (char)u;
		}
		return;
	}
	if (u == '\r' || u == '\n' || u == 0) {
		return;
	}
	open_para();
	sync_inline();
	switch (u) {
	case ' ':
		if (h_last_space) {
			puts_("&nbsp;");
		} else {
			put(' ');
		}
		h_last_space = 1;
		return;
	case '\t':
		puts_("&emsp;");
		h_last_space = 0;
		return;
	case '&': puts_("&amp;"); break;
	case '<': puts_("&lt;"); break;
	case '>': puts_("&gt;"); break;
	case '"': puts_("&quot;"); break;
	case 0xA0: puts_("&nbsp;"); break;
	default:
		if (u < 0x20) {
			return;
		}
		put_utf8(u);
	}
	h_last_space = 0;
	h_para_text = 1;
}

static void uni_char(uint32_t u)
{
	if (u >= 0xD800 && u <= 0xDBFF) {
		pending_high = u;
		return;
	}
	if (u >= 0xDC00 && u <= 0xDFFF) {
		if (pending_high) {
			u = 0x10000UL + ((pending_high - 0xD800) << 10) + (u - 0xDC00);
			pending_high = 0;
		} else {
			u = 0xFFFD;
		}
	}
	out_char(u);
}

/* A byte of text (literal or \'hh) in the document code page. */
static void byte_char(uint8_t b)
{
	if (skip_bytes) {
		skip_bytes--;
		return;
	}
	/* Bullets are often a Symbol (0xB7) or Wingdings character.  Other
	 * symbol-font characters have no sensible Unicode match here, except
	 * one opening a paragraph, which is a list bullet. */
	if (r.sym && b > 0x20 && !r.in_fonttbl && !r.in_fldinst) {
		if (r.sym == 2 || (r.sym == 1 && b == 0xB7)) {
			uni_char(0x2022);
			return;
		}
		if (!h_para || !h_para_text) {
			uni_char(0x2022);
			return;
		}
	}
	uni_char(cp_to_uni(g_hi, b));
}

/* The URL of a HYPERLINK field instruction, or 0. */
static const char *field_url(void)
{
	char *s = fld_inst;
	char *e;

	fld_inst[fld_n] = '\0';
	while (*s == ' ') {
		s++;
	}
	if (!ci_equal_n(s, "hyperlink", 9)) {
		return 0;
	}
	s += 9;
	for (;;) {
		while (*s == ' ') {
			s++;
		}
		if (*s == '\\') {
			/* A switch: \l "bookmark" is a link inside the document. */
			if (lower(s[1]) == 'l') {
				return 0;
			}
			s += 2;
			continue;
		}
		break;
	}
	if (*s == '"') {
		s++;
		e = strchr(s, '"');
	} else {
		e = strchr(s, ' ');
	}
	if (e) {
		*e = '\0';
	}
	return *s ? s : 0;
}

static const char *const skip_dests[] = {
	"stylesheet", "info", "pict", "object", "header", "headerl",
	"headerr", "headerf", "footer", "footerl", "footerr", "footerf", "footnote",
	"xe", "tc", "bkmkstart", "bkmkend", "themedata", "listtable",
	"listoverridetable", "rsidtbl", "generator", "colorschememapping",
	"datastore", "latentstyles", "pgdsctbl", "mmathPr", "xmlnstbl", "filetbl",
	"revtbl", "userprops", "nonshppict", "pn", "pnseclvl", "field_instr",
	"wgrffmtfilter", "fchars", "lchars", "private", "atnid", "atnauthor",
	"annotation", "atrfstart", "atrfend", "comment", "doccomm", "operator",
	"title", "subject", "author", "keywords", "falt", "panose", "fname",
	"shp", "shpinst", "do", "datafield", "formfield",
	0
};

static int is_skip_dest(const char *w)
{
	int k;

	for (k = 0; skip_dests[k]; k++) {
		if (!strcmp(w, skip_dests[k])) {
			return 1;
		}
	}
	return 0;
}

static void set_font(long p)
{
	r.font = (int16_t)p;
	r.mono = (p >= 0 && p < MAX_FONTS) ? rfont_fam[p] == 3 : 0;
	r.sym = (p >= 0 && p < MAX_FONTS) ? font_sym[p] : 0;
}

static int16_t clamp_tw(long p)
{
	return (int16_t)(p < -14400 ? -14400 : p > 14400 ? 14400 : p);
}

static void ctrl_word(const char *w, int has_param, long p, int first_in_group, int starred)
{
	int on = !has_param || p != 0;

	/* Destinations: decided by the first word of a group. */
	if (first_in_group) {
		if (!strcmp(w, "shppict")) {
			return;                     /* Word 97+: holds the picture */
		}
		if (!strcmp(w, "object")) {
			r.skip = 1;                 /* OLE data; \\result has a picture */
			r.in_object = 1;
			return;
		}
		if (!strcmp(w, "result") && r.in_object) {
			r.skip = 0;
			r.in_object = 0;
			return;
		}
		if (!strcmp(w, "fldinst")) {
			r.in_fldinst = 1;
			fld_n = 0;
			return;
		}
		if (!strcmp(w, "fldrslt")) {
			const char *u = field_url();

			if (u) {
				strncpy(h_url, u, sizeof(h_url) - 1);
				h_url[sizeof(h_url) - 1] = '\0';
				link_seq = link_seq % 30000 + 1;
				r.link = (int16_t)link_seq;
			}
			fld_n = 0;
			return;
		}
		if (starred) {
			/* {\*\name ...}: ignorable unless we know it. */
			r.skip = 1;
			return;
		}
		if (!strcmp(w, "fonttbl")) {
			r.in_fonttbl = 1;
			return;
		}
		if (!strcmp(w, "colortbl")) {
			r.in_colortbl = 1;
			col_set = 0;
			col_r = col_g = col_b = 0;
			return;
		}
		if (is_skip_dest(w)) {
			r.skip = 1;
			return;
		}
	}
	if (r.in_colortbl) {
		if (!strcmp(w, "red")) {
			col_r = p;
			col_set = 1;
		} else if (!strcmp(w, "green")) {
			col_g = p;
			col_set = 1;
		} else if (!strcmp(w, "blue")) {
			col_b = p;
			col_set = 1;
		}
		return;
	}
	if (r.in_fonttbl) {
		if (!strcmp(w, "f")) {
			cur_fontdef = (int)p;
			fname_n = 0;
			fname_charset2 = 0;
			if (p >= 0 && p < MAX_FONTS) {
				rfont_name[p][0] = '\0';
				rfont_fam[p] = 0;
			}
		} else if (cur_fontdef >= 0 && cur_fontdef < MAX_FONTS) {
			if (!strcmp(w, "fmodern")) {
				rfont_fam[cur_fontdef] = 3;
			} else if (!strcmp(w, "fswiss")) {
				rfont_fam[cur_fontdef] = 2;
			} else if (!strcmp(w, "froman")) {
				rfont_fam[cur_fontdef] = 1;
			} else if (!strcmp(w, "fcharset")) {
				fname_charset2 = (p == 2);
			}
		}
		return;
	}
	if (r.skip || r.in_fldinst) {
		return;
	}

	switch (w[0]) {
	case 'b':
		if (!strcmp(w, "b")) {
			r.bold = (uint8_t)on;
		} else if (!strcmp(w, "bullet")) {
			uni_char(0x2022);
		}
		return;
	case 'i':
		if (!strcmp(w, "i")) {
			r.italic = (uint8_t)on;
		} else if (!strcmp(w, "intbl")) {
			r.intbl = 1;
		}
		return;
	}

	if (!strcmp(w, "par") || !strcmp(w, "sect") || !strcmp(w, "page")) {
		end_para();
	} else if (!strcmp(w, "cell")) {
		h_end_cell();
	} else if (!strcmp(w, "row")) {
		h_end_row();
	} else if (!strcmp(w, "v")) {
		r.hidden = (uint8_t)on;
	} else if (!strcmp(w, "line")) {
		if (r.hidden) {
			return;
		}
		open_para();
		close_inline();
		puts_("<br>");
		h_last_space = 1;
	} else if (!strcmp(w, "tab")) {
		out_char('\t');
	} else if (!strcmp(w, "ul") || !strcmp(w, "uld") || !strcmp(w, "ulw") ||
	           !strcmp(w, "uldash") || !strcmp(w, "ulth") || !strcmp(w, "ulwave")) {
		r.under = (uint8_t)on;
	} else if (!strcmp(w, "uldb")) {
		r.under = (uint8_t)(on ? 2 : 0);
	} else if (!strcmp(w, "ulnone")) {
		r.under = 0;
	} else if (!strcmp(w, "strike") || !strcmp(w, "striked")) {
		r.strike = (uint8_t)on;
	} else if (!strcmp(w, "super")) {
		r.vpos = 1;
	} else if (!strcmp(w, "sub")) {
		r.vpos = 2;
	} else if (!strcmp(w, "nosupersub")) {
		r.vpos = 0;
	} else if (!strcmp(w, "caps")) {
		r.caps = (uint8_t)(on ? 1 : 0);
	} else if (!strcmp(w, "scaps")) {
		r.caps = (uint8_t)(on ? 2 : 0);
	} else if (!strcmp(w, "plain")) {
		r.bold = r.italic = r.under = r.strike = r.vpos = r.caps = r.hidden = 0;
		r.size = 24;
		r.color = r.bg = 0;
		set_font(deff);
	} else if (!strcmp(w, "fs")) {
		if (has_param && p >= 2 && p <= 255) {
			r.size = (uint8_t)p;
		}
	} else if (!strcmp(w, "f")) {
		set_font(p);
	} else if (!strcmp(w, "cf")) {
		r.color = (int16_t)(p < 0 || p > 255 ? 0 : p);
	} else if (!strcmp(w, "cb") || !strcmp(w, "highlight") || !strcmp(w, "chcbpat")) {
		r.bg = (int16_t)(p < 0 || p > 255 ? 0 : p);
	} else if (!strcmp(w, "deff")) {
		deff = (int)p;
	} else if (!strcmp(w, "pard")) {
		r.align = 0;
		r.li = r.ri = r.fi = r.sb = r.sa = r.sl = 0;
		r.intbl = 0;
	} else if (!strcmp(w, "qc")) {
		r.align = 1;
	} else if (!strcmp(w, "qr")) {
		r.align = 2;
	} else if (!strcmp(w, "qj")) {
		r.align = 3;
	} else if (!strcmp(w, "ql")) {
		r.align = 0;
	} else if (!strcmp(w, "li")) {
		r.li = clamp_tw(p);
	} else if (!strcmp(w, "ri")) {
		r.ri = clamp_tw(p);
	} else if (!strcmp(w, "fi")) {
		r.fi = clamp_tw(p);
	} else if (!strcmp(w, "sb")) {
		r.sb = clamp_tw(p);
	} else if (!strcmp(w, "sa")) {
		r.sa = clamp_tw(p);
	} else if (!strcmp(w, "sl")) {
		/* \sl1000 is "auto" in some writers; ignore it. */
		r.sl = (int16_t)(p == 1000 ? 0 : clamp_tw(p));
	} else if (!strcmp(w, "uc")) {
		r.uc = (uint8_t)(p < 0 ? 0 : p > 8 ? 8 : p);
	} else if (!strcmp(w, "u")) {
		uni_char((uint32_t)(p < 0 ? p + 65536L : p) & 0xFFFFUL);
		skip_bytes = r.uc;
	} else if (!strcmp(w, "emdash")) {
		uni_char(0x2014);
	} else if (!strcmp(w, "endash")) {
		uni_char(0x2013);
	} else if (!strcmp(w, "lquote")) {
		uni_char(0x2018);
	} else if (!strcmp(w, "rquote")) {
		uni_char(0x2019);
	} else if (!strcmp(w, "ldblquote")) {
		uni_char(0x201C);
	} else if (!strcmp(w, "rdblquote")) {
		uni_char(0x201D);
	} else if (!strcmp(w, "emspace") || !strcmp(w, "enspace") || !strcmp(w, "qmspace")) {
		uni_char(' ');
	}
	/* Everything else is ignored. */
}

/* --- pictures ---
 * A \\pict group becomes <img src="data:...">: PNG, JPEG and EMF as they
 * are, a DIB with a BMP file header in front, a Windows metafile with a
 * placeable header in front (so programs know its size).  Device-dependent
 * bitmaps (\\wbitmap) and Mac pictures are dropped. */

enum { PIC_NONE, PIC_PNG, PIC_JPEG, PIC_EMF, PIC_WMF, PIC_DIB };

typedef struct {
	int type;
	long picw, pich, goalw, goalh, scalex, scaley;
	uint32_t nbytes;
	uint8_t head[64];               /* first bytes of the data */
} pict_t;

static pict_t pic;

/* base64 output */
static uint8_t b64_buf[3];
static int b64_n;

static void b64_put(uint8_t b)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

	b64_buf[b64_n++] = b;
	if (b64_n == 3) {
		put(t[b64_buf[0] >> 2]);
		put(t[((b64_buf[0] & 3) << 4) | (b64_buf[1] >> 4)]);
		put(t[((b64_buf[1] & 15) << 2) | (b64_buf[2] >> 6)]);
		put(t[b64_buf[2] & 63]);
		b64_n = 0;
	}
}

static void b64_flush(void)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

	if (b64_n == 1) {
		put(t[b64_buf[0] >> 2]);
		put(t[(b64_buf[0] & 3) << 4]);
		puts_("==");
	} else if (b64_n == 2) {
		put(t[b64_buf[0] >> 2]);
		put(t[((b64_buf[0] & 3) << 4) | (b64_buf[1] >> 4)]);
		put(t[(b64_buf[1] & 15) << 2]);
		put('=');
	}
	b64_n = 0;
}

static void b64_word(unsigned v)
{
	b64_put((uint8_t)(v & 255));
	b64_put((uint8_t)(v >> 8));
}

static void b64_dword(uint32_t v)
{
	b64_word((unsigned)(v & 0xFFFFU));
	b64_word((unsigned)(v >> 16));
}

/* Reads a \\pict group from pos (just after "\\pict" and its delimiter) to
 * its closing brace.  emit 0: fills pic; emit 1: writes the data as
 * base64.  @returns the position after the closing brace. */
static uint32_t scan_pict(const uint8_t H *in, uint32_t pos, uint32_t cb, int emit)
{
	int level = 1, half = -1;

	while (pos < cb) {
		uint8_t c = in[pos++];

		if (c == '{') {
			level++;
		} else if (c == '}') {
			if (--level == 0) {
				break;
			}
		} else if (c == '\\') {
			char w[16];
			int n = 0, neg = 0, has = 0;
			long p = 0;

			if (pos < cb && !is_alpha(in[pos])) {
				/* control symbol; \'hh is not picture data */
				pos += (in[pos] == '\'' && pos + 3 <= cb) ? 3 : 1;
				continue;
			}
			while (pos < cb && is_alpha(in[pos])) {
				if (n < (int)sizeof(w) - 1) {
					w[n++] = (char)in[pos];
				}
				pos++;
			}
			w[n] = '\0';
			if (pos < cb && in[pos] == '-') {
				neg = 1;
				pos++;
			}
			while (pos < cb && is_digit(in[pos])) {
				if (p < 100000000L) {
					p = p * 10 + (in[pos] - '0');
				}
				pos++;
				has = 1;
			}
			if (neg) {
				p = -p;
			}
			if (pos < cb && in[pos] == ' ') {
				pos++;
			}
			if (!strcmp(w, "bin") && has && p > 0) {
				/* Raw binary data instead of hex. */
				uint32_t k, len = (uint32_t)p > cb - pos ? cb - pos : (uint32_t)p;

				for (k = 0; k < len && level == 1; k++) {
					uint8_t b = in[pos + k];

					if (emit) {
						b64_put(b);
					} else {
						if (pic.nbytes < sizeof(pic.head)) {
							pic.head[pic.nbytes] = b;
						}
						pic.nbytes++;
					}
				}
				pos += len;
				continue;
			}
			if (emit || level != 1) {
				continue;
			}
			if (!strcmp(w, "pngblip")) pic.type = PIC_PNG;
			else if (!strcmp(w, "jpegblip")) pic.type = PIC_JPEG;
			else if (!strcmp(w, "emfblip")) pic.type = PIC_EMF;
			else if (!strcmp(w, "wmetafile")) pic.type = PIC_WMF;
			else if (!strcmp(w, "dibitmap")) pic.type = PIC_DIB;
			else if (!strcmp(w, "picw")) pic.picw = p;
			else if (!strcmp(w, "pich")) pic.pich = p;
			else if (!strcmp(w, "picwgoal")) pic.goalw = p;
			else if (!strcmp(w, "pichgoal")) pic.goalh = p;
			else if (!strcmp(w, "picscalex")) pic.scalex = p;
			else if (!strcmp(w, "picscaley")) pic.scaley = p;
		} else if (level == 1 && hex_val(c) >= 0) {
			if (half < 0) {
				half = hex_val(c);
			} else {
				uint8_t b = (uint8_t)(half * 16 + hex_val(c));

				half = -1;
				if (emit) {
					b64_put(b);
				} else {
					if (pic.nbytes < sizeof(pic.head)) {
						pic.head[pic.nbytes] = b;
					}
					pic.nbytes++;
				}
			}
		}
	}
	return pos;
}

static uint32_t le32(const uint8_t *p)
{
	return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Writes the picture of the \\pict group at pos; returns the position after
 * the group. */
static uint32_t do_pict(const uint8_t H *in, uint32_t pos, uint32_t cb)
{
	uint32_t end;
	long tw_w = 0, tw_h = 0;
	const char *mime = 0;

	memset(&pic, 0, sizeof(pic));
	pic.scalex = pic.scaley = 100;
	end = scan_pict(in, pos, cb, 0);
	if (r.skip || r.hidden || r.in_fonttbl || r.in_colortbl || r.in_fldinst || !pic.nbytes) {
		return end;
	}

	/* Displayed size in twips. */
	if (pic.goalw > 0 && pic.goalh > 0) {
		tw_w = pic.goalw;
		tw_h = pic.goalh;
	} else if (pic.type == PIC_WMF || pic.type == PIC_EMF) {
		tw_w = pic.picw * 1440 / 2540;      /* picw is in 0.01 mm */
		tw_h = pic.pich * 1440 / 2540;
	} else {
		tw_w = pic.picw * 15;               /* pixels */
		tw_h = pic.pich * 15;
	}
	tw_w = tw_w * pic.scalex / 100;
	tw_h = tw_h * pic.scaley / 100;

	switch (pic.type) {
	case PIC_PNG: mime = "image/png"; break;
	case PIC_JPEG: mime = "image/jpeg"; break;
	case PIC_EMF: mime = "image/x-emf"; break;
	case PIC_WMF: mime = "image/x-wmf"; break;
	case PIC_DIB:
		if (pic.nbytes >= 40 && le32(pic.head) >= 12 && le32(pic.head) <= 124) {
			mime = "image/bmp";
		}
		break;
	}
	if (!mime) {
		return end;
	}

	open_para();
	sync_inline();
	puts_("<img src=\"data:");
	puts_(mime);
	puts_(";base64,");
	b64_n = 0;
	if (pic.type == PIC_DIB) {
		/* BITMAPFILEHEADER: "BM", file size, 0, offset of the bits. */
		uint32_t hs = le32(pic.head), colors = 0, off;
		unsigned bpp = pic.head[14] | (pic.head[15] << 8);

		if (hs >= 40) {
			colors = le32(pic.head + 32);
			if (!colors && bpp <= 8) {
				colors = 1UL << bpp;
			}
			if (le32(pic.head + 16) == 3 && hs == 40) {
				colors = 3;             /* BI_BITFIELDS masks */
			}
			off = 14 + hs + colors * 4;
		} else {
			bpp = pic.head[10] | (pic.head[11] << 8);   /* BITMAPCOREHEADER */
			off = 14 + hs + (bpp <= 8 ? (1UL << bpp) * 3 : 0);
		}
		b64_put('B');
		b64_put('M');
		b64_dword(14 + pic.nbytes);
		b64_dword(0);
		b64_dword(off);
	} else if (pic.type == PIC_WMF) {
		/* Placeable metafile header, so the size is known. */
		unsigned inch = 1440, w = 1440, h = 1440, sum, k;
		unsigned words[10];

		if (tw_w > 0 && tw_h > 0) {
			while (tw_w > 32000 || tw_h > 32000) {
				tw_w /= 2;
				tw_h /= 2;
				inch /= 2;
			}
			w = (unsigned)tw_w;
			h = (unsigned)tw_h;
		}
		words[0] = 0xCDD7; words[1] = 0x9AC6;   /* key */
		words[2] = 0;                           /* handle */
		words[3] = 0; words[4] = 0;             /* left, top */
		words[5] = w; words[6] = h;             /* right, bottom */
		words[7] = inch;
		words[8] = 0; words[9] = 0;             /* reserved */
		for (sum = 0, k = 0; k < 10; k++) {
			sum ^= words[k];
			b64_word(words[k]);
		}
		b64_word(sum);
	}
	scan_pict(in, pos, cb, 1);
	b64_flush();
	put('"');
	if (tw_w > 0 && tw_h > 0) {
		puts_(" width=\"");
		put_num(tw_w / 15 ? tw_w / 15 : 1);
		puts_("\" height=\"");
		put_num(tw_h / 15 ? tw_h / 15 : 1);
		put('"');
	}
	puts_(" alt=\"\">");
	h_last_space = 0;
	return end;
}

uint32_t rtf_to_html(const uint8_t H *in, uint32_t cb, uint8_t H *out, const uint16_t *hi)
{
	uint32_t pos = 0;
	int first_in_group = 0, starred = 0;

	o_p = out;
	o_n = 0;
	g_hi = hi;
	rdepth = rover = 0;
	memset(&r, 0, sizeof(r));
	r.uc = 1;
	r.size = 24;
	memset(rfont_name, 0, sizeof(rfont_name));
	memset(rfont_fam, 0, sizeof(rfont_fam));
	memset(font_sym, 0, sizeof(font_sym));
	deff = 0;
	cur_fontdef = -1;
	fname_n = 0;
	fname_charset2 = 0;
	nrcolors = 0;
	col_set = 0;
	col_r = col_g = col_b = 0;
	fld_n = 0;
	h_url[0] = '\0';
	link_seq = 0;
	h_para = h_open_b = h_open_i = h_open_u = h_open_s = h_open_v = h_open_span = h_open_a = 0;
	h_span[0] = '\0';
	h_last_space = 0;
	skip_bytes = 0;
	pending_high = 0;
	t_open = tr_open = td_open = 0;

	puts_("<html><head><meta charset=\"utf-8\"></head><body>\n");

	while (pos < cb) {
		uint8_t c = in[pos++];

		if (c == 0) {
			break;
		}
		if (c == '{') {
			if (rdepth < RTF_MAX_DEPTH) {
				rs[rdepth++] = r;
			} else {
				rover++;
			}
			first_in_group = 1;
			starred = 0;
			skip_bytes = 0;
			continue;
		}
		if (c == '}') {
			if (rover) {
				rover--;
			} else if (rdepth) {
				/* Paragraph state belongs to the paragraph, not the group,
				 * for the table flag: keep it when a group ends mid-row. */
				uint8_t intbl = r.intbl;

				r = rs[--rdepth];
				if (intbl && !r.in_fonttbl && !r.skip) {
					r.intbl = intbl;
				}
			}
			first_in_group = 0;
			skip_bytes = 0;
			if (rdepth == 0 && !rover) {
				break;                  /* end of the document */
			}
			continue;
		}
		if (c == '\\') {
			char w[24];
			int n = 0, has_param = 0, neg = 0;
			long p = 0;

			if (pos >= cb) {
				break;
			}
			c = in[pos];
			if (!is_alpha(c)) {
				/* Control symbol. */
				pos++;
				switch (c) {
				case '\'':
					if (pos + 2 <= cb) {
						int hv = 0, k;

						for (k = 0; k < 2; k++) {
							int d = lower(in[pos + k]);

							hv = hv * 16 + (is_digit(d) ? d - '0' :
							               (d >= 'a' && d <= 'f') ? d - 'a' + 10 : 0);
						}
						pos += 2;
						if (!r.skip) {
							byte_char((uint8_t)hv);
						}
					}
					break;
				case '*':
					starred = 1;
					continue;           /* still "first in group" */
				case '~':
					if (!r.skip) uni_char(0xA0);
					break;
				case '_':
					if (!r.skip) uni_char('-');
					break;
				case '-':
					break;              /* optional hyphen */
				case '\\': case '{': case '}':
					if (skip_bytes) {
						skip_bytes--;
					} else {
						out_char(c);
					}
					break;
				case '\r': case '\n':
					if (!r.skip && !r.in_fonttbl && !r.in_colortbl && !r.in_fldinst) {
						end_para();     /* \<newline> is \par */
					}
					break;
				case '\t':
					out_char('\t');
					break;
				}
				first_in_group = 0;
				continue;
			}
			while (pos < cb && is_alpha(in[pos])) {
				if (n < (int)sizeof(w) - 1) {
					w[n++] = (char)in[pos];
				}
				pos++;
			}
			w[n] = '\0';
			if (pos < cb && (in[pos] == '-' || is_digit(in[pos]))) {
				if (in[pos] == '-') {
					neg = 1;
					pos++;
				}
				while (pos < cb && is_digit(in[pos])) {
					if (p < 100000000L) {
						p = p * 10 + (in[pos] - '0');
					}
					pos++;
				}
				has_param = 1;
				if (neg) {
					p = -p;
				}
			}
			if (pos < cb && in[pos] == ' ') {
				pos++;                  /* the delimiting space */
			}
			if (!strcmp(w, "bin")) {
				if (has_param && p > 0) {
					pos = (uint32_t)p > cb - pos ? cb : pos + (uint32_t)p;   /* raw data */
				}
				first_in_group = 0;
				continue;
			}
			if (skip_bytes && strcmp(w, "u")) {
				skip_bytes--;
				first_in_group = 0;
				continue;
			}
			if (first_in_group && !strcmp(w, "pict")) {
				/* The whole picture group, including its closing brace. */
				pos = do_pict(in, pos, cb);
				if (rover) {
					rover--;
				} else if (rdepth) {
					r = rs[--rdepth];
				}
				first_in_group = 0;
				starred = 0;
				if (rdepth == 0 && !rover) {
					break;
				}
				continue;
			}
			ctrl_word(w, has_param, p, first_in_group, starred);
			first_in_group = 0;
			starred = 0;
			continue;
		}
		first_in_group = 0;
		if (c == '\r' || c == '\n') {
			continue;
		}
		if (r.skip) {
			continue;
		}
		if (r.in_colortbl) {
			if (c == ';' && nrcolors < RTF_MAX_COLORS) {
				rcolors[nrcolors++] = col_set ?
				    (((uint32_t)(col_r & 255) << 16) | ((uint32_t)(col_g & 255) << 8) |
				     (uint32_t)(col_b & 255)) : 0xFFFFFFFFUL;
				col_set = 0;
				col_r = col_g = col_b = 0;
			}
			continue;
		}
		if (c >= 0x80 || (r.sym && c > 0x20)) {
			byte_char(c);           /* symbol fonts: may be a bullet */
		} else if (skip_bytes) {
			skip_bytes--;
		} else {
			out_char(c);
		}
	}

	if (h_para) {
		close_anchor();
		puts_("</p>\n");
	}
	close_table();
	puts_("</body></html>\n");
	put('\0');
	return o_n;
}
