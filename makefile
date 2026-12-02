# VBCLIP - Open Watcom wmake file
# Copyright (C) 2026 Leif Burrow
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build with:  wmake          (both programs)
#              wmake vbclip.exe / wmake vbclipw.exe
# Built with Open Watcom 2.0, hosted on Linux; DOS/Windows hosts should work.

CC = wcc
LD = wlink

# Both targets: 16-bit, small model, 386 instructions (VirtualBox needs a
# 386+ guest anyway, and the VMMDev request port takes a 32-bit OUT).
# Header paths are named explicitly: owsetenv.sh points INCLUDE at the
# Linux headers (lh), which breaks these builds.
COMMON  = -ms -3 -os -s -zq -wx -we -i=src

# VBCLIP.EXE: DOS command-line tool.
DOSFLAGS = -bt=dos -fpi87 $(COMMON) -i=$(%WATCOM)/h

# VBCLIPW.EXE: Windows 3.x clipboard agent.
WINFLAGS = -bt=windows -zW -dVBCLIP_WIN $(COMMON) -i=$(%WATCOM)/h -i=$(%WATCOM)/h/win

DOSOBJS = vbclip.obj shcl.obj vbox.obj plat_dos.obj xlat.obj dosmem.obj xms.obj winclip.obj cptab.obj
WINOBJS = vbclipw.wob shcl.wob vbox.wob plat_w16.wob xlat.wob dib.wob cptab.wob

.EXTENSIONS:
.EXTENSIONS: .exe .obj .wob .c .h

.c: src

all: vbclip.exe vbclipw.exe .SYMBOLIC

vbclip.exe: $(DOSOBJS)
	$(LD) op quiet system dos name $@ file { $(DOSOBJS) }

vbclipw.exe: $(WINOBJS)
	$(LD) op quiet system windows name $@ op stack=8k op heapsize=4k file { $(WINOBJS) }

.c.obj: .AUTODEPEND
	$(CC) $(DOSFLAGS) -fo=$@ $<

.c.wob: .AUTODEPEND
	$(CC) $(WINFLAGS) -fo=$@ $<

clean: .SYMBOLIC
	rm -f *.obj *.wob vbclip.exe vbclipw.exe *.err
