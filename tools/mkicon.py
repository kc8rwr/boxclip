#!/usr/bin/env python3
# Draws BOXCLIPW's 32x32, 16-colour icon (a clipboard with a blue box) and
# writes it as a Windows 3.x .ICO.  Run from the repository top:
#   python3 tools/mkicon.py src/boxclipw.ico
# SPDX-License-Identifier: GPL-2.0-or-later
import struct, sys

PAL = [(0,0,0),(128,0,0),(0,128,0),(128,128,0),(0,0,128),(128,0,128),(0,128,128),(192,192,192),
       (128,128,128),(255,0,0),(0,255,0),(255,255,0),(0,0,255),(255,0,255),(0,255,255),(255,255,255)]
T = None                                            # transparent
BLACK, BROWN, GREY, SILVER, WHITE, NAVY, BLUE, CYAN = 0, 3, 8, 7, 15, 4, 12, 14

img = [[T] * 32 for _ in range(32)]

def rect(x0, y0, x1, y1, c):
	for y in range(y0, y1 + 1):
		for x in range(x0, x1 + 1):
			img[y][x] = c

def frame(x0, y0, x1, y1, c):
	for x in range(x0, x1 + 1):
		img[y0][x] = img[y1][x] = c
	for y in range(y0, y1 + 1):
		img[y][x0] = img[y][x1] = c

# Board, paper, writing.
rect(4, 3, 25, 30, BROWN); frame(4, 3, 25, 30, BLACK)
rect(7, 7, 22, 27, WHITE); frame(7, 7, 22, 27, GREY)
for y in (11, 14, 17, 20):
	rect(9, y, 20, y, GREY)
rect(9, 23, 14, 23, GREY)
# Clip.
rect(10, 1, 19, 6, SILVER); frame(10, 1, 19, 6, BLACK)
rect(13, 0, 16, 1, SILVER); frame(13, 0, 16, 2, BLACK)
rect(12, 4, 17, 4, GREY)
# Blue box (VirtualBox), bottom right, overlapping the board.
rect(18, 21, 27, 30, BLUE); frame(18, 21, 27, 30, BLACK)
for k in range(1, 4):
	rect(18 + k, 21 - k, 27 + k, 21 - k, CYAN)           # top face
	rect(27 + k, 21 - k, 27 + k, 30 - k, NAVY)           # side face
	for x, y in ((18 + k, 21 - k), (27 + k, 21 - k), (27 + k, 30 - k)):
		img[y][x] = BLACK                                # edges
rect(21, 18, 30, 18, BLACK)
rect(30, 18, 30, 27, BLACK)

# --- .ICO: one 32x32 4bpp image (BITMAPINFOHEADER height doubled). ---
xor = bytearray()
andm = bytearray()
for y in range(31, -1, -1):                         # bottom-up rows
	row = img[y]
	for x in range(0, 32, 2):
		a = row[x] if row[x] is not None else 0
		b = row[x + 1] if row[x + 1] is not None else 0
		xor.append(a << 4 | b)
	bits = 0
	for x in range(32):
		bits = bits << 1 | (1 if row[x] is None else 0)
	andm += struct.pack(">I", bits)
pal = b"".join(struct.pack("BBBB", b, g, r, 0) for r, g, b in PAL)
bih = struct.pack("<IiiHHIIiiII", 40, 32, 64, 1, 4, 0, len(xor) + len(andm), 0, 0, 16, 0)
data = bih + pal + bytes(xor) + bytes(andm)
ico = struct.pack("<HHH", 0, 1, 1) + struct.pack("<BBBBHHII", 32, 32, 16, 0, 1, 4, len(data), 22) + data
open(sys.argv[1], "wb").write(ico)

for row in img:                                     # preview
	print("".join("." if c is None else "0123456789ABCDEF"[c] for c in row))
