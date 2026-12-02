# VBCLIP - Open Watcom wmake file
# Copyright (C) 2026 Leif Burrow
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build with:  wmake
# Works with Open Watcom 1.9 and 2.0, hosted on DOS, Windows or Linux.

CC = wcc
LD = wlink

# 16-bit DOS, small model, 386 instructions (VirtualBox needs a 386+ guest
# anyway, and the VMMDev request port takes a 32-bit OUT).
# DOS headers named explicitly: owsetenv.sh points INCLUDE at the Linux
# headers (lh), which breaks a DOS build.
CFLAGS = -bt=dos -ms -3 -os -s -zq -wx -we -fpi87 -i=src -i=$(%WATCOM)/h

OBJS = vbclip.obj shcl.obj vbox.obj xlat.obj xms.obj cptab.obj

.c: src

vbclip.exe: $(OBJS)
	$(LD) op quiet system dos name $@ file { $(OBJS) }

.c.obj: .AUTODEPEND
	$(CC) $(CFLAGS) -fo=$@ $<

clean: .SYMBOLIC
	rm -f *.obj vbclip.exe *.err
