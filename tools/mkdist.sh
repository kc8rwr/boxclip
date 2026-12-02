#!/bin/sh
# Builds vbclipNN.zip: the programs, INSTALL.EXE, DOS docs (CR LF) and the
# source in SRC/.
# Run from the top of the repository after "wmake".
#
# Copyright (C) 2026 Leif Burrow
# SPDX-License-Identifier: GPL-2.0-or-later

set -e

ver=$(sed -n 's/^#define VBCLIP_VERSION "\(.*\)"/\1/p' src/vbclip.c)
name="vbclip$(echo "$ver" | tr -d .)"
out="$PWD/$name.zip"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

[ -f vbclip.exe ] && [ -f vbclipw.exe ] && [ -f vbpaste.exe ] && [ -f install.exe ] || { echo "build first (wmake)" >&2; exit 1; }

mkdir -p "$tmp/SRC"
cp vbclip.exe "$tmp/VBCLIP.EXE"
cp vbclipw.exe "$tmp/VBCLIPW.EXE"
cp vbpaste.exe "$tmp/VBPASTE.EXE"
cp install.exe "$tmp/INSTALL.EXE"
for f in doc/VBCLIP.TXT doc/FILE_ID.DIZ COPYING; do
	base=$(basename "$f")
	case "$base" in COPYING) base=COPYING.TXT ;; esac
	sed 's/$/\r/' "$f" > "$tmp/$base"
done
git archive --format=tar HEAD | tar -x -C "$tmp/SRC"

rm -f "$out"
(cd "$tmp" && zip -qr -X "$out" .)
echo "$out"
