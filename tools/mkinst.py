#!/usr/bin/env python3
# Builds the release INSTALL.EXE: the installer program with the files it
# installs appended (format described at the top of src/install.c).
#   python3 tools/mkinst.py install.exe OUT.EXE NAME=path [NAME=path...]
# A name ending in .TXT gets DOS line endings.
#
# Copyright (C) 2026 Leif Burrow
# SPDX-License-Identifier: GPL-2.0-or-later

import struct
import sys

stub, out, items = sys.argv[1], sys.argv[2], sys.argv[3:]
prog = open(stub, "rb").read()
if prog[-16:-8] == b"BOXPAK1\0":
	sys.exit("%s already carries files" % stub)
data = bytearray(prog)
start = len(data)
for item in items:
	name, path = item.split("=", 1)
	if len(name) > 12:
		sys.exit("%s: not a DOS 8.3 name" % name)
	body = open(path, "rb").read()
	if name.upper().endswith(".TXT"):
		body = body.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
	data += name.upper().encode("ascii").ljust(13, b"\0")
	data += struct.pack("<I", len(body)) + body
data += b"BOXPAK1\0" + struct.pack("<II", len(items), start)
open(out, "wb").write(data)
print("%s: %d bytes, %d files" % (out, len(data), len(items)))
