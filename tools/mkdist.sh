#!/bin/sh
# Builds boxclipNN.zip: the programs, INSTALL.EXE, DOS docs (CR LF) and the
# source in SRC/.
# Run from the top of the repository after "wmake".
#
# Copyright (C) 2026 Leif Burrow
# SPDX-License-Identifier: GPL-2.0-or-later

set -e

ver=$(sed -n 's/^#define BOXCLIP_VERSION "\(.*\)"/\1/p' src/boxclip.c)
name="boxclip$(echo "$ver" | tr -d .)"
out="$PWD/$name.zip"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

[ -f boxclip.exe ] && [ -f boxclipw.exe ] && [ -f boxpaste.exe ] && [ -f install.exe ] || { echo "build first (wmake)" >&2; exit 1; }

mkdir -p "$tmp/SRC"
cp boxclip.exe "$tmp/BOXCLIP.EXE"
cp boxclipw.exe "$tmp/BOXCLIPW.EXE"
cp boxpaste.exe "$tmp/BOXPASTE.EXE"
for f in doc/BOXCLIP.TXT doc/FILE_ID.DIZ COPYING; do
	base=$(basename "$f")
	case "$base" in COPYING) base=COPYING.TXT ;; esac
	sed 's/$/\r/' "$f" > "$tmp/$base"
done
# INSTALL.EXE carries everything, so it is all a user needs.
python3 tools/mkinst.py install.exe "$tmp/INSTALL.EXE" \
	BOXCLIP.EXE=boxclip.exe BOXCLIPW.EXE=boxclipw.exe BOXPASTE.EXE=boxpaste.exe \
	BOXCLIP.TXT=doc/BOXCLIP.TXT COPYING.TXT=COPYING >/dev/null
git archive --format=tar HEAD | tar -x -C "$tmp/SRC"

rm -f "$out"
(cd "$tmp" && zip -qr -X "$out" .)
echo "$out"
