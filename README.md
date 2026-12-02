# VBCLIP: VirtualBox shared clipboard for DOS and Windows 3.1 guests

**Copy and paste text between an MS-DOS virtual machine and the VirtualBox
host** -- in both directions, from plain DOS or a DOS box under Windows 3.1 /
Windows for Workgroups 3.11.  VirtualBox has no Guest Additions for DOS;
VBCLIP fills the clipboard part of that gap with one small `.EXE`: no Guest
Additions, network, drivers or TSR needed.

* Copy DOS command output or text files to the host clipboard: `dir | VBCLIP`
* Paste the host clipboard into DOS: `VBCLIP /P > FILE.TXT`
* Converts Unicode to and from DOS code pages (437, 850, 852, 866, ...)
* Handles big pastes (megabytes) through XMS in plain DOS
* Open source (GPL), built with Open Watcom

Tested with MS-DOS 6 and a WfW 3.11 DOS box on a VirtualBox 7.2 Linux host.
It should also work with FreeDOS, PC DOS, DR-DOS and Windows/macOS hosts,
but those are untested so far -- reports welcome.

## Usage

```
command | VBCLIP     copy the command's output to the host clipboard
VBCLIP < file        copy a text file to the host clipboard
VBCLIP /P            show what's on the host clipboard
VBCLIP /P > file     paste the host clipboard into a file
```

| Option | Meaning |
| --- | --- |
| `/P` | Paste: write the host clipboard to standard output |
| `/C:nnn` | Use code page *nnn* instead of the active one |
| `/Q` | Quiet: no status messages |
| `/?` | Help |

Exit codes (for `IF ERRORLEVEL` in batch files):

| Code | Meaning |
| --- | --- |
| 0 | Done |
| 1 | The host clipboard has no text (`/P`) |
| 2 | Error (message on screen) |

### Copying

The host doesn't take the text when you copy it: it asks the guest for it
at the moment something on the host pastes.  So after `dir | VBCLIP`,
VBCLIP stays and answers the host until you press a key (or something else
is copied on the host).  Paste on the host first, then press a key in DOS.

### Pasting

`VBCLIP /P` writes the text to standard output.  Redirect it to a file for
anything long: DOS draws text on screen one character at a time, so
scrolling megabytes past is slow (`COPY BIG.TXT CON` is just as slow).

## Requirements

* VirtualBox with **Devices > Shared Clipboard** set to *Bidirectional*
  (or the direction you want).
* A 386 or better guest (true of any VirtualBox VM).
* Works with or without EMM386; uses VDS to find physical addresses.
* For pastes bigger than a few hundred thousand characters: plain DOS with
  HIMEM.SYS (see *Big pastes*).

Tested on a VirtualBox 7.2.18 Linux (X11) host with MS-DOS 6 and a Windows
for Workgroups 3.11 DOS box.  On hosts that don't support the current
clipboard protocol it falls back to the older one (untested).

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
address, and is converted in chunks -- limited by free XMS, up to 64 MB.

That only works in plain DOS.  Windows, OS/2, NT, DESQview and task
switchers virtualize XMS, so the physical address can't be trusted there.
VBCLIP detects them and reports the paste as too big rather than risk the
host writing to the wrong memory.

## Known limits

* VirtualBox allows **one** shared-clipboard client per VM.  While VBCLIP
  is connected, another clipboard tool can't connect, and vice versa.
* If VBCLIP were killed while connected, the host would keep the connection
  open until the VM restarts.  VBCLIP catches Ctrl-C and Ctrl-Break to avoid
  this.
* Text only; images and files are not supported yet.
* Under Windows 3.x it works from a DOS box with explicit copy/paste
  commands.  A native Windows 3.x agent that keeps the Windows and host
  clipboards in sync automatically is planned.

## Building

Built with Open Watcom 2.0 (1.9 should also work):

```
wmake
```

`tools/gencp.py` regenerates `src/cptab.c` from Python's code page tables.
`tools/mkdist.sh` builds the release zip.

For shells that can't redirect standard error (DOSBox), build with
`-dVBCLIP_MSG_STDOUT` to send status messages to standard output.

## How it works

VBCLIP is the guest half of VirtualBox's Shared Clipboard service.  It talks
over HGCM straight to the VirtualBox guest device (VMMDev), the same channel
the official Guest Additions use.

| File | What it is |
| --- | --- |
| `src/vmmdev.h` | VMMDev / HGCM wire structures and constants |
| `src/vbox.c`   | Transport: find the PCI device, lock request slots, submit calls (sync and async) |
| `src/shcl.c`   | Shared Clipboard protocol: features, peek/get, read/write, cancel |
| `src/xlat.c`   | DOS memory blocks and code page conversion |
| `src/xms.c`    | XMS blocks for big pastes, and detecting where XMS can't be trusted |
| `src/vbclip.c` | The command-line tool |

The transport and protocol layers barely depend on DOS, so a Windows 3.x
clipboard agent can reuse them.

## Author

Leif Burrow ([kc8rwr](https://github.com/kc8rwr)) designed, directed and
tested VBCLIP.  The code was written with Claude, Anthropic's AI assistant.

## Credits and references

* **Javier S. Pedro's [VBADOS](https://git.javispedro.com/cgit/vbados.git/about/)**
  (VBMOUSE, VBSF): the way VBCLIP reaches VirtualBox from DOS -- finding the
  VMMDev on the PCI bus, locking request buffers through VDS and sending
  their physical address to the device, then making HGCM calls with
  linear-address buffers -- follows VBADOS's approach.  Thanks, Javier.
* **[VirtualBox](https://www.virtualbox.org/) source code** (Oracle): the
  Shared Clipboard protocol (`VBoxClipboardSvc.h`, the host service and the
  X11 backend), VMMDev request layouts (`VMMDev.h`) and status codes.
  VBCLIP has its own definitions written from these; no VirtualBox code is
  included.
* **Code page tables** are generated from Python's codec tables, which come
  from the Unicode Consortium's mapping files.
* **DOS interfaces**: the XMS specification (HIMEM.SYS), the Virtual DMA
  Services (VDS) specification, Microsoft's documentation of the INT 2Fh
  Windows interfaces, and Ralf Brown's Interrupt List for detecting
  Windows, OS/2, NTVDM and DESQview.
* Built with **[Open Watcom](https://github.com/open-watcom/open-watcom-v2)**.

## License

GPL-2.0-or-later (see `COPYING`), the same as VBADOS, so code can move
between the two projects.
