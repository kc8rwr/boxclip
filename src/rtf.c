/*
 * VBCLIP - HTML <-> RTF conversion for the Windows 3.x clipboard
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * See rtf.h.  Neither converter is a full parser: they read what browsers,
 * office suites and Windows 3.x word processors put on the clipboard and
 * skip anything they don't understand.  State is kept in static variables
 * rather than on the stack (VBCLIPW has a small stack).
 */

#include <string.h>
#include "rtf.h"
#include "xlat.h"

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
	K_SKIP,         /* contents ignored (head, svg, ...) */
	K_RAW,          /* contents ignored up to the end tag (script, style, ...) */
	K_VOID,         /* no end tag (img, meta, ...) */
	K_BR,
	K_HR,
	K_OTHER         /* no effect, but nests (span, a, table, ...) */
};

/* Paragraph spacing styles. */
enum { SP_NONE, SP_PARA, SP_HEAD };

typedef struct {
	const char *name;
	uint8_t kind;
	int8_t bold, italic, under, strike;
	int8_t vpos;            /* 1 super, 2 sub, 0 normal, -1 unchanged */
	int8_t font;            /* 1 serif, 2 mono, 3 sans, -1 unchanged */
	uint8_t size;           /* half points, 0 unchanged */
	uint8_t space;          /* SP_xxx */
} elem_t;

#define U -1
static const elem_t elems[] = {
	/* name       kind      b  i  u  s  v  f  size sp */
	{ "b",        K_INLINE, 1, U, U, U, U, U, 0, 0 },
	{ "strong",   K_INLINE, 1, U, U, U, U, U, 0, 0 },
	{ "i",        K_INLINE, U, 1, U, U, U, U, 0, 0 },
	{ "em",       K_INLINE, U, 1, U, U, U, U, 0, 0 },
	{ "cite",     K_INLINE, U, 1, U, U, U, U, 0, 0 },
	{ "var",      K_INLINE, U, 1, U, U, U, U, 0, 0 },
	{ "dfn",      K_INLINE, U, 1, U, U, U, U, 0, 0 },
	{ "address",  K_BLOCK,  U, 1, U, U, U, U, 0, 0 },
	{ "u",        K_INLINE, U, U, 1, U, U, U, 0, 0 },
	{ "ins",      K_INLINE, U, U, 1, U, U, U, 0, 0 },
	{ "s",        K_INLINE, U, U, U, 1, U, U, 0, 0 },
	{ "strike",   K_INLINE, U, U, U, 1, U, U, 0, 0 },
	{ "del",      K_INLINE, U, U, U, 1, U, U, 0, 0 },
	{ "sup",      K_INLINE, U, U, U, U, 1, U, 0, 0 },
	{ "sub",      K_INLINE, U, U, U, U, 2, U, 0, 0 },
	{ "code",     K_INLINE, U, U, U, U, U, 2, 0, 0 },
	{ "tt",       K_INLINE, U, U, U, U, U, 2, 0, 0 },
	{ "kbd",      K_INLINE, U, U, U, U, U, 2, 0, 0 },
	{ "samp",     K_INLINE, U, U, U, U, U, 2, 0, 0 },
	{ "small",    K_INLINE, U, U, U, U, U, U, 20, 0 },
	{ "big",      K_INLINE, U, U, U, U, U, U, 28, 0 },
	{ "h1",       K_BLOCK,  1, U, U, U, U, U, 36, SP_HEAD },
	{ "h2",       K_BLOCK,  1, U, U, U, U, U, 30, SP_HEAD },
	{ "h3",       K_BLOCK,  1, U, U, U, U, U, 26, SP_HEAD },
	{ "h4",       K_BLOCK,  1, U, U, U, U, U, 24, SP_HEAD },
	{ "h5",       K_BLOCK,  1, U, U, U, U, U, 20, SP_HEAD },
	{ "h6",       K_BLOCK,  1, U, U, U, U, U, 18, SP_HEAD },
	{ "p",        K_BLOCK,  U, U, U, U, U, U, 0, SP_PARA },
	{ "div",      K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "blockquote", K_BLOCK, U, U, U, U, U, U, 0, SP_PARA },
	{ "center",   K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "section",  K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "article",  K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "header",   K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "footer",   K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "main",     K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "nav",      K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "aside",    K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "figure",   K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "figcaption", K_BLOCK, U, U, U, U, U, U, 0, 0 },
	{ "dl",       K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "dt",       K_BLOCK,  1, U, U, U, U, U, 0, 0 },
	{ "dd",       K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "caption",  K_BLOCK,  1, U, U, U, U, U, 0, 0 },
	{ "table",    K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "form",     K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "fieldset", K_BLOCK,  U, U, U, U, U, U, 0, 0 },
	{ "legend",   K_BLOCK,  1, U, U, U, U, U, 0, 0 },
	{ "ul",       K_LIST,   U, U, U, U, U, U, 0, 0 },
	{ "ol",       K_LIST,   U, U, U, U, U, U, 0, 0 },
	{ "menu",     K_LIST,   U, U, U, U, U, U, 0, 0 },
	{ "dir",      K_LIST,   U, U, U, U, U, U, 0, 0 },
	{ "li",       K_ITEM,   U, U, U, U, U, U, 0, 0 },
	{ "pre",      K_PRE,    U, U, U, U, U, 2, 0, 0 },
	{ "listing",  K_PRE,    U, U, U, U, U, 2, 0, 0 },
	{ "xmp",      K_PRE,    U, U, U, U, U, 2, 0, 0 },
	{ "td",       K_CELL,   U, U, U, U, U, U, 0, 0 },
	{ "th",       K_CELL,   1, U, U, U, U, U, 0, 0 },
	{ "tr",       K_ROW,    U, U, U, U, U, U, 0, 0 },
	{ "head",     K_SKIP,   U, U, U, U, U, U, 0, 0 },
	{ "svg",      K_SKIP,   U, U, U, U, U, U, 0, 0 },
	{ "math",     K_SKIP,   U, U, U, U, U, U, 0, 0 },
	{ "select",   K_SKIP,   U, U, U, U, U, U, 0, 0 },
	{ "object",   K_SKIP,   U, U, U, U, U, U, 0, 0 },
	{ "noscript", K_SKIP,   U, U, U, U, U, U, 0, 0 },
	{ "template", K_SKIP,   U, U, U, U, U, U, 0, 0 },
	{ "script",   K_RAW,    U, U, U, U, U, U, 0, 0 },
	{ "style",    K_RAW,    U, U, U, U, U, U, 0, 0 },
	{ "title",    K_RAW,    U, U, U, U, U, U, 0, 0 },
	{ "textarea", K_RAW,    U, U, U, U, U, U, 0, 0 },
	{ "br",       K_BR,     U, U, U, U, U, U, 0, 0 },
	{ "hr",       K_HR,     U, U, U, U, U, U, 0, 0 },
	{ "img",      K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "meta",     K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "link",     K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "input",    K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "wbr",      K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "col",      K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "area",     K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "base",     K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "source",   K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "embed",    K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "param",    K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ "track",    K_VOID,   U, U, U, U, U, U, 0, 0 },
	{ 0,          K_OTHER,  U, U, U, U, U, U, 0, 0 }   /* anything else */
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

typedef struct {
	char name[12];
	uint8_t kind;
	int8_t bold, italic, under, strike, vpos, font;
	uint8_t size, space;
	int8_t align;           /* 0 left, 1 centre, 2 right, -1 unchanged */
	int8_t color;           /* colour table index, 0 auto, -1 unchanged */
	int16_t counter;        /* ol: last item number; 0 for ul */
} open_t;

static open_t st[MAX_DEPTH];
static int depth;
static int skip_depth;          /* inside K_SKIP elements */

/* Character state written to the RTF so far. */
static int8_t cur_bold, cur_italic, cur_under, cur_strike, cur_vpos, cur_font;
static uint8_t cur_size;
static int8_t cur_color;

/* Paragraph state. */
static int doc_started;         /* a paragraph has been started */
static int para_open;           /* current paragraph has been started */
static int need_break;          /* next content starts a new paragraph */
static int pending_space;       /* collapsed white space before the next text */
static int line_empty;          /* nothing written since the last line start */
static int item_mark;           /* bullet/number pending: 0 none, -1 bullet, n */
static int row_cells;           /* cells written in the current table row */
static int pre_skip_nl;         /* drop a newline right after <pre> */

static const uint16_t *g_hi;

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
 * The colour table must come first in the RTF, so html_to_rtf() reads the
 * HTML once just to collect the colours, then again to write. */

#define MAX_COLORS 32

static uint32_t colors[MAX_COLORS];     /* 0xRRGGBB */
static int ncolors;
static int collecting;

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
				if ((pct && x == 0) || (!pct && x == 0 && frac == 0)) {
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

/* Parses a CSS style attribute for the properties we keep. */
static void apply_style(open_t *e, const char *s)
{
	char prop[24], val[64];
	int n;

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
		n = 0;
		while (*s && *s != ';') {
			if (n < (int)sizeof(val) - 1) {
				val[n++] = (char)lower(*s);
			}
			s++;
		}
		val[n] = '\0';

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
			if (strstr(val, "none")) {
				e->under = 0;
				e->strike = 0;
			}
		} else if (!strcmp(prop, "vertical-align")) {
			if (strstr(val, "super")) {
				e->vpos = 1;
			} else if (strstr(val, "sub")) {
				e->vpos = 2;
			} else if (strstr(val, "baseline")) {
				e->vpos = 0;
			}
		} else if (!strcmp(prop, "font-family")) {
			if (strstr(val, "mono") || strstr(val, "courier") || strstr(val, "consol")) {
				e->font = 2;
			} else if (strstr(val, "sans") || strstr(val, "arial") ||
			           strstr(val, "helvetica") || strstr(val, "verdana")) {
				e->font = 3;
			} else if (strstr(val, "serif") || strstr(val, "times")) {
				e->font = 1;
			}
		} else if (!strcmp(prop, "font-size")) {
			/* Only pt and px; em/% sizes are relative and skipped. */
			long whole = 0, tenth = 0;
			const char *v = val;

			while (*v == ' ') {
				v++;
			}
			while (is_digit(*v)) {
				whole = whole * 10 + (*v++ - '0');
			}
			if (*v == '.') {
				v++;
				if (is_digit(*v)) {
					tenth = *v - '0';
				}
				while (is_digit(*v)) {
					v++;
				}
			}
			if (whole || tenth) {
				long half = 0;

				if (!strncmp(v, "pt", 2)) {
					half = (whole * 10 + tenth) / 5;
				} else if (!strncmp(v, "px", 2)) {
					half = (whole * 10 + tenth) * 3 / 20;       /* 0.75 pt/px */
				}
				if (half >= 8 && half <= 144) {
					e->size = (uint8_t)half;
				}
			}
		} else if (!strcmp(prop, "color")) {
			uint32_t rgb;

			if (parse_color(val, &rgb)) {
				e->color = color_index(rgb);
			}
		} else if (!strcmp(prop, "text-align")) {
			if (strstr(val, "center")) {
				e->align = 1;
			} else if (strstr(val, "right")) {
				e->align = 2;
			} else if (strstr(val, "left") || strstr(val, "justify")) {
				e->align = 0;
			}
		}
	}
}

/* Writes control words for any character property that changed. */
static void sync_chars(void)
{
	int8_t b = 0, it = 0, un = 0, sk = 0, vp = 0, fo = 1, co = 0;
	uint8_t sz = 24;
	int k;

	for (k = 0; k < depth; k++) {
		if (st[k].bold >= 0) b = st[k].bold;
		if (st[k].italic >= 0) it = st[k].italic;
		if (st[k].under >= 0) un = st[k].under;
		if (st[k].strike >= 0) sk = st[k].strike;
		if (st[k].vpos >= 0) vp = st[k].vpos;
		if (st[k].font >= 0) fo = st[k].font;
		if (st[k].size) sz = st[k].size;
		if (st[k].color >= 0) co = st[k].color;
	}
	if (b == cur_bold && it == cur_italic && un == cur_under && sk == cur_strike &&
	    vp == cur_vpos && fo == cur_font && sz == cur_size && co == cur_color) {
		return;
	}
	if (b != cur_bold) puts_(b ? "\\b" : "\\b0");
	if (it != cur_italic) puts_(it ? "\\i" : "\\i0");
	if (un != cur_under) puts_(un ? "\\ul" : "\\ulnone");
	if (sk != cur_strike) puts_(sk ? "\\strike" : "\\strike0");
	if (vp != cur_vpos) puts_(vp == 1 ? "\\super" : vp == 2 ? "\\sub" : "\\nosupersub");
	if (fo != cur_font) {
		puts_("\\f");
		put_num(fo - 1);
	}
	if (sz != cur_size) {
		puts_("\\fs");
		put_num(sz);
	}
	if (co != cur_color) {
		puts_("\\cf");
		put_num(co);
	}
	put(' ');
	cur_bold = b; cur_italic = it; cur_under = un; cur_strike = sk;
	cur_vpos = vp; cur_font = fo; cur_size = sz; cur_color = co;
}

/* Starts a paragraph if one is due: \par, then the paragraph properties. */
static void start_para(void)
{
	int k, lists = 0, quotes = 0, space = 0;
	int8_t align = 0;
	long indent;

	if (para_open && !need_break) {
		return;
	}
	if (doc_started) {
		puts_("\\par\r\n");
	}
	doc_started = 1;
	para_open = 1;
	need_break = 0;
	line_empty = 1;
	pending_space = 0;

	for (k = 0; k < depth; k++) {
		if (st[k].kind == K_LIST) {
			lists++;
		} else if (!strcmp(st[k].name, "blockquote") || !strcmp(st[k].name, "dd")) {
			quotes++;
		}
		if (st[k].align >= 0) {
			align = st[k].align;
		}
		if (st[k].space) {
			space = st[k].space;
		}
	}
	puts_("\\pard");
	if (align == 1) {
		puts_("\\qc");
	} else if (align == 2) {
		puts_("\\qr");
	}
	if (space == SP_HEAD) {
		puts_("\\sb240\\sa120");
	} else if (space == SP_PARA) {
		puts_("\\sa120");
	}
	indent = 360L * (lists + quotes);
	if (item_mark && lists) {
		puts_("\\fi-360\\li");
		put_num(indent);
		puts_("\\tx");
		put_num(indent);
	} else if (indent) {
		puts_("\\li");
		put_num(indent);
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
		if (cur_under || cur_strike || cur_vpos) {
			sync_chars();
		}
		put(' ');
		pending_space = 0;
	}
	sync_chars();
	line_empty = 0;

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
	switch (c) {
	case 0x2013: puts_("\\endash "); return;
	case 0x2014: puts_("\\emdash "); return;
	case 0x2018: puts_("\\lquote "); return;
	case 0x2019: puts_("\\rquote "); return;
	case 0x201C: puts_("\\ldblquote "); return;
	case 0x201D: puts_("\\rdblquote "); return;
	case 0x2022: puts_("\\bullet "); return;
	}
	if (b >= 0x80) {
		puts_("\\'");
		put_hex2(b);
	} else {
		put((char)b);
	}
}

/* Pops open elements down to and including index k. */
static void pop_to(int k)
{
	while (depth > k) {
		open_t *e = &st[--depth];

		switch (e->kind) {
		case K_BLOCK: case K_LIST: case K_ITEM: case K_PRE: case K_ROW:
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

static char g_attr[256];        /* style attribute of the current tag */
static char g_align[12];        /* align attribute */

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

static void start_tag(const char *name, int self_close)
{
	const elem_t *d = find_elem(name);
	open_t *e;
	int k;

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
		k = find_open("td", "th", K_ROW, K_LIST);
		if (k >= 0) {
			pop_to(k);
		}
		break;
	case K_ROW:
		k = find_open("tr", 0, K_LIST, K_LIST);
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
	e->align = !strcmp(name, "center") ? 1 : -1;
	e->counter = 0;
	e->color = -1;
	if (g_align[0]) {
		if (!strcmp(g_align, "center")) {
			e->align = 1;
		} else if (!strcmp(g_align, "right")) {
			e->align = 2;
		} else if (!strcmp(g_align, "left")) {
			e->align = 0;
		}
	}
	if (g_attr[0]) {
		apply_style(e, g_attr);
	}

	switch (d->kind) {
	case K_SKIP:
		skip_depth++;
		break;
	case K_BLOCK: case K_LIST: case K_ROW:
		block_boundary();
		if (d->kind == K_ROW) {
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
	}
	/* Unmatched end tag: ignored. */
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

	/* Attributes: only style and align are kept. */
	g_attr[0] = '\0';
	g_align[0] = '\0';
	for (;;) {
		char an[8];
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
			if (c == 0) {
				break;                  /* end of input */
			}
			i_pos -= (c < 0x80) ? (i_utf16 ? 2 : 1) : 0;
			continue;
		}
		which = !strcmp(an, "style") ? 1 : !strcmp(an, "align") ? 2 : 0;
		if (!strcmp(an, "face") || !strcmp(an, "color")) {
			/* <font face=... color=...>: kept as style properties. */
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
			char *dst = which == 1 ? g_attr : which == 2 ? g_align : 0;
			int cap = which == 1 ? (int)sizeof(g_attr) - 1 : (int)sizeof(g_align) - 1;
			int dn = 0;

			if (which == 3) {
				/* Append to the style text. */
				dn = (int)strlen(g_attr);
				dst = g_attr;
				cap = (int)sizeof(g_attr) - 1;
			} else if (which == 1 && g_attr[0]) {
				/* style after face: append too. */
				dn = (int)strlen(g_attr);
				if (dn < cap) {
					g_attr[dn++] = ';';
				}
			}

			if (c == '"' || c == '\'') {
				uint32_t q = c;

				while (!at_end() && (c = next_cp()) != q) {
					if (dst && dn < cap && c < 0x80) {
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
	doc_started = para_open = need_break = pending_space = 0;
	line_empty = 1;
	item_mark = row_cells = pre_skip_nl = 0;
	cur_bold = cur_italic = cur_under = cur_strike = cur_vpos = 0;
	cur_font = 1;
	cur_size = 24;
	cur_color = 0;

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
}

/* True if the input may mention a colour ("olor" in color=/color:). */
static int may_have_colors(const uint8_t H *in, uint32_t cb)
{
	uint32_t k;

	if (cb >= 2 && (in[1] == 0 || (in[0] == 0xFF && in[1] == 0xFE))) {
		return 1;                       /* UTF-16: don't bother checking */
	}
	for (k = 0; k + 4 <= cb; k++) {
		if (in[k] == 'o' && in[k + 1] == 'l' && in[k + 2] == 'o' && in[k + 3] == 'r') {
			return 1;
		}
	}
	return 0;
}

uint32_t html_to_rtf(const uint8_t H *in, uint32_t cb, uint8_t H *out,
                     const uint16_t *hi, uint16_t cp)
{
	const char *cs = charset_for(cp);
	int k;

	g_hi = hi;

	/* Pass 1: collect the colours. */
	ncolors = 0;
	if (may_have_colors(in, cb)) {
		collecting = 1;
		o_p = 0;
		html_reset(in, cb);
		html_body();
		collecting = 0;
	}

	/* Pass 2: write. */
	o_p = out;
	o_n = 0;
	html_reset(in, cb);

	puts_("{\\rtf1\\ansi\\ansicpg");
	put_num(cp);
	puts_("\\deff0{\\fonttbl{\\f0\\froman\\fcharset");
	puts_(cs);
	puts_(" Times New Roman;}{\\f1\\fmodern\\fcharset");
	puts_(cs);
	puts_(" Courier New;}{\\f2\\fswiss\\fcharset");
	puts_(cs);
	puts_(" Arial;}}");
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

/* ============================================================ RTF -> HTML */

#define RTF_MAX_DEPTH 64
#define MAX_FONTS 64

typedef struct {
	uint8_t bold, italic, under, strike, vpos, mono;
	uint8_t skip;           /* destination whose text is ignored */
	uint8_t uc;             /* bytes to skip after \u */
	uint8_t in_fonttbl;
	uint8_t size;           /* half points */
	int8_t align;
	int16_t li;             /* left indent, twips */
	int16_t font;
	uint8_t sym;            /* font_sym of the current font */
	uint8_t in_colortbl;
	int16_t color;          /* \\cf index, 0 automatic */
} rstate_t;

static rstate_t rs[RTF_MAX_DEPTH];
static int rdepth, rover;               /* stack depth; levels beyond the stack */
static rstate_t r;                      /* current state */

static uint8_t font_mono[MAX_FONTS];
static uint8_t font_sym[MAX_FONTS];       /* 1 Symbol, 2 Wingdings and similar */
static int deff;
static int cur_fontdef;                 /* font being defined in \fonttbl */
static char fname[16];
static int fname_n;
static int fname_family_mono;
static int fname_charset2;              /* \fcharset2: symbol font */

/* HTML output state. */
static int h_para;                      /* <p> is open */
static int h_open_b, h_open_i, h_open_u, h_open_s, h_open_v, h_open_span;
static uint8_t h_span_size, h_span_mono;
static int16_t h_span_color;

#define RTF_MAX_COLORS 64
static uint32_t rcolors[RTF_MAX_COLORS];        /* 0xRRGGBB, or 0xFFFFFFFF auto */
static int nrcolors;
static long col_r, col_g, col_b;
static int col_set;

/* The colour for \\cf index c, or -1 for automatic/unknown. */
static long rtf_color(int c)
{
	if (c <= 0 || c >= nrcolors || rcolors[c] == 0xFFFFFFFFUL) {
		return -1;
	}
	return (long)rcolors[c];
}
static int h_last_space;
static int skip_bytes;                  /* still to skip after \u */
static uint32_t pending_high;           /* high surrogate from \u */

static void close_inline(void)
{
	if (h_open_v) { puts_(h_open_v == 1 ? "</sup>" : "</sub>"); h_open_v = 0; }
	if (h_open_s) { puts_("</s>"); h_open_s = 0; }
	if (h_open_u) { puts_("</u>"); h_open_u = 0; }
	if (h_open_i) { puts_("</i>"); h_open_i = 0; }
	if (h_open_b) { puts_("</b>"); h_open_b = 0; }
	if (h_open_span) { puts_("</span>"); h_open_span = 0; }
}

static void open_para(void)
{
	if (h_para) {
		return;
	}
	puts_("<p style=\"margin:0");
	if (r.li > 0) {
		puts_(";margin-left:");
		put_num(r.li / 20);
		puts_("pt");
	}
	if (r.align == 1) {
		puts_(";text-align:center");
	} else if (r.align == 2) {
		puts_(";text-align:right");
	} else if (r.align == 3) {
		puts_(";text-align:justify");
	}
	puts_("\">");
	h_para = 1;
	h_last_space = 1;                   /* a leading space must be kept */
}

static void sync_inline(void)
{
	long col = rtf_color(r.color);
	int want_span = (r.size != 24) || r.mono || col >= 0;

	if (h_open_b == r.bold && h_open_i == r.italic && h_open_u == r.under &&
	    h_open_s == r.strike && h_open_v == r.vpos && h_open_span == want_span &&
	    (!want_span || (h_span_size == r.size && h_span_mono == r.mono &&
	                    rtf_color(h_span_color) == col))) {
		return;
	}
	close_inline();
	if (want_span) {
		puts_("<span style=\"");
		if (r.size != 24) {
			puts_("font-size:");
			put_num(r.size / 2);
			if (r.size & 1) {
				puts_(".5");
			}
			puts_("pt;");
		}
		if (r.mono) {
			puts_("font-family:'Courier New',monospace;");
		}
		if (col >= 0) {
			puts_("color:#");
			put_hex2((unsigned)((col >> 16) & 255));
			put_hex2((unsigned)((col >> 8) & 255));
			put_hex2((unsigned)(col & 255));
		}
		puts_("\">");
		h_open_span = 1;
		h_span_size = r.size;
		h_span_mono = r.mono;
		h_span_color = r.color;
	}
	if (r.bold) { puts_("<b>"); h_open_b = 1; }
	if (r.italic) { puts_("<i>"); h_open_i = 1; }
	if (r.under) { puts_("<u>"); h_open_u = 1; }
	if (r.strike) { puts_("<s>"); h_open_s = 1; }
	if (r.vpos) { puts_(r.vpos == 1 ? "<sup>" : "<sub>"); h_open_v = r.vpos; }
}

static void end_para(void)
{
	if (!h_para) {
		puts_("<p style=\"margin:0\"><br></p>\n");   /* empty paragraph */
		return;
	}
	close_inline();
	puts_("</p>\n");
	h_para = 0;
}

/* One Unicode character of document text. */
static void out_char(uint32_t u)
{
	if (r.skip) {
		return;
	}
	if (r.in_fonttbl) {
		if (u == ';') {
			if (cur_fontdef >= 0 && cur_fontdef < MAX_FONTS) {
				fname[fname_n] = '\0';
				font_mono[cur_fontdef] = (uint8_t)(fname_family_mono ||
				    strstr(fname, "Courier") || strstr(fname, "Mono") ||
				    strstr(fname, "Consolas") || strstr(fname, "Fixedsys") ||
				    strstr(fname, "Terminal") || strstr(fname, "Letter Gothic"));
				font_sym[cur_fontdef] = (uint8_t)(strstr(fname, "Symbol") ? 1 :
				    (strstr(fname, "Wingdings") || strstr(fname, "Webdings") ||
				     strstr(fname, "Dingbats") || fname_charset2) ? 2 : 0);
			}
			fname_n = 0;
		} else if (fname_n < (int)sizeof(fname) - 1 && u < 0x80) {
			fname[fname_n++] = (char)u;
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
	/* Bullets are often a Symbol (0xB7) or Wingdings character; other
	 * symbol-font characters have no sensible Unicode match here. */
	if (r.sym && b > 0x20 && !r.in_fonttbl) {
		if (r.sym == 2 || b == 0xB7) {
			uni_char(0x2022);
			return;
		}
	}
	uni_char(cp_to_uni(g_hi, b));
}

static const char *const skip_dests[] = {
	"stylesheet", "info", "pict", "object", "header", "headerl",
	"headerr", "headerf", "footer", "footerl", "footerr", "footerf", "footnote",
	"fldinst", "xe", "tc", "bkmkstart", "bkmkend", "themedata", "listtable",
	"listoverridetable", "rsidtbl", "generator", "colorschememapping",
	"datastore", "latentstyles", "pgdsctbl", "mmathPr", "xmlnstbl", "filetbl",
	"revtbl", "userprops", "nonshppict", "pn", "pnseclvl", "field_instr",
	"wgrffmtfilter", "fchars", "lchars", "private", "atnid", "atnauthor",
	"annotation", "atrfstart", "atrfend", "comment", "doccomm", "operator",
	"title", "subject", "author", "keywords", "falt", "panose", "fname",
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

static void ctrl_word(const char *w, int has_param, long p, int first_in_group, int starred)
{
	/* Destinations: decided by the first word of a group. */
	if (first_in_group) {
		if (starred) {
			/* {\*\name ...}: ignorable unless we know it (we know none). */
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
			fname_family_mono = 0;
			fname_charset2 = 0;
		} else if (!strcmp(w, "fmodern")) {
			fname_family_mono = 1;
		} else if (!strcmp(w, "fcharset")) {
			fname_charset2 = (p == 2);
		}
		return;
	}
	if (r.skip) {
		return;
	}

	if (!strcmp(w, "par") || !strcmp(w, "sect") || !strcmp(w, "page") || !strcmp(w, "row")) {
		end_para();
	} else if (!strcmp(w, "line")) {
		open_para();
		close_inline();
		puts_("<br>");
		h_last_space = 1;
	} else if (!strcmp(w, "tab") || !strcmp(w, "cell")) {
		out_char('\t');
	} else if (!strcmp(w, "b")) {
		r.bold = (uint8_t)(!has_param || p != 0);
	} else if (!strcmp(w, "i")) {
		r.italic = (uint8_t)(!has_param || p != 0);
	} else if (!strcmp(w, "ul") || !strcmp(w, "uld") || !strcmp(w, "uldb") ||
	           !strcmp(w, "ulw") || !strcmp(w, "uldash") || !strcmp(w, "ulth") ||
	           !strcmp(w, "ulwave")) {
		r.under = (uint8_t)(!has_param || p != 0);
	} else if (!strcmp(w, "ulnone")) {
		r.under = 0;
	} else if (!strcmp(w, "strike") || !strcmp(w, "striked")) {
		r.strike = (uint8_t)(!has_param || p != 0);
	} else if (!strcmp(w, "super")) {
		r.vpos = 1;
	} else if (!strcmp(w, "sub")) {
		r.vpos = 2;
	} else if (!strcmp(w, "nosupersub")) {
		r.vpos = 0;
	} else if (!strcmp(w, "plain")) {
		r.bold = r.italic = r.under = r.strike = r.vpos = 0;
		r.size = 24;
		r.font = (int16_t)deff;
		r.color = 0;
		r.mono = (deff >= 0 && deff < MAX_FONTS) ? font_mono[deff] : 0;
		r.sym = (deff >= 0 && deff < MAX_FONTS) ? font_sym[deff] : 0;
	} else if (!strcmp(w, "fs")) {
		if (has_param && p >= 2 && p <= 255) {
			r.size = (uint8_t)p;
		}
	} else if (!strcmp(w, "f")) {
		r.font = (int16_t)p;
		r.mono = (p >= 0 && p < MAX_FONTS) ? font_mono[p] : 0;
		r.sym = (p >= 0 && p < MAX_FONTS) ? font_sym[p] : 0;
	} else if (!strcmp(w, "cf")) {
		r.color = (int16_t)(p < 0 || p > 255 ? 0 : p);
	} else if (!strcmp(w, "deff")) {
		deff = (int)p;
	} else if (!strcmp(w, "pard")) {
		r.align = 0;
		r.li = 0;
	} else if (!strcmp(w, "qc")) {
		r.align = 1;
	} else if (!strcmp(w, "qr")) {
		r.align = 2;
	} else if (!strcmp(w, "qj")) {
		r.align = 3;
	} else if (!strcmp(w, "ql")) {
		r.align = 0;
	} else if (!strcmp(w, "li")) {
		r.li = (int16_t)(p < 0 ? 0 : p > 14400 ? 14400 : p);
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
	} else if (!strcmp(w, "bullet")) {
		uni_char(0x2022);
	} else if (!strcmp(w, "emspace") || !strcmp(w, "enspace") || !strcmp(w, "qmspace")) {
		uni_char(' ');
	}
	/* Everything else is ignored. */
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
	memset(font_mono, 0, sizeof(font_mono));
	memset(font_sym, 0, sizeof(font_sym));
	fname_charset2 = 0;
	deff = 0;
	cur_fontdef = -1;
	fname_n = 0;
	fname_family_mono = 0;
	h_para = h_open_b = h_open_i = h_open_u = h_open_s = h_open_v = h_open_span = 0;
	h_span_size = 24;
	h_span_mono = 0;
	h_span_color = 0;
	nrcolors = 0;
	col_set = 0;
	col_r = col_g = col_b = 0;
	h_last_space = 0;
	skip_bytes = 0;
	pending_high = 0;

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
				r = rs[--rdepth];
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
					if (!r.skip) end_para();  /* \<newline> is \par */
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
				pos += (has_param && p > 0) ? (uint32_t)p : 0;   /* raw data */
				first_in_group = 0;
				continue;
			}
			if (skip_bytes && strcmp(w, "u")) {
				skip_bytes--;
				first_in_group = 0;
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
		if (r.in_colortbl && !r.skip) {
			if (c == ';' && nrcolors < RTF_MAX_COLORS) {
				rcolors[nrcolors++] = col_set ?
				    (((uint32_t)(col_r & 255) << 16) | ((uint32_t)(col_g & 255) << 8) |
				     (uint32_t)(col_b & 255)) : 0xFFFFFFFFUL;
				col_set = 0;
				col_r = col_g = col_b = 0;
			}
			continue;
		}
		if (r.in_fonttbl && !r.skip) {
			out_char(c);
			continue;
		}
		if (r.skip) {
			continue;
		}
		if (c >= 0x80) {
			byte_char(c);
		} else if (skip_bytes) {
			skip_bytes--;
		} else {
			out_char(c);
		}
	}

	if (h_para) {
		close_inline();
		puts_("</p>\n");
	}
	puts_("</body></html>\n");
	put('\0');
	return o_n;
}
