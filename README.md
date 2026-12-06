# BOXCLIP: VirtualBox shared clipboard for DOS and Windows 3.1 guests

**Copy and paste text, formatted text, pictures and files between a DOS
or Windows 3.1 virtual machine and the VirtualBox host**, in both
directions.  VirtualBox has no Guest Additions for DOS or Windows 3.x;
BOXCLIP fills the clipboard part of that gap.  No Guest Additions or
network needed.

**Download:** [install.exe](https://github.com/kc8rwr/boxclip/releases/latest/download/install.exe)
from the [latest release](https://github.com/kc8rwr/boxclip/releases/latest)
is all you need -- copy it into the VM and run it from DOS (see
*Installing*).  Or attach the
[boxclip.img](https://github.com/kc8rwr/boxclip/releases/latest/download/boxclip.img)
floppy image to the VM and run `A:\INSTALL`.  No need to build anything.

* **BOXCLIP.EXE** for MS-DOS: `dir | BOXCLIP` copies to the host clipboard,
  `BOXCLIP /P > FILE.TXT` pastes from it, `BOXCLIP /F` copies files both ways
* **BOXPASTE.EXE** for MS-DOS: press Ctrl+Alt+V in any DOS program (EDIT,
  WordPerfect, a terminal...) and the host clipboard is typed in
* **BOXCLIPW.EXE** for Windows 3.1 / Windows for Workgroups 3.11: shares the
  clipboard automatically -- text, formatted text (RTF for WordPerfect and
  Word, HTML on the host) and images (screenshots, Paintbrush pictures) --
  copy in Windows, paste on the host, and back.  Files too: drop them on
  its icon to copy them to the host, or paste the host's files into a folder
* Converts Unicode to and from DOS and Windows code pages (437, 850, 1252, ...),
  with ASCII look-alikes for everything else -- even emoji become emoticons
* Handles big pastes (megabytes) through XMS in plain DOS
* Open source (GPL), built with Open Watcom

Tested with MS-DOS 6 and Windows for Workgroups 3.11 (386 enhanced mode)
on a VirtualBox 7.2.18 Linux host: text with Notepad, pictures with
Paintbrush, Write and Internet Explorer to and from GIMP and Firefox,
BOXPASTE with EDIT.  It should also work with FreeDOS, PC DOS,
DR-DOS, Windows 3.1 and Windows/macOS hosts (file transfers: Windows hosts
only), but those are untested so far
-- reports welcome.

## Installing

Download `install.exe` from the
[latest release](https://github.com/kc8rwr/boxclip/releases/latest).  It
carries all the programs and docs, so it is the only file you need to get
into the VM.  The easiest way in is the release's `boxclip.img`, a 1.44 MB
floppy image holding the installer and the docs: in the VM window choose
Devices > Floppy Drives > Choose a disk file (the VM needs a floppy
controller, which VirtualBox's DOS and Windows 3.1 templates have).  Run
it from plain DOS -- not from Windows:

```
A:\>INSTALL
```

Setup is a full-screen program in the style of MS-DOS Edit and QBasic
(keyboard or mouse).  It looks for an existing copy of BOXCLIP -- through
`WIN.INI`, `AUTOEXEC.BAT`, the `PATH` and `C:\BOXCLIP` -- and, if it finds
one, offers to **reinstall or upgrade it in the same folder**, **move it**
to a different folder, or **uninstall** it.  One screen then sets:

* the install folder (default `C:\BOXCLIP`),
* the Windows folder (found on the `PATH` or in `\WINDOWS`; leave it empty
  to leave Windows alone),
* BOXCLIPW's files folder, where pasted host files go by default
  (`C:\CLIPBRD`; created if missing),
* whether to add the install folder to the `PATH` in `AUTOEXEC.BAT`, load
  BOXPASTE from `AUTOEXEC.BAT`, and start BOXCLIPW with Windows (`load=` in
  `WIN.INI`), and
* on a reinstall, whether to **keep your BOXCLIP settings** (the `[BOXCLIP]`
  section of `WIN.INI` and BOXPASTE's switches) or **reset them to the
  defaults**.

On a reinstall the checkboxes start out as the existing copy has them, and
unticking one takes that line out.  Lines go in before the line that
starts Windows, an earlier install's lines are updated instead of
duplicated, and the first time a file is changed the original is kept as
`AUTOEXEC.BXK` / `WIN.BXK`.  Restart afterwards.

For scripts, `INSTALL /Y` installs without questions in plain text
(reinstalling where it finds BOXCLIP, keeping its settings; add `/R` to
reset them), `/D:C:\TOOLS\BOXCLIP` picks the folder, `/F:D:\XFER` the files
folder, and `INSTALL /Y /U` uninstalls.

The release also has the programs as separate files.  Installing by hand
is just as easy: copy the `.EXE` files somewhere, add
`BOXPASTE` to `AUTOEXEC.BAT` and `BOXCLIPW.EXE` to `load=` in `WIN.INI` if you
want them.

## Usage

```
command | BOXCLIP     copy the command's output to the host clipboard
BOXCLIP < file        copy a text file to the host clipboard
BOXCLIP /P            show what's on the host clipboard
BOXCLIP /P > file     paste the host clipboard into a file
BOXCLIP /F            save files copied on the host into this directory
BOXCLIP /F /L         list the files copied on the host
BOXCLIP /F *.TXT      put DOS files (or folders) on the host clipboard
```

| Option | Meaning |
| --- | --- |
| `/P` | Paste: write the host clipboard to standard output |
| `/F` | Files: save the files and folders copied on the host here |
| `/L` | With `/F`: only list them |
| `/O` | With `/F`: replace files that already exist without asking (otherwise BOXCLIP asks: replace, skip, replace all, or cancel) |
| `/W` | Use the Windows clipboard instead of the host's (DOS box under Windows) |
| `/C:nnn` | Use code page *nnn* instead of the active one |
| `/X:mode` | Pasting: what to do with characters the code page lacks -- `CONVERT` (default), `STRIP` or `RAW` (see *Text conversion*) |
| `/Q` | Quiet: no status messages |
| `/?` | Help |

Exit codes (for `IF ERRORLEVEL` in batch files):

| Code | Meaning |
| --- | --- |
| 0 | Done |
| 1 | The host clipboard has no text (`/P`) or no files (`/F`) |
| 2 | Error (message on screen) |

### Copying

The host doesn't take the text when you copy it: it asks the guest for it
at the moment something on the host pastes.  So after `dir | BOXCLIP`,
BOXCLIP stays and answers the host until you press a key (or something else
is copied on the host).  Paste on the host first, then press a key in DOS.

### Pasting

`BOXCLIP /P` writes the text to standard output.  Redirect it to a file for
anything long: DOS draws text on screen one character at a time, so
scrolling megabytes past is slow (`COPY BIG.TXT CON` is just as slow).

### Files from the host (experimental)

(For Windows 3.x, BOXCLIPW does the same from its icon: see *Windows 3.x:
BOXCLIPW*.)

Copy files or folders in the host's file manager, then run `BOXCLIP /F` in
DOS: they are saved into the current directory, folders included, with
the host's dates.  Long names get DOS 8.3 names (`Long File Name.txt`
becomes `LONGFI~1.TXT`).  If a file of the same name is already there,
BOXCLIP asks: **R**eplace, **S**kip, replace **A**ll, or **C**ancel
(`/O` replaces without asking).  `BOXCLIP /F /L` lists what would be
saved.

The other way, `BOXCLIP /F FILE1 FILE2 *.TXT DIR` offers DOS files and
folders on the host clipboard; paste them in the host's file manager, then
press a key in DOS.  On a Linux host VirtualBox hands them to the file
manager as links to a small web server of its own, so the file manager
must be able to fetch http:// links: Dolphin does (through KIO); Thunar,
Nautilus, Nemo and Caja do through gvfs with HTTP support.

**Which hosts:** VirtualBox supports clipboard file transfers on Windows
and Linux hosts only -- not on macOS hosts, where text, formatted text and
pictures still work.  The limits below are in VirtualBox's Linux (X11)
code; on a Windows host, copying several items at once should work and
pastes go straight to Explorer, but that is untested so far.

**Linux host limitations (VirtualBox's, not BOXCLIP's), as of VirtualBox
7.2.18 at the time of writing (December 2026); check whether a newer
VirtualBox has fixed them:**

* VirtualBox 7.2 sends only one copied item from the host to the guest; its
  manual documents Linux clipboard file transfers as "one file per
  transfer".  Copy a single file, or put several in a folder and copy the
  folder.  VirtualBox's development code already handles several items, so
  this should start working with a later VirtualBox release, with no change
  to BOXCLIP.
* Pasting DOS files into a gvfs file manager (Thunar, Nautilus, Nemo, Caja)
  stalls for about 30 seconds per paste with the progress bar at zero, then
  finishes all at once.  VirtualBox's transfer web server handles one
  connection at a time and gvfs leaves one idle; the data itself arrives in
  a fraction of a second.  Dolphin, or `curl -O` on the link from
  `xclip -o -selection clipboard -t text/uri-list`, has no stall.  Reported
  as [VirtualBox issue #1026](https://github.com/VirtualBox/virtualbox/issues/1026);
  check there for its current status.

This uses VirtualBox's shared clipboard file transfers (VirtualBox 7.1 or
later).  They are off by default; turn them on with the VM powered off:

```
VBoxManage modifyvm "VM name" --clipboard-file-transfers enabled
```

and in the VM window under Devices > Shared Clipboard > File Transfers.

## Paste into any DOS program: BOXPASTE

`BOXPASTE.EXE` is a small TSR (about 7 KB plus its paste buffer) that moves
itself into upper memory when there is room.  Load it, then press
**Ctrl+Alt+V** in any DOS program and the host clipboard is typed in as if
from the keyboard.  Press the hotkey again to stop a long paste.

```
BOXPASTE               load with Ctrl+Alt+V
BOXPASTE /K:ALT+F12    another hotkey: CTRL, ALT, SHIFT + letter, digit, F1-F12
BOXPASTE /B:16         paste buffer in KB (2-48, default 8 = about 4000 characters)
BOXPASTE /R:4          type more slowly, for programs that drop keys (1-15)
BOXPASTE /L            stay in conventional memory
BOXPASTE /X:STRIP      characters the code page lacks: CONVERT, STRIP or RAW
BOXPASTE /U            unload
```

Running `BOXPASTE /X:mode` again while it is loaded changes the loaded
copy's mode on the spot (see *Text conversion*).

When nothing can be typed, BOXPASTE beeps and shows the reason in white on
red at the top right of the screen for a few seconds -- no text on the host
clipboard, text too big for the buffer (`/B` makes it larger), no host
clipboard, or (in a Windows DOS box) a pointer to the window's Edit > Paste.
The message is there for setups where the PC speaker can't be heard, such
as a VM viewed through a remote desktop.  It appears in text mode only.

If the hotkey does nothing at all, something between your keyboard and the
VM may be taking it -- a browser, a remote-desktop client or the host's
window manager (Firefox uses F12; XFCE uses Alt+F12, for example).  Pick
another with `/K`.

It survives Windows: loaded before Windows starts, it is idle while Windows
runs and works again after you exit to DOS.

BOXPASTE is for plain DOS.  In a Windows DOS box, use the window's own
**Edit > Paste**, which types the Windows clipboard (kept in sync with the
host by BOXCLIPW); BOXPASTE beeps once there.  Programs that read the keyboard
hardware directly (some games) won't see pasted keys.

## Windows 3.x: BOXCLIPW

`BOXCLIPW.EXE` keeps the Windows clipboard and the host clipboard in sync,
the way Guest Additions do on newer Windows:

* Copy text in any Windows program, paste it on the host.
* Copy on the host, paste in any Windows program.  Nothing is fetched from
  the host until a program actually pastes.
* Pictures work both ways too: copy a screenshot on the host and paste it
  into Paintbrush or Write, or copy from Paintbrush and paste into GIMP or
  LibreOffice on the host.  Host images are converted to the bitmap forms
  Windows 3.1 understands (24-bit or palette, transparency blended over
  white).  On a Linux host the source program must offer BMP alongside PNG,
  which GTK and Qt programs normally do.  Going the other way, VirtualBox
  offers guest pictures to Linux programs as BMP only: GIMP and LibreOffice
  take that, Firefox doesn't (paste into GIMP first, or convert with
  `xclip -selection clipboard -t image/bmp -o | convert - png:- | xclip
  -selection clipboard -t image/png -i`).
* A picture that a Windows program copies only as a metafile (drawings,
  WordPerfect graphics) is drawn into a bitmap for the host.
* Very large pictures can exceed what Windows 3.1 programs handle:
  Paintbrush clips a paste to its canvas and runs out of memory with huge
  canvases, and Write refuses very big pictures.
* Formatted text works both ways with Windows word processors that use
  Rich Text Format on the clipboard (WordPerfect for Windows, Word for
  Windows, Ami Pro).  When the host offers HTML -- Firefox, LibreOffice,
  Thunderbird and most Linux programs do -- BOXCLIPW converts it to RTF, and
  RTF copied in Windows reaches the host as HTML.  What carries over: bold,
  italic, underline (single and double), strike-through,
  superscript/subscript, small caps and all caps, font names and sizes,
  text and background colour, links, headings, paragraphs with their
  indents, spacing and alignment, lists, and tables.  Pictures inside
  formatted text copied in Windows go along to the host as images in the
  HTML (bitmaps and PNG/JPEG show everywhere; Windows metafiles, which
  WordPerfect uses for its graphics, show in LibreOffice but not in
  browsers or Thunderbird).  Going the other way, a mix of text and
  pictures from Firefox pastes as the text only: the host's HTML has just
  the pictures' web addresses.  Copy a picture on its own (Firefox's "Copy
  Image") to paste it -- BOXCLIPW then offers only the picture, not an
  empty RTF.  Characters outside the
  Windows code page are converted as set in the icon menu (see *Text
  conversion*).  BOXCLIPW writes only RTF that Word 2/6-era
  programs know, so older programs drop what they can't show instead of
  misreading it (a link shows as its text, for example).  Firefox only puts
  colours and fonts on the clipboard when the page sets them on the text
  itself; text styled by a style sheet arrives plain.  LibreOffice copies
  always include them.  Plain text is always
  offered alongside, so Notepad and other programs paste as before.  Write
  3.1 doesn't use RTF on the clipboard and pastes plain text.

Start it from the `load=` line in `WIN.INI` (or the StartUp group).  It
sits at the bottom of the screen as an icon labelled **BOXCLIP**; click it
for its menu:

* **Host characters not in the code page:** *Convert to look-alikes*,
  *Strip them* or *Paste raw UTF-8* (see *Text conversion*).
* **Limit to basic font characters** (on by default): plain text from the
  host uses only characters Windows 3.1's bitmap fonts can show, so
  Notepad, Cardfile and the like don't display black boxes.  Curly quotes,
  dashes, `…`, `™`, `œ`, `š` and the rest of the 0x80-0x9F range become
  `"` `'` `--` `...` `(TM)` `oe` `s`.  Turn it off if your plain-text
  programs use TrueType fonts and you want the real characters.  It
  doesn't affect formatted text (RTF), which word processors draw in
  TrueType fonts, and it is greyed out in raw mode.
* **Plain text only:** anything with text in it passes as just its plain
  text, both ways -- formatting and any pictures mixed in are dropped.  A
  picture copied on its own, with no text, still passes.  The icon then
  reads *BoxClip (text)*.  Handy as a standing "paste as text" for a while.
* **Make clipboard plain text:** strip what is on the clipboard right now
  down to its text, once -- click it, then paste.  The nearest Windows 3.1
  gets to "Paste as text".  The settings stay as they are.
* **Copy files to host...:** pick files in the standard Open dialog (several
  at once with Ctrl or Shift); they go on the host clipboard, to paste in
  the host's file manager.  Faster still: **drag files or folders from File
  Manager and drop them on the BOXCLIP icon.**  The icon reads *BoxClip
  (files)* while they are on offer, until something else is copied.
* **Paste host files here...:** shows what was copied on the host -- each
  item's name and size, folders with how many files they hold, and the
  DOS 8.3 name an item will get if its own doesn't fit (`Long Report.doc
  -> LONGRE~1.DOC`) -- and lets you pick the folder to save into (starting
  in the files folder, then the last one used).  **New Folder...**
  makes a folder there and goes into it.  When the host copied a single
  folder, **Keep parent folder** (ticked each time) decides whether that
  folder is created, or just what's inside it is saved straight into the
  folder you picked -- handy when you put files in a folder on the host
  only to copy them in one go.  The copy has a progress window
  with Cancel, and existing files are only replaced if you say so.
* **Send whole folder (C:\CLIPBRD) to host:** puts everything in the files
  folder (or the last folder used, as named in the menu) on the host
  clipboard in one click.  Greyed out for a drive's root, the Windows
  folder and its SYSTEM folder.  More than 32 items can't go at once;
  then it offers to send the folder itself instead.
* **Files folder...:** the folder both file dialogs start in, saved in
  `WIN.INI`.  It is created again if it goes missing; **New Folder...**
  makes a new one.
* **Connection status:** whether BOXCLIPW is connected to the host.
* **Help...:** a help window with topics for Windows and DOS -- text,
  formatted text, pictures, files and BOXPASTE.
* **Unload BoxClip:** unload BOXCLIPW.

File transfers need clipboard file transfers turned on, and have the same
VirtualBox limits as `BOXCLIP /F` (see *Files from the host*).  Windows 3.x
has no clipboard format for files, so File Manager's own Copy and Paste
can't be used for this.

Settings chosen in the menu take effect at once -- the next paste follows
them, even for something already copied -- and are saved in `WIN.INI`, so
they stay after Windows restarts.  `BOXCLIPW /U` also unloads it and
`BOXCLIPW /S` shows the connection status.

The settings live in the `[BOXCLIP]` section of `WIN.INI`:

```
[BOXCLIP]
CodePage=1252       Windows code page, 1250-1257 (default 1252, Western)
Unicode=Convert     Convert, Strip or Raw
BasicChars=1        0 = real 0x80-0x9F characters in plain text too
TextOnly=0          1 = plain text only
ShowIcon=1          0 = no icon: BOXCLIPW runs hidden, set things here
FileDir=C:\CLIPBRD  where the file dialogs start (made if missing)
```

To update BOXCLIPW, unload it first (`BOXCLIPW /U` from File > Run), then
copy the new file.  Windows 3.x locks a running program's file, and while a
copy is running, starting `BOXCLIPW` again runs the copy already in memory.

BOXCLIP and BOXCLIPW can run at the same time on VirtualBox 7.2, which
accepts several clipboard connections.  VirtualBox's newer development code
allows only one per VM; on such a host BOXCLIP in a DOS box notices that
BOXCLIPW holds the connection and works on the Windows clipboard instead,
with BOXCLIPW carrying the text to and from the host -- the same commands
keep working.  If BOXCLIP holds the connection when BOXCLIPW starts, BOXCLIPW
keeps retrying every few seconds.

`BOXCLIP /W` uses the Windows clipboard on purpose -- handy for getting DOS
output into a Windows program (`dir | BOXCLIP /W`, then paste in Write), and
a way to try the fallback on any host.

## Requirements

* VirtualBox with **Devices > Shared Clipboard** set to *Bidirectional*
  (or the direction you want).
* A 386 or better guest (true of any VirtualBox VM).
* Works with or without EMM386; uses VDS to find physical addresses.
* For pastes bigger than a few hundred thousand characters: plain DOS with
  HIMEM.SYS (see *Big pastes*).
* Best with VirtualBox's **Drag and Drop turned off** for the VM (Devices >
  Drag and Drop > Disabled, or in Settings > General > Advanced).  It needs
  official Guest Additions, so it can't work in DOS or Windows 3.x, and
  while it is on, holding a mouse button down past the edge of the VM
  window -- selecting text, say -- makes VirtualBox report "Drag and drop
  operation from guest to host failed".  BOXCLIP doesn't use it, and
  clipboard file transfers (`BOXCLIP /F`) are a separate setting that keeps
  working.

Tested on a VirtualBox 7.2.18 Linux (X11) host with MS-DOS 6 and Windows
for Workgroups 3.11.  On hosts that don't support the current
clipboard protocol it falls back to the older one (untested).

## Text conversion

Host text is Unicode.  BOXCLIP, BOXPASTE and BOXCLIPW convert it to the
guest's code page -- the active DOS code page (437, 737, 775, 850, 852,
855, 857, 858, 860, 861, 862, 863, 865, 866, 869) or the Windows one
(1250-1257) -- and turn Unix line endings into CR LF.  Characters the code
page has always come through exactly.  For the rest there are three
modes:

| Mode | What happens to characters the code page lacks |
| --- | --- |
| **Convert** (default) | Closest ASCII look-alike: curly quotes and dashes become `"` `'` `-`, `…` becomes `...`, `™` `(TM)`, `€` `EUR`, `→` `->`, `½` `1/2`, ligatures are spelled out (`ß` `ss`, `œ` `oe`), accents a code page lacks are dropped (`ł` `l`, `ő` `o`, Vietnamese letters to their base), and common emoji become emoticons (🙂 `:)`, 😀 `:-D`, 😉 `;)`, 😢 `:'(`, ❤ `<3`, 👍 `(y)`).  Anything else becomes `?`. |
| **Strip** | Left out. |
| **Raw** | The host's UTF-8 bytes, unchanged (they show as odd characters in DOS and Windows 3.x programs). |

Choose the mode with `/X:CONVERT`, `/X:STRIP` or `/X:RAW` on BOXCLIP and
BOXPASTE (the first letter is enough), or set your default once in
`AUTOEXEC.BAT` -- both read it:

```
SET BOXCLIP=/X:STRIP
```

A `/X` on the command line wins over the variable.  In Windows, use
BOXCLIPW's icon menu or `Unicode=` in `WIN.INI`.

Windows 3.1's fonts predate some of their own code page: the euro sign
(and, in 1252, `Ž` `ž`) arrived around 1998 and no Windows 3.1 font has
them, so BOXCLIPW treats them as missing everywhere (`EUR`, `Z`, `z`).  The
bitmap fonts most Windows 3.1 programs use for plain text have nothing at
all in 0x80-0x9F, hence *Limit to basic font characters*.  Text going to the host is
never changed: every code page character has a Unicode equivalent.

## Big pastes

The host hands over its whole clipboard at once, as UTF-16 (two bytes per
character), so a paste needs twice its length in free memory.  Up to a few
hundred thousand characters fit in conventional memory.  Anything bigger
goes into an XMS block (HIMEM.SYS) that the host writes to by physical
address, and is converted in chunks -- limited by free XMS, up to 64 MB.

That only works in plain DOS.  Windows, OS/2, NT, DESQview and task
switchers virtualize XMS, so the physical address can't be trusted there.
BOXCLIP detects them and reports the paste as too big rather than risk the
host writing to the wrong memory.

## Known limits

* If BOXCLIP were killed while connected, the host would keep the connection
  open until the VM restarts -- harmless on VirtualBox 7.2, but on hosts that
  allow only one clipboard client it would lock others out.  BOXCLIP catches
  Ctrl-C and Ctrl-Break to avoid this.
* BOXCLIP (DOS) does plain text and files; formatted text and pictures
  need BOXCLIPW.  File transfers are experimental and limited by VirtualBox
  (see *Files from the host*).
* BOXCLIPW needs Windows 3.1 or later in 386 enhanced mode (standard mode
  should work but is untested).
* When BOXCLIP falls back to the Windows clipboard (hosts that allow only one
  clipboard client), pastes are limited to conventional memory.

## Building

Built with Open Watcom 2.0 (1.9 should also work):

```
wmake                 # all programs, and INSTALL.EXE carrying them
wmake boxclip.exe     # just the DOS tool
wmake boxpaste.exe    # just the DOS paste TSR
wmake boxclipw.exe    # just the Windows agent
wmake floppy          # boxclip.img, a floppy image with the installer (needs mtools)
```

`install.exe` is the installer program (`inststub.exe`) with the programs
and docs appended by `mkinst`, a small tool (`tools/mkinst.c`) that wmake
builds for the machine doing the build -- the same way VBADOS attaches its
message catalogs to VBMOUSE.

`tools/gencp.py` regenerates `src/cptab.c` from Python's code page tables.
`tests/test_dib.py` tests the image converter natively (needs gcc and
Pillow; ImageMagick adds more cases).  `tests/test_rtf.py` tests the
HTML/RTF converters (needs gcc and LibreOffice).  `tests/test_translit.c`
tests the character conversion (build commands at its top).
`tools/mkicon.py` draws BOXCLIPW's icon.  `tools/mkdist.sh` builds the
release zip.

For shells that can't redirect standard error (DOSBox), build with
`-dBOXCLIP_MSG_STDOUT` to send status messages to standard output.

## How it works

BOXCLIP is the guest half of VirtualBox's Shared Clipboard service.  It talks
over HGCM straight to the VirtualBox guest device (VMMDev), the same channel
the official Guest Additions use.

| File | What it is |
| --- | --- |
| `src/vmmdev.h` | VMMDev / HGCM wire structures and constants |
| `src/vbox.c`   | Transport: VMMDev requests and HGCM calls (sync and async), shared by both programs |
| `src/plat_dos.c` | DOS: find the device through the PCI BIOS, lock the request area with VDS |
| `src/plat_w16.c` | Windows: the same through DPMI, request area from GlobalDosAlloc, page-locked buffers |
| `src/shcl.c`   | Shared Clipboard protocol: features, peek/get, read/write, cancel |
| `src/shcltx.c` | Shared Clipboard file transfers: status handshake, file lists, file reads |
| `src/vbfiles.c` | BOXCLIP /F: saving host files in DOS, 8.3 names |
| `src/xlat.c`   | Code page conversion |
| `src/dib.c`    | Converts host images to bitmaps Windows 3.1 can use |
| `src/rtf.c`    | Converts host HTML to RTF and Windows RTF to HTML |
| `src/dosmem.c` | DOS memory blocks addressed by linear address |
| `src/winclip.c` | The Windows clipboard from a DOS box (INT 2Fh/17xxh) |
| `src/xms.c`    | XMS blocks for big pastes, and detecting where XMS can't be trusted |
| `src/boxclip.c` | BOXCLIP, the DOS command-line tool |
| `src/boxclipw.c` | BOXCLIPW, the Windows 3.x clipboard agent |
| `src/install.c` | INSTALL.EXE: copies the files, edits AUTOEXEC.BAT and WIN.INI |
| `src/boxpaste.c` | BOXPASTE installer and unloader |
| `src/pastetsr.c` | BOXPASTE's resident part (hotkey, host read, keyboard buffer) |
| `src/tsrstub.asm` | BOXPASTE's interrupt entry stubs |

The programs share the transport and protocol code; only the platform
layer differs.  BOXPASTE's resident part is compiled into its own segments
and linked first (`boxpaste.lnk`), with no C runtime calls, so the installer
can give everything else back to DOS -- the same technique, and build
setup, as VBADOS.  Its
interrupt entry points (`src/tsrstub.asm`) take DS from CS rather than from
a load-time fixup, so the installer can copy the resident part into upper
memory.

## Author

Leif Burrow ([kc8rwr](https://github.com/kc8rwr)) designed, directed and
tested BOXCLIP.  The code was written with Claude, Anthropic's AI assistant.

## Credits and references

* **Javier S. Pedro's [VBADOS](https://git.javispedro.com/cgit/vbados.git/about/)**
  (VBMOUSE, VBSF): the way BOXCLIP reaches VirtualBox from DOS -- finding the
  VMMDev on the PCI bus, locking request buffers through VDS and sending
  their physical address to the device, then making HGCM calls with
  linear-address buffers -- follows VBADOS's approach.  The 32-bit
  request-port write (`out_request`) and BOXPASTE's resident-part build
  setup (its `RES_` segment compiler flags and the segment order in
  `boxpaste.lnk`) are adapted from VBADOS.  Thanks, Javier.
* **[VirtualBox](https://www.virtualbox.org/) source code** (Oracle): the
  Shared Clipboard protocol (`VBoxClipboardSvc.h`, the host service and the
  X11 backend), VMMDev request layouts (`VMMDev.h`) and status codes.
  BOXCLIP has its own definitions written from these; no VirtualBox code is
  included.
* **Code page tables** are generated from Python's codec tables, which come
  from the Unicode Consortium's mapping files.
* **DOS interfaces**: the XMS specification (HIMEM.SYS), the Virtual DMA
  Services (VDS) specification, Microsoft's documentation of the INT 2Fh
  Windows interfaces, and Ralf Brown's Interrupt List for detecting
  Windows, OS/2, NTVDM and DESQview.
* Built with **[Open Watcom](https://github.com/open-watcom/open-watcom-v2)**.

## License

GPL-2.0-or-later (see `COPYING`).
