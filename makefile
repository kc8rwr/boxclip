# BOXCLIP - Open Watcom wmake file
# Copyright (C) 2026 Leif Burrow
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build with:  wmake          (all programs, and INSTALL.EXE carrying them)
#              wmake boxclip.exe / boxclipw.exe / boxpaste.exe
#              wmake floppy   (boxclip.img, a 1.44 MB floppy image; needs mtools)
# Built with Open Watcom 2.0, hosted on Linux; DOS/Windows hosts should work.

CC = wcc
LD = wlink

# Both targets: 16-bit, 386 instructions (VirtualBox needs a 386+ guest
# anyway, and the VMMDev request port takes a 32-bit OUT).  The DOS
# programs use the small model; BOXCLIPW the medium one (its code is over
# 64 KB, its data isn't).
# Header paths are named explicitly: owsetenv.sh points INCLUDE at the
# Linux headers (lh), which breaks these builds.
COMMON  = -3 -os -s -zq -wx -we -i=src

# BOXCLIP.EXE: DOS command-line tool.
DOSFLAGS = -bt=dos -fpi87 -ms $(COMMON) -i=$(%WATCOM)/h

# BOXPASTE.EXE's resident part: its own segments, no runtime calls, ss != ds.
# Resident-part flags (own RES_ segments, ss != ds, no stack checks) as in
# Javier S. Pedro's VBADOS makefile.
TSRFLAGS = $(DOSFLAGS) -zu -s -g=RES_GROUP -nd=RES -nt=RES_TEXT -nc=RES_CODE

# BOXCLIPW.EXE: Windows 3.x clipboard agent.
WINFLAGS = -bt=windows -zW -dBOXCLIP_WIN -mm $(COMMON) -i=$(%WATCOM)/h -i=$(%WATCOM)/h/win

DOSOBJS = translit.obj boxclip.obj vbfiles.obj shcltx.obj shcl.obj vbox.obj plat_dos.obj xlat.obj dosmem.obj xms.obj winclip.obj cptab.obj
PASTEOBJS = tsrstub.obj pastetsr.obj translit.tob boxpaste.obj vbox.obj plat_dos.obj xlat.obj dosmem.obj cptab.obj
WINOBJS = translit.wob boxclipw.wob vbfiles.wob shcltx.wob shcl.wob vbox.wob plat_w16.wob xlat.wob dib.wob rtf.wob cptab.wob

.EXTENSIONS:
.EXTENSIONS: .exe .obj .wob .tob .c .h .asm

.c: src

all: boxclip.exe boxclipw.exe boxpaste.exe install.exe .SYMBOLIC

boxclip.exe: $(DOSOBJS)
	$(LD) op quiet system dos name $@ file { $(DOSOBJS) }

boxpaste.obj: src/boxpaste.c src/pastetsr.h src/vbox.h src/vmmdev.h
	$(CC) $(DOSFLAGS) -fo=$@ src/boxpaste.c

# Large model: WIN.INI and AUTOEXEC.BAT are edited in far memory.
INSTFLAGS = -bt=dos -fpi87 -ml -3 -os -s -zq -wx -we -i=src -i=$(%WATCOM)/h

install.obj: src/install.c src/tui.h
	$(CC) $(INSTFLAGS) -fo=$@ src/install.c

# The installer's full-screen dialogs (MS-DOS Edit style).
tui.obj: src/tui.c src/tui.h
	$(CC) $(INSTFLAGS) -fo=$@ src/tui.c

inststub.exe: install.obj tui.obj
	$(LD) op quiet system dos op stack=8k name $@ file { install.obj tui.obj }

# The complete INSTALL.EXE: the installer with the programs and docs
# appended by mkinst, a tool built for the machine doing the build (the
# way VBADOS attaches its message catalogs).
INSTFILES = boxclip.exe boxclipw.exe boxpaste.exe doc/BOXCLIP.TXT COPYING

install.exe: inststub.exe mkinst.exe $(INSTFILES)
	$(RUN_HOST)mkinst.exe inststub.exe $@ BOXCLIP.EXE=boxclip.exe &
		BOXCLIPW.EXE=boxclipw.exe BOXPASTE.EXE=boxpaste.exe &
		BOXCLIP.TXT=doc/BOXCLIP.TXT COPYING.TXT=COPYING

!ifdef __UNIX__
HOST_INC = $(%WATCOM)/lh
RUN_HOST = ./
!else
HOST_INC = $(%WATCOM)/h;$(%WATCOM)/h/nt
RUN_HOST =
!endif

mkinst.exe: tools/mkinst.c
	wcl386 -zq -os -i=$(HOST_INC) -fe=$@ tools/mkinst.c

boxpaste.exe: boxpaste.lnk $(PASTEOBJS)
	$(LD) op quiet @boxpaste.lnk name $@ file { $(PASTEOBJS) }

tsrstub.obj: src/tsrstub.asm
	wasm -q -fo=$@ src/tsrstub.asm

pastetsr.obj: src/pastetsr.c src/pastetsr.h src/vbox.h src/vmmdev.h src/translit.h
	$(CC) $(TSRFLAGS) -fo=$@ src/pastetsr.c

# The resident part's own copy of the look-alike tables.
translit.tob: src/translit.c src/translit.h
	$(CC) $(TSRFLAGS) -dIN_TSR -fo=$@ src/translit.c

boxclipw.res: src/boxclipw.rc src/boxclipw.h src/boxclipw.ico src/boxhelp.txt
	wrc -q -r -bt=windows -i=src -i=$(%WATCOM)/h/win -fo=$@ src/boxclipw.rc

boxclipw.exe: $(WINOBJS) boxclipw.res
	$(LD) op quiet system windows name $@ op stack=8k op heapsize=4k op resource=boxclipw.res library commdlg, shell file { $(WINOBJS) }

.c.obj: .AUTODEPEND
	$(CC) $(DOSFLAGS) -fo=$@ $<

.c.wob: .AUTODEPEND
	$(CC) $(WINFLAGS) -fo=$@ $<

# A 1.44 MB floppy image with the installer and the docs, ready to attach to
# a VM (the way VBADOS makes VBADOS.FLP).  -t gives the text files DOS line
# endings.
floppy: boxclip.img .SYMBOLIC

boxclip.img: install.exe doc/BOXCLIP.TXT doc/FILE_ID.DIZ COPYING
	rm -f $@
	mformat -C -f 1440 -v BOXCLIP -i $@ ::
	mcopy -i $@ install.exe ::INSTALL.EXE
	mcopy -i $@ -t doc/BOXCLIP.TXT ::BOXCLIP.TXT
	mcopy -i $@ -t doc/FILE_ID.DIZ ::FILE_ID.DIZ
	mcopy -i $@ -t COPYING ::COPYING.TXT

clean: .SYMBOLIC
	rm -f *.obj *.wob *.tob *.res boxclip.exe boxclipw.exe boxpaste.exe &
		install.exe inststub.exe mkinst.exe boxclip.img *.err *.map *.lk1 *.o
