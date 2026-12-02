/*
 * BOXCLIP - DIB (device-independent bitmap) conversion for Windows 3.x
 * Copyright (C) 2026 Leif Burrow
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "dib.h"

#define BI_RGB            0
#define BI_RLE8           1
#define BI_RLE4           2
#define BI_BITFIELDS      3
#define BI_ALPHABITFIELDS 6

#define MAX_DIM           32768L

typedef struct {
	uint32_t hs;                /* source header size */
	int32_t  w, h;              /* h is the absolute height */
	int      topdown;
	unsigned bpp;
	uint32_t comp;
	uint32_t ncolors;           /* palette entries in the source */
	unsigned pal_entry;         /* 3 (core header) or 4 bytes */
	uint32_t pal_off, bits_off;
	uint32_t src_stride;
	uint32_t mask[4];           /* R, G, B, A for 16/32 bpp */
	int      convert;           /* 16/32 bpp -> 24 bpp */
	int      use_alpha;
	unsigned out_bpp;
	uint32_t out_colors;
	uint32_t out_stride;
	uint32_t out_bits_size;
	int32_t  xppm, yppm;
} dibinfo_t;

static uint32_t rd16(const uint8_t DIB_HUGE *p, uint32_t off)
{
	return (uint32_t)p[off] | ((uint32_t)p[off + 1] << 8);
}

static uint32_t rd32(const uint8_t DIB_HUGE *p, uint32_t off)
{
	return rd16(p, off) | (rd16(p, off + 2) << 16);
}

static void wr16(uint8_t DIB_HUGE *p, uint32_t off, uint32_t v)
{
	p[off] = (uint8_t)v;
	p[off + 1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t DIB_HUGE *p, uint32_t off, uint32_t v)
{
	wr16(p, off, v & 0xFFFF);
	wr16(p, off + 2, v >> 16);
}

static uint32_t stride_of(int32_t w, unsigned bpp)
{
	return (((uint32_t)w * bpp + 31) / 32) * 4;
}

/* Extracts one channel and scales it to 0-255. */
static unsigned channel(uint32_t v, uint32_t mask)
{
	unsigned shift = 0, bits = 0;
	uint32_t c, maxv;

	if (!mask) {
		return 0;
	}
	while (!(mask & 1)) {
		mask >>= 1;
		v >>= 1;
		shift++;
	}
	maxv = mask;
	while (mask) {
		bits++;
		mask >>= 1;
	}
	c = v & maxv;
	if (bits >= 8) {
		return (unsigned)(c >> (bits - 8));
	}
	return (unsigned)((c * 255 + maxv / 2) / maxv);
}

static int parse(const uint8_t DIB_HUGE *in, uint32_t cb, dibinfo_t *d)
{
	uint32_t need;
	unsigned i;

	if (cb < 12) {
		return -1;
	}
	for (i = 0; i < sizeof(*d); i++) {
		((uint8_t *)d)[i] = 0;
	}
	d->hs = rd32(in, 0);

	if (d->hs == 12) {                              /* OS/2 core header */
		d->w = (int32_t)rd16(in, 4);
		d->h = (int32_t)rd16(in, 6);
		d->bpp = (unsigned)rd16(in, 10);
		d->comp = BI_RGB;
		d->pal_entry = 3;
		d->ncolors = d->bpp <= 8 ? (1UL << d->bpp) : 0;
		d->pal_off = 12;
	} else if (d->hs >= 40 && d->hs <= cb) {
		uint32_t used;
		int32_t h = (int32_t)rd32(in, 8);

		d->w = (int32_t)rd32(in, 4);
		d->topdown = h < 0;
		d->h = h < 0 ? -h : h;
		d->bpp = (unsigned)rd16(in, 14);
		d->comp = rd32(in, 16);
		d->xppm = (int32_t)rd32(in, 24);
		d->yppm = (int32_t)rd32(in, 28);
		used = rd32(in, 32);
		d->pal_entry = 4;
		d->pal_off = d->hs;
		if (d->comp == BI_BITFIELDS || d->comp == BI_ALPHABITFIELDS) {
			unsigned nmask = d->comp == BI_ALPHABITFIELDS ? 4 : 3;

			if (d->hs >= 52) {
				d->mask[0] = rd32(in, 40);
				d->mask[1] = rd32(in, 44);
				d->mask[2] = rd32(in, 48);
				if (d->hs >= 56) {
					d->mask[3] = rd32(in, 52);
				}
			} else {
				/* 40-byte header: masks follow it. */
				if (d->hs + 4 * nmask > cb) {
					return -1;
				}
				for (i = 0; i < nmask; i++) {
					d->mask[i] = rd32(in, d->hs + 4 * i);
				}
				d->pal_off += 4 * nmask;
			}
			d->comp = BI_BITFIELDS;
		} else if (d->hs >= 56 && d->bpp == 32 && d->comp == BI_RGB) {
			d->mask[3] = rd32(in, 52);  /* V4/V5 may declare alpha anyway */
		}
		if (d->bpp <= 8) {
			d->ncolors = used ? used : (1UL << d->bpp);
			if (d->ncolors > (1UL << d->bpp)) {
				d->ncolors = 1UL << d->bpp;
			}
		} else {
			d->ncolors = used;          /* optional palette; skipped */
			if (d->ncolors > 256) {
				return -1;
			}
		}
	} else {
		return -1;
	}

	if (d->w <= 0 || d->h <= 0 || d->w > MAX_DIM || d->h > MAX_DIM) {
		return -1;
	}
	switch (d->bpp) {
	case 1: case 4: case 8: case 24:
		if (d->comp == BI_RLE8 && d->bpp != 8) return -1;
		if (d->comp == BI_RLE4 && d->bpp != 4) return -1;
		if (d->comp != BI_RGB && d->comp != BI_RLE8 && d->comp != BI_RLE4) return -1;
		if ((d->comp == BI_RLE8 || d->comp == BI_RLE4) && d->topdown) return -1;
		break;
	case 16: case 32:
		if (d->comp != BI_RGB && d->comp != BI_BITFIELDS) return -1;
		if (d->comp == BI_RGB) {
			if (d->bpp == 16) {
				d->mask[0] = 0x7C00; d->mask[1] = 0x03E0; d->mask[2] = 0x001F;
			} else {
				d->mask[0] = 0xFF0000UL; d->mask[1] = 0xFF00; d->mask[2] = 0xFF;
			}
		}
		d->convert = 1;
		break;
	default:
		return -1;
	}

	d->bits_off = d->pal_off + d->ncolors * d->pal_entry;
	d->src_stride = stride_of(d->w, d->bpp);

	if (d->comp == BI_RLE8 || d->comp == BI_RLE4) {
		if (d->bits_off >= cb) {
			return -1;
		}
		d->out_bpp = d->bpp;
		d->out_bits_size = cb - d->bits_off;
	} else {
		need = d->bits_off + d->src_stride * (uint32_t)d->h;
		if (need > cb || need < d->bits_off) {
			return -1;
		}
		d->out_bpp = d->convert ? 24 : d->bpp;
		d->out_stride = stride_of(d->w, d->out_bpp);
		d->out_bits_size = d->out_stride * (uint32_t)d->h;
	}
	d->out_colors = d->out_bpp <= 8 ? d->ncolors : 0;

	/* Only honour alpha if some pixel actually has it: many 32 bpp images
	 * leave the alpha byte at 0 while meaning "opaque". */
	if (d->convert && d->mask[3]) {
		int32_t x, y;

		for (y = 0; y < d->h && !d->use_alpha; y++) {
			uint32_t row = d->bits_off + (uint32_t)y * d->src_stride;

			for (x = 0; x < d->w; x++) {
				uint32_t v = d->bpp == 32 ? rd32(in, row + (uint32_t)x * 4)
				                          : rd16(in, row + (uint32_t)x * 2);
				if (v & d->mask[3]) {
					d->use_alpha = 1;
					break;
				}
			}
		}
	}
	return 0;
}

int dib_normalized_size(const uint8_t DIB_HUGE *in, uint32_t cb, uint32_t *out_size)
{
	dibinfo_t d;

	if (parse(in, cb, &d)) {
		return -1;
	}
	*out_size = DIB_HEADER_SIZE + d.out_colors * 4 + d.out_bits_size;
	return 0;
}

int dib_normalize(const uint8_t DIB_HUGE *in, uint32_t cb, uint8_t DIB_HUGE *out)
{
	dibinfo_t d;
	uint32_t i, out_bits;
	int32_t y;

	if (parse(in, cb, &d)) {
		return -1;
	}

	/* Header. */
	wr32(out, 0, DIB_HEADER_SIZE);
	wr32(out, 4, (uint32_t)d.w);
	wr32(out, 8, (uint32_t)d.h);
	wr16(out, 12, 1);
	wr16(out, 14, d.out_bpp);
	wr32(out, 16, d.convert ? BI_RGB : d.comp);
	wr32(out, 20, d.out_bits_size);
	wr32(out, 24, (uint32_t)d.xppm);
	wr32(out, 28, (uint32_t)d.yppm);
	wr32(out, 32, d.out_colors);
	wr32(out, 36, 0);

	/* Palette (RGBQUAD), widening RGBTRIPLE from core headers. */
	for (i = 0; i < d.out_colors; i++) {
		uint32_t s = d.pal_off + i * d.pal_entry;
		uint32_t o = DIB_HEADER_SIZE + i * 4;

		out[o] = in[s];
		out[o + 1] = in[s + 1];
		out[o + 2] = in[s + 2];
		out[o + 3] = 0;
	}
	out_bits = DIB_HEADER_SIZE + d.out_colors * 4;

	if (d.comp == BI_RLE8 || d.comp == BI_RLE4) {
		for (i = 0; i < d.out_bits_size; i++) {
			out[out_bits + i] = in[d.bits_off + i];
		}
		return 0;
	}

	/* Rows, bottom-up in the output. */
	for (y = 0; y < d.h; y++) {
		int32_t src_y = d.topdown ? (d.h - 1 - y) : y;
		uint32_t s = d.bits_off + (uint32_t)src_y * d.src_stride;
		uint32_t o = out_bits + (uint32_t)y * d.out_stride;

		if (!d.convert) {
			for (i = 0; i < d.src_stride; i++) {
				out[o + i] = in[s + i];
			}
			continue;
		}
		for (i = 0; i < (uint32_t)d.w; i++) {
			uint32_t v = d.bpp == 32 ? rd32(in, s + i * 4) : rd16(in, s + i * 2);
			unsigned r = channel(v, d.mask[0]);
			unsigned g = channel(v, d.mask[1]);
			unsigned b = channel(v, d.mask[2]);

			if (d.use_alpha) {
				unsigned a = channel(v, d.mask[3]);

				/* Blend over white.  Treat colour as straight alpha. */
				r = (r * a + 255 * (255 - a) + 127) / 255;
				g = (g * a + 255 * (255 - a) + 127) / 255;
				b = (b * a + 255 * (255 - a) + 127) / 255;
			}
			out[o + i * 3] = (uint8_t)b;
			out[o + i * 3 + 1] = (uint8_t)g;
			out[o + i * 3 + 2] = (uint8_t)r;
		}
		for (i = (uint32_t)d.w * 3; i < d.out_stride; i++) {
			out[o + i] = 0;             /* row padding */
		}
	}
	return 0;
}

uint32_t dib_packed_size(const uint8_t DIB_HUGE *dib, uint32_t cb)
{
	dibinfo_t d;

	if (parse(dib, cb, &d)) {
		return 0;
	}
	if (d.comp == BI_RLE8 || d.comp == BI_RLE4) {
		uint32_t img = rd32(dib, 20);

		return (img && d.bits_off + img <= cb) ? d.bits_off + img : cb;
	}
	return d.bits_off + d.src_stride * (uint32_t)d.h;
}
