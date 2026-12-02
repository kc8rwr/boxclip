#!/usr/bin/env python3
# Tests src/dib.c through tests/dibconv: builds bitmaps of many kinds, runs
# them through the converter, and checks the result with Pillow.
#   python3 tests/test_dib.py   (from the repository top; needs gcc, Pillow,
#                                and ImageMagick's "convert" for some cases)
# Copyright (C) 2026 Leif Burrow
# SPDX-License-Identifier: GPL-2.0-or-later

import io, os, struct, subprocess, sys, tempfile, shutil
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
tmp = tempfile.mkdtemp()
exe = os.path.join(tmp, "dibconv")
subprocess.check_call(["gcc", "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(TOP, "src"),
                       "-o", exe, os.path.join(HERE, "dibconv.c"), os.path.join(TOP, "src", "dib.c")])

failures = 0

def run(dib):
	i = os.path.join(tmp, "in.dib"); o = os.path.join(tmp, "out.dib")
	open(i, "wb").write(dib)
	rc = subprocess.call([exe, i, o])
	return rc, (open(o, "rb").read() if rc == 0 else None)

def to_image(dib):
	"""Wrap a normalized DIB in a file header and load it."""
	hs, w, h, planes, bpp, comp = struct.unpack_from("<IiiHHI", dib, 0)
	ncol = struct.unpack_from("<I", dib, 32)[0]
	off = 14 + hs + ncol * 4
	return Image.open(io.BytesIO(b"BM" + struct.pack("<IHHI", 14 + len(dib), 0, 0, off) + dib))

def header(dib):
	return struct.unpack_from("<IiiHHI", dib, 0)

def check(name, cond, detail=""):
	global failures
	if cond:
		print("ok   ", name)
	else:
		failures += 1
		print("FAIL ", name, detail)

def classic(dib, name):
	hs, w, h, planes, bpp, comp = header(dib)
	check(name + ": classic header", hs == 40 and h > 0 and planes == 1 and bpp in (1, 4, 8, 24) and comp in (0, 1, 2),
	      (hs, w, h, planes, bpp, comp))

def over_white(rgba):
	r, g, b, a = rgba
	f = lambda c: (c * a + 255 * (255 - a) + 127) // 255
	return (f(r), f(g), f(b))

def strip(bmp):
	return bmp[14:]

# --- Real-world style bitmaps ------------------------------------------------

src = Image.new("RGBA", (37, 5))         # odd width exercises row padding
for x in range(37):
	for y in range(5):
		src.putpixel((x, y), ((x * 7) & 255, (y * 50) & 255, (x * y * 3) & 255, 255 if x % 5 else (x * 9) & 255))
src_rgb = src.convert("RGB")

# ImageMagick: 32-bit V5 header with alpha (what many Linux apps produce).
if shutil.which("convert"):
	p = os.path.join(tmp, "src.png"); src.save(p)
	for fmt in ("bmp4", "bmp3"):
		bmp = subprocess.check_output(["convert", p, "-define", "bmp:format=" + fmt, "BMP:-"])
		hs, _, _, _, bpp, comp = header(strip(bmp))
		print("      ImageMagick %s: header %d bytes, %d bpp, compression %d" % (fmt, hs, bpp, comp))
		rc, out = run(strip(bmp))
		check(fmt + " from ImageMagick accepted", rc == 0, rc)
		if out:
			classic(out, fmt)
			img = to_image(out).convert("RGB")
			want = Image.open(io.BytesIO(bmp)).convert("RGBA")
			alpha = want.mode == "RGBA" and any(px[3] != 255 for px in want.get_flattened_data())
			exp = [over_white(px) if alpha else px[:3] for px in want.get_flattened_data()]
			check(fmt + " pixels", list(img.get_flattened_data()) == exp)
else:
	print("skip  ImageMagick cases (no 'convert')")

# Pillow: 24-bit and 8-bit palette.
for mode in ("RGB", "P", "1", "L"):
	b = io.BytesIO(); (src_rgb.convert(mode) if mode != "RGB" else src_rgb).save(b, "BMP"); bmp = b.getvalue()
	rc, out = run(strip(bmp))
	check("Pillow %s accepted" % mode, rc == 0, rc)
	if out:
		classic(out, "Pillow " + mode)
		check("Pillow %s pixels" % mode,
		      list(to_image(out).convert("RGB").get_flattened_data()) == list(Image.open(io.BytesIO(bmp)).convert("RGB").get_flattened_data()))

# --- Hand-built edge cases -----------------------------------------------------

def dib40(w, h, bpp, comp, pixels_bytes, palette=b"", masks=b"", used=0):
	return struct.pack("<IiiHHIIiiII", 40, w, h, 1, bpp, comp, len(pixels_bytes), 0, 0, used, 0) + masks + palette + pixels_bytes

def rows(rowlist, bpp, w):
	stride = ((w * bpp + 31) // 32) * 4
	return b"".join(r + b"\0" * (stride - len(r)) for r in rowlist)

# 32 bpp BI_RGB, alpha byte all zero, top-down 2x2.
px = [[(255, 0, 0), (0, 255, 0)], [(0, 0, 255), (10, 20, 30)]]       # top row first
data = rows([b"".join(bytes((b, g, r, 0)) for r, g, b in row) for row in px], 32, 2)
rc, out = run(dib40(2, -2, 32, 0, data))
check("32bpp BI_RGB top-down", rc == 0)
if out:
	classic(out, "32bpp BI_RGB")
	img = to_image(out)
	check("32bpp BI_RGB alpha=0 treated opaque, rows flipped",
	      [img.getpixel((0, 0)), img.getpixel((1, 0)), img.getpixel((0, 1)), img.getpixel((1, 1))]
	      == [(255, 0, 0), (0, 255, 0), (0, 0, 255), (10, 20, 30)])

# 16 bpp 5-6-5 BITFIELDS (masks after a 40-byte header), bottom-up 3x1.
def p565(r, g, b): return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
data = rows([b"".join(struct.pack("<H", p565(*c)) for c in [(255, 255, 255), (255, 0, 0), (0, 252, 0)])], 16, 3)
rc, out = run(dib40(3, 1, 16, 3, data, masks=struct.pack("<III", 0xF800, 0x07E0, 0x001F)))
check("16bpp 565 bitfields", rc == 0)
if out:
	img = to_image(out)
	check("16bpp 565 pixels", list(img.get_flattened_data()) == [(255, 255, 255), (255, 0, 0), (0, 255, 0)], list(img.get_flattened_data()))

# 16 bpp BI_RGB defaults to 5-5-5.
data = rows([struct.pack("<H", 0x7C00) + struct.pack("<H", 0x001F)], 16, 2)
rc, out = run(dib40(2, 1, 16, 0, data))
check("16bpp 555 default", rc == 0 and list(to_image(out).get_flattened_data()) == [(255, 0, 0), (0, 0, 255)])

# 8 bpp, 2-colour palette, top-down: rows must flip, palette kept.
pal = bytes((0, 0, 255, 0, 255, 0, 0, 0))                          # red, blue (BGRx)
data = rows([bytes((0, 1)), bytes((1, 0))], 8, 2)
rc, out = run(dib40(2, -2, 8, 0, data, palette=pal, used=2))
check("8bpp top-down palette", rc == 0)
if out:
	classic(out, "8bpp")
	img = to_image(out).convert("RGB")
	check("8bpp rows flipped", [img.getpixel((0, 0)), img.getpixel((1, 0))] == [(255, 0, 0), (0, 0, 255)])

# OS/2 core header, 1 bpp.
core = struct.pack("<IHHHH", 12, 8, 1, 1, 1) + bytes((0, 0, 0, 255, 255, 255)) + rows([bytes((0b10100000,))], 1, 8)
rc, out = run(core)
check("core header 1bpp", rc == 0)
if out:
	classic(out, "core")
	img = to_image(out).convert("RGB")
	check("core header pixels", [img.getpixel((x, 0)) for x in range(4)] == [(255,)*3, (0,)*3, (255,)*3, (0,)*3])

# Garbage must be rejected, not crash.
for name, junk in [("empty", b""), ("short", b"\x28\0\0\0" + b"\0" * 10),
                   ("truncated bits", dib40(100, 100, 24, 0, b"\0" * 10)),
                   ("zero width", dib40(0, 1, 24, 0, b"\0" * 4)),
                   ("bad bpp", dib40(1, 1, 7, 0, b"\0" * 4)),
                   ("huge dims", dib40(100000, 1, 24, 0, b"\0" * 4))]:
	rc, out = run(junk)
	check("rejects " + name, rc == 1, rc)

shutil.rmtree(tmp)
print("\n%s" % ("all passed" if not failures else "%d FAILED" % failures))
sys.exit(1 if failures else 0)
