; BOXPASTE - interrupt entry stubs for the resident part
; Copyright (C) 2026 Leif Burrow
; SPDX-License-Identifier: GPL-2.0-or-later
;
; The resident code and data share one group (RES_GROUP) that starts with
; RES_TEXT, so DS can simply be set from CS.  Unlike Watcom's __interrupt
; prologue, which loads DS from a load-time fixup, this keeps working after
; the installer copies the resident part into upper memory.

.386

RES_TEXT segment word public use16 'RES_CODE'
RES_TEXT ends
RES_GROUP group RES_TEXT

RES_TEXT segment
	assume cs:RES_TEXT

	extrn tsr_tick_     : near
	extrn tsr_kbd_pre_  : near
	extrn tsr_kbd_post_ : near

	public _tsr_old08, _tsr_old09
	public tsr_int08_, tsr_int09_

_tsr_old08	dd 0
_tsr_old09	dd 0
kbd_hit		db 0

; Timer: let the BIOS tick (and send EOI) first, then do our work.
tsr_int08_ proc far
	pushf
	call	dword ptr cs:_tsr_old08
	push	ax
	push	bx
	push	cx
	push	dx
	push	si
	push	di
	push	bp
	push	ds
	push	es
	push	cs
	pop	ds
	cld
	call	tsr_tick_
	pop	es
	pop	ds
	pop	bp
	pop	di
	pop	si
	pop	dx
	pop	cx
	pop	bx
	pop	ax
	iret
tsr_int08_ endp

; Keyboard: note whether this is the hotkey before the BIOS handles the
; key, then let the BIOS run, then (if it was) take the key back out.
tsr_int09_ proc far
	push	ax
	push	bx
	push	cx
	push	dx
	push	si
	push	di
	push	bp
	push	ds
	push	es
	push	cs
	pop	ds
	cld
	call	tsr_kbd_pre_
	mov	cs:kbd_hit, al
	pushf
	call	dword ptr cs:_tsr_old09
	push	cs
	pop	ds
	cld
	mov	al, cs:kbd_hit
	xor	ah, ah
	call	tsr_kbd_post_
	pop	es
	pop	ds
	pop	bp
	pop	di
	pop	si
	pop	dx
	pop	cx
	pop	bx
	pop	ax
	iret
tsr_int09_ endp

RES_TEXT ends
	end
