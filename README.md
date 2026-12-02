# VBCLIP

Copy and paste text between MS-DOS (or a Windows 3.x DOS box) and the
VirtualBox host clipboard.

```
dir | VBCLIP          copy command output to the host clipboard
VBCLIP < NOTES.TXT    copy a text file to the host clipboard
VBCLIP /P             show what's on the host clipboard
VBCLIP /P > FILE.TXT  paste the host clipboard into a file
```

Options: `/C:nnn` to force a code page, `/Q` for no status messages.

VBCLIP is the guest half of VirtualBox's Shared Clipboard service, spoken
over HGCM directly to the VMMDev device -- the same channel the official
Guest Additions use, and the same approach [VBADOS](https://git.javispedro.com/cgit/vbados.git/about/)
takes for shared folders.  No Guest Additions, network or TSR needed.

## Requirements

* VirtualBox with **Devices > Shared Clipboard** set to *Bidirectional*
  (or the direction you want).  Developed against VirtualBox 7.2 host code;
  falls back to the older clipboard protocol on hosts that don't understand
  the feature report.
* A 386 or better guest (true of any VirtualBox VM).
* Works with or without EMM386/QEMM; uses VDS to find physical addresses.

## How copying works

The host doesn't take a copy of the text when you copy it: it asks the
guest for it at the moment something on the host pastes.  So after
`dir | VBCLIP`, VBCLIP waits, answering the host's requests, until you press
a key (or until something else is copied on the host).  Paste on the host
first, then press a key in DOS.

## Text conversion

Host text is Unicode.  VBCLIP converts to and from the active DOS code page
(437, 737, 775, 850, 852, 855, 857, 858, 860, 861, 862, 863, 865, 866, 869),
turns Unix line endings into CR LF on paste, and maps common typographic
characters (curly quotes, dashes, non-breaking spaces) to plain ASCII.
Characters with no equivalent become `?`.

## Big pastes

The host hands over its whole clipboard at once, as UTF-16 (two bytes per
character), so a paste needs twice its length in free memory.  Up to a few
hundred thousand characters fit in conventional memory.  Anything bigger
goes into an XMS block (HIMEM.SYS) that the host writes to by physical
address, then gets converted in chunks -- limited by free XMS (up to 64 MB).

That only works in plain DOS.  Windows, OS/2, NT and DESQview virtualize XMS,
so the physical address isn't trustworthy there; VBCLIP detects them and
reports the paste as too big instead.

## Known limits

* VirtualBox allows **one** shared-clipboard client per VM.  While VBCLIP
  is waiting, another clipboard tool (such as a future Windows 3.x agent)
  can't connect, and vice versa.
* If VBCLIP were killed while connected (it catches Ctrl-C and Ctrl-Break to
  avoid this), the host would keep the connection open until the VM
  restarts.
* Text only for now; images (bitmaps) and files are planned.

## Building

Open Watcom 1.9 or 2.0:

```
wmake
```

`tools/gencp.py` regenerates `src/cptab.c` from Python's code page tables.

## Layout

| File | What it is |
| --- | --- |
| `src/vmmdev.h` | VMMDev / HGCM wire structures and constants |
| `src/vbox.c`   | Transport: find the PCI device, lock request slots, submit calls (sync and async) |
| `src/shcl.c`   | Shared Clipboard protocol: features, peek/get, read/write, cancel |
| `src/xlat.c`   | DOS memory blocks and code page conversion |
| `src/xms.c`    | XMS blocks for big pastes, and detecting where XMS can't be trusted |
| `src/vbclip.c` | The command-line tool |

The transport and protocol layers don't depend on DOS specifics beyond the
request-slot memory, so a Windows 3.x agent can reuse them.

## License

GPL-2.0-or-later (see `COPYING`), matching VBADOS so code can move between
the two projects.
