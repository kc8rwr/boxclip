#!/usr/bin/env python3
# Tests src/rtf.c through tests/rtfconv: converts HTML to RTF and RTF to
# HTML, then checks the results with LibreOffice and Python's HTML parser.
#   python3 tests/test_rtf.py   (from the repository top; needs gcc and
#                                LibreOffice's "soffice")
# Copyright (C) 2026 Leif Burrow
# SPDX-License-Identifier: GPL-2.0-or-later

import io, os, random, re, subprocess, sys, tempfile, zipfile
from html.parser import HTMLParser

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
tmp = tempfile.mkdtemp()
exe = os.path.join(tmp, "rtfconv")
subprocess.check_call(["gcc", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover",
                       "-Wall", "-Wextra", "-Werror", "-DBOXCLIP_WIN", "-I", os.path.join(TOP, "src"),
                       "-o", exe, os.path.join(HERE, "rtfconv.c"),
                       os.path.join(TOP, "src", "rtf.c"), os.path.join(TOP, "src", "xlat.c"),
                       os.path.join(TOP, "src", "cptab.c"), os.path.join(TOP, "src", "translit.c")])

failures = 0
counter = [0]

def check(name, cond, detail=""):
	global failures
	if cond:
		print("ok   ", name)
	else:
		failures += 1
		print("FAIL ", name, detail)

def conv(mode, data):
	counter[0] += 1
	i = os.path.join(tmp, "in%d" % counter[0]); o = os.path.join(tmp, "out%d" % counter[0])
	open(i, "wb").write(data)
	try:
		p = subprocess.run([exe, mode, i, o], capture_output=True, timeout=20)
	except subprocess.TimeoutExpired:
		return None, "timed out on " + i
	if p.returncode != 0:
		return None, p.stderr.decode(errors="replace")
	return open(o, "rb").read(), ""

def to_rtf(html):
	out, err = conv("-r", html if isinstance(html, bytes) else html.encode("utf-8"))
	return out, err

def to_html(rtf):
	return conv("-h", rtf if isinstance(rtf, bytes) else rtf.encode("cp1252"))

def lo_convert(data, ext, to, infilter=None):
	"""Runs LibreOffice on data saved as file.ext; returns the converted bytes."""
	d = tempfile.mkdtemp(dir=tmp)
	src = os.path.join(d, "doc." + ext)
	open(src, "wb").write(data)
	out = os.path.join(d, "out")
	os.mkdir(out)
	subprocess.run(["soffice", "--headless"] + (["--infilter=" + infilter] if infilter else []) +
	               ["--convert-to", to, "--outdir", out, src],
	               capture_output=True, timeout=120)
	files = os.listdir(out)
	return open(os.path.join(out, files[0]), "rb").read() if files else None

class Struct(HTMLParser):
	"""Collects text with the formatting in effect, and checks nesting."""
	def __init__(self):
		super().__init__(convert_charrefs=True)
		self.stack, self.runs, self.bad, self.paras = [], [], [], 0
	def handle_starttag(self, tag, attrs):
		if tag in ("br", "meta", "img"):
			return
		if tag == "p":
			self.paras += 1
		self.stack.append((tag, dict(attrs).get("style", "")))
	def handle_endtag(self, tag):
		if not self.stack or self.stack[-1][0] != tag:
			self.bad.append(tag)
			return
		self.stack.pop()
	def handle_data(self, data):
		tags = set(t for t, s in self.stack)
		styles = " ".join(s for t, s in self.stack)
		self.runs.append((data, tags, styles))
	def fmt(self, text):
		"""Tags around the first run containing text."""
		for d, t, s in self.runs:
			if text in d:
				return t, s
		return None, None
	def text(self):
		return "".join(d for d, t, s in self.runs)

def parse(html):
	p = Struct()
	p.feed(html.decode("utf-8"))
	p.close()
	return p

def lo_text(rtf):
	t = lo_convert(rtf, "rtf", "txt:Text (encoded):UTF8")
	return t.decode("utf-8-sig") if t else ""

def lo_html(rtf):
	t = lo_convert(rtf, "rtf", "html")
	return t.decode("utf-8", errors="replace") if t else ""

# --- HTML -> RTF -------------------------------------------------------------

page = """<html><head><title>XTITLEX</title><style>p { color: red }</style></head><body>
<!--StartFragment--><meta charset="utf-8"><h1>Café “naïve” — test</h1>
<p>Normal <b>bold</b> <i>italic <u>both</u></i> and <code>mono {x}\\y</code>.
H<sub>2</sub>O, x<sup>2</sup> &amp; &lt;tag&gt; &eacute;&#233;&#x20AC;&nbsp;x</p>
<ul><li>one<li>two <span style="font-weight:bold">styled</span></li><li>three<ol><li>a</li><li>b</li></ol></li></ul>
<pre>
line 1
  indented\ttab

after blank</pre>
<table><tr><th>H1</th><th>H2</th></tr><tr><td>c1</td><td>c2</td></tr></table>
<p style="text-align:center">centred<br>second line</p><script>var x = "<p>no</p>";</script>
<div>emoji \U0001F600 Ωmega <font face="Courier New">fixed</font> <s>gone</s></div><!--EndFragment-->
</body></html>"""

rtf, err = to_rtf(page)
check("html->rtf runs", rtf is not None, err)
rtf = rtf or b""
check("rtf header", rtf.startswith(b"{\\rtf1\\ansi\\ansicpg1252") and rtf.endswith(b"}"))
check("rtf braces balanced", rtf.replace(b"\\{", b"").replace(b"\\}", b"").count(b"{") ==
      rtf.replace(b"\\{", b"").replace(b"\\}", b"").count(b"}"))
check("rtf is 7-bit", all(c < 0x80 for c in rtf))
check("title, style and script dropped", b"XTITLEX" not in rtf and b"color" not in rtf
      and b"var x" not in rtf)
check("accents as \\'hh", b"Caf\\'e9" in rtf and b"\\'80" in rtf)
check("escapes", b"\\{x\\}\\\\y" in rtf)

text = lo_text(rtf)
lines = [l for l in text.splitlines()]
check("LibreOffice reads heading", "Café “naïve” — test" in text, text[:200])
check("LibreOffice reads entities", "& <tag> éé€ x" in text, repr(text))
check("list items", "•\tone" in text and "•\ttwo styled" in text and "1.\ta" in text and "2.\tb" in text,
      repr(text))
check("pre keeps lines", "line 1\n  indented\ttab\n\nafter blank" in text, repr(text))
check("table rows", b"\\trowd" in rtf and rtf.count(b"\\cell ") == 4 and rtf.count(b"\\row") == 2, repr(rtf))
check("br is a line break", "centred\nsecond line" in text or "centred second line" in text, repr(text))
check("emoji become emoticons, unknowns ?", "emoji :-D ?mega" in text, repr(text))

h = lo_html(rtf)
lp = Struct()
lp.feed(h)
def lo_has(text, tag=None, style=None):
	t, st = lp.fmt(text)
	if t is None:
		return False
	return (tag is None or tag in t) and (style is None or style in st)
check("LibreOffice: bold", lo_has("bold", "b"))
check("LibreOffice: italic+underline", lo_has("both", "i") and lo_has("both", "u"))
check("LibreOffice: subscript/superscript", "<sub>" in h and "<sup>" in h)
check("LibreOffice: monospace", re.search(r"Courier New[^>]*>(<[^>]*>)*\s*mono", h) is not None)
check("LibreOffice: font face", re.search(r"Courier New[^>]*>(<[^>]*>)*\s*fixed", h) is not None)
check("LibreOffice: strike", lo_has("gone", "strike") or lo_has("gone", "s") or lo_has("gone", None, "line-through"))
check("LibreOffice: centred", re.search(r'(align="center"|text-align: center)[^>]*>(<[^>]*>|\s)*centred', h) is not None)
check("LibreOffice: heading size", "18pt" in h)

# Spaces around formatting.
r2, _ = to_rtf("<p>a <b>b</b> c</p>")
check("space not inside bold", lo_text(r2 or b"").strip() == "a b c" and b"a \\b b \\b0 c" in (r2 or b""),
      repr(r2))

# Google Docs style wrapper: <b style="font-weight:normal"> isn't bold.
r3, _ = to_rtf('<b style="font-weight:normal" id="docs-internal"><span style="font-weight:700">B</span>'
               '<span style="font-style:italic">I</span></b>')
check("google docs wrapper", r3 is not None and b"\\b B\\b0\\i I" in r3, repr(r3))

# UTF-16 with a byte order mark (some programs).
r4, _ = to_rtf("﻿<p>café <i>x</i></p>".encode("utf-16-le"))
check("utf-16 input", r4 is not None and b"caf\\'e9 \\i x" in r4, repr(r4))

# Bare text and unclosed tags.
r5, _ = to_rtf("plain <b>bold <i>both")
check("unclosed tags", r5 is not None and lo_text(r5).strip() == "plain bold both", repr(r5))

# Stray '<' and unknown entities.
r6, _ = to_rtf("1 < 2 &bogus; &amp &copy &#169")
check("loose < and &", r6 is not None and lo_text(r6).strip() == "1 < 2 &bogus; & © ©",
      repr(lo_text(r6 or b"")))

# Deep nesting is cut off without breaking anything.
r7, err = to_rtf("<span>" * 200 + "deep" + "</span>" * 200)
check("deep nesting", r7 is not None and b"deep" in r7, err)

# Code page 1252 bytes are used where they exist; RTF names otherwise.
r8, _ = to_rtf("‘q’ – •")
check("smart punctuation", r8 is not None and b"\\'91q\\'92 \\'96 \\'95" in r8, repr(r8))

# A Windows CF_HTML header before the markup is skipped.
r9, _ = to_rtf("Version:0.9\r\nStartHTML:0000000105\r\nEndHTML:0000000150\r\n"
               "<html><body><b>cf</b></body></html>")
check("CF_HTML header skipped", r9 is not None and lo_text(r9).strip() == "cf" and b"Version" not in r9,
      repr(r9))

# Colours: style, <font color>, rgb(), names; black is "automatic".
rc, _ = to_rtf('<p>a <span style="color:#c00">red</span> <font color="blue">blue '
               '<b style="color: rgb(0, 128, 0)">green</b></font> <span style="color:black">blk</span> '
               '<span style="color:RED">R</span> <span style="color:rgba(0,0,0,0)">clear</span></p>')
check("colour table", rc is not None and b"{\\colortbl;\\red204\\green0\\blue0;\\red0\\green0\\blue255;"
      b"\\red0\\green128\\blue0;\\red255\\green0\\blue0;}" in rc, repr(rc))
check("colour switches", rc is not None and b"\\cf1 red" in rc and b"\\cf0 blk" in rc and b"\\cf4 R" in rc,
      repr(rc))
lc = Struct()
lc.feed(lo_html(rc or b""))
check("LibreOffice: colours", "c00000" in (lc.fmt("red")[1] or "").lower() + str(lc.fmt("red")).lower()
      or "#cc0000" in lo_html(rc or b"").lower(), lo_html(rc or b"")[-800:])
many = "".join('<span style="color:#%06x">c%d</span> ' % (i * 0x050403 + 1, i) for i in range(50))
rm, err = to_rtf("<p>" + many + "</p>")
check("more than 32 colours", rm is not None and rm.count(b";\\red") == 32, err)

# RTF 1.0 extras: links, fonts, caps, double underline, backgrounds, spacing, tables.
extras = ("""<p>Before <a href="https://example.com/?a=1&amp;b=2">a link</a> after.
<span style="font-family:'Comic Sans MS', cursive">comic</span>
<span style="font-family:-apple-system, 'Segoe UI', sans-serif">segoe</span>
<span style="font-variant:small-caps">Small Caps</span> <span style="text-transform:uppercase">upper</span>
<u style="text-decoration-style:double">dbl</u> <mark>marked</mark>
<span style="background-color:#ccffcc">greenbg</span></p>
<p style="margin-left:1in;text-indent:-0.5in;margin-top:12pt;margin-bottom:6pt;line-height:150%">Hanging.</p>
<table border="1"><tr><th>H1</th><th>H2</th><th>H3</th></tr>
<tr><td>c1</td><td colspan="2">c2 wide <b>bold</b><p>second para</p></td></tr>
<tr><td>x<table><tr><td>in1</td><td>in2</td></tr></table></td><td></td><td>z</td></tr></table>
<table border="0"><tr><td>nb1</td><td>nb2</td></tr></table>
<p>After table</p>""")
rx, err = to_rtf(extras)
check("extras convert", rx is not None, err)
rx = rx or b""
check("link field", b'{\\field{\\*\\fldinst HYPERLINK "https://example.com/?a=1&b=2"}{\\fldrslt \\ul\\cf1 a link}}' in rx,
      repr(rx[:400]))
check("font table names", b"Comic Sans MS;}" in rx and b"\\fswiss\\fcharset0 Segoe UI;}" in rx and b"apple" not in rx)
check("caps and double underline", b"\\scaps" in rx and b"\\caps " in rx and b"\\uldb" in rx)
check("background", b"\\cb2\\highlight2" in rx and b"\\cb3\\highlight3" in rx)
check("paragraph spacing", b"\\sb240\\sa120\\sl360\\li1440\\fi-720" in rx, repr(rx))
check("table cell widths", b"\\cellx3120" in rx and b"\\cellx6240\\clbrdrt" in rx and
      b"\\cellx3120\\clbrdrt\\brdrs\\brdrw10\\clbrdrl\\brdrs\\brdrw10\\clbrdrb\\brdrs\\brdrw10\\clbrdrr\\brdrs\\brdrw10\\cellx9360" in rx)
check("nested table flattened", b"in1\\tab in2\\cell" in rx)
check("border=0 table", b"\\cellx4680\\cellx9360" in rx)
check("rtf 1.0 only", re.search(rb"\\u-?[0-9]|\\uc[0-9]|\\itap|\\nestcell|\\trpadd|\\clpad", rx) is None)

lx = lo_html(rx)
lp2 = Struct()
lp2.feed(lx)
check("LibreOffice: link", 'href="https://example.com/?a=1&amp;b=2"' in lx)
check("LibreOffice: font name", "Comic Sans MS" in lx)
check("LibreOffice: small caps", "small-caps" in lx)
check("LibreOffice: table", lx.count("<td") >= 9 and 'colspan="2"' in lx, lx[-2000:])
import io, zipfile
odt = lo_convert(rx, "rtf", "odt")
odt_xml = zipfile.ZipFile(io.BytesIO(odt)).read("content.xml").decode() if odt else ""
check("LibreOffice: background", 'background-color="#ffff00"' in odt_xml and 'background-color="#ccffcc"' in odt_xml)
check("LibreOffice: hanging indent", "text-indent: -0.5in" in lx and "margin-left: 1in" in lx)

hx, err = to_html(rx)
check("extras back to html", hx is not None, err)
px = parse(hx or b"<p></p>")
hs = (hx or b"").decode()
check("html well formed (extras)", not px.bad and not px.stack, (px.bad, px.stack))
check("html link", '<a href="https://example.com/?a=1&amp;b=2">' in hs and "a" in px.fmt("a link")[0])
check("html fonts", "Comic Sans MS" in px.fmt("comic")[1] and "small-caps" in px.fmt("Small Caps")[1] and
      "uppercase" in px.fmt("upper")[1] and "underline double" in px.fmt("dbl")[1])
check("html backgrounds", "background-color:#ffff00" in px.fmt("marked")[1] and "background-color:#ccffcc" in px.fmt("greenbg")[1])
check("html spacing", "margin-left:72pt;text-indent:-36pt;line-height:18pt" in hs, hs)
check("html table", hs.count("<table") == 1 and hs.count("<tr>") == 4 and "td" in px.fmt("c1")[0] and
      "td" in px.fmt("nb2")[0] and "td" not in px.fmt("After table")[0], hs)

# Word 6 style table and link from RTF.
w6t, err = to_html((r"{\rtf1\ansi\deff0{\fonttbl{\f0\froman Times New Roman;}{\f1\fswiss Arial;}}"
                    r"\trowd\trgaph108\trleft-108\cellx2000\cellx4000\pard\plain\intbl {\f1 A1}\cell \pard\intbl B1\cell"
                    r"\pard\intbl\row\trowd\trgaph108\cellx2000\cellx4000\pard\intbl A2\cell\pard\intbl {\b B2}\cell"
                    r"\pard\intbl\row\pard\plain after {\field{\*\fldinst { HYPERLINK http://x.org/y }}{\fldrslt {go}}}"
                    r" and {\field{\*\fldinst HYPERLINK \\l " + '"here"' + r"}{\fldrslt local}}\par}").encode())
pw = parse(w6t or b"<p></p>")
ws = (w6t or b"").decode()
check("rtf table", not pw.bad and not pw.stack and ws.count("<tr>") == 2 and ws.count("<td>") == 4 and
      "td" in pw.fmt("B2")[0] and "b" in pw.fmt("B2")[0] and "Arial" in pw.fmt("A1")[1] and
      "td" not in pw.fmt("after")[0], ws)
check("rtf link", '<a href="http://x.org/y">' in ws and "a" in pw.fmt("go")[0] and "a" not in pw.fmt("local")[0], ws)

# "Copy Image" HTML has no text; real content does.
for html, want in (('<meta http-equiv="content-type" content="text/html; charset=utf-8">'
                    '<img src="https://example.com/a.png" alt="A picture">', 0),
                   ("<p> \n <br> </p>", 0), ("<p>x</p>", 1), ("<td>ab</td>", 2)):
	got, err = conv("-t", html.encode())
	check("text length %r" % html[:40], got is not None and int(got) == want, (got, err))

# --- RTF -> HTML -------------------------------------------------------------

word6 = (r"{\rtf1\ansi \deff4\deflang1033{\fonttbl{\f4\froman\fcharset0\fprq2 Times New Roman;}"
	r"{\f5\fswiss\fcharset0\fprq2 Arial;}{\f11\fmodern\fcharset0\fprq1 Courier New;}"
	r"{\f3\froman\fcharset2\fprq2 Symbol;}}"
	"\r\n"
	r"{\colortbl;\red0\green0\blue0;\red0\green0\blue255;}{\stylesheet{\widctlpar \f4\fs20 \snext0 Normal;}"
	r"{\*\cs10 \additive Default Paragraph Font;}}{\info{\title Test doc}{\author Leif}}"
	r"\paperw12240\paperh15840\margl1800\margr1800 \widctlpar\adjustright \fs20\cgrid "
	r"{\*\pnseclvl1\pnucrm\pnstart1\pnindent720\pnhang{\pntxta .}}"
	"\r\n"
	r"\pard\plain \qc\widctlpar\adjustright \f4\fs28\cgrid {\b Caf\'e9 Title}{\par }"
	r"\pard \widctlpar\adjustright {\fs20 Plain text with }{\b\fs20 bold}{\fs20 , }{\i\fs20 italic}"
	r"{\fs20 , }{\ul\fs20 underline}{\fs20 , }{\strike\fs20 strike}{\fs20  and }{\f11\fs20 courier}"
	r"{\fs20 . Quotes: \ldblquote hi\rdblquote  \endash  done\'85 \u8364\'80  & <x>}{\fs20 \par }"
	"\r\n"
	r"{\pntext\pard\plain\f3\fs20 \'b7\tab}\pard \fi-360\li360\widctlpar{\*\pn \pnlvlblt\pnf3\pnindent360"
	r"{\pntxtb \'b7}}\adjustright {\fs20 Bullet one\par }"
	r"{\pntext\pard\plain\f3\fs20 \'b7\tab}\pard \fi-360\li360\widctlpar{\*\pn \pnlvlblt\pnf3\pnindent360"
	r"{\pntxtb \'b7}}\adjustright {\fs20 Bullet   two\line next line\par }"
	r"\pard \widctlpar\adjustright {\fs20 H\sub 2\nosupersub O x\super 2\nosupersub \tab tabbed}"
	r"{\fs20 \par }{\fs20 \par }{\field{\*\fldinst {\fs20  HYPERLINK " + '"http://x"' +
	r" }}{\fldrslt {\ul\fs20 link text}}}{\fs20 \par }{\pict\wmetafile8\picw100\pich100 0102030405}"
	r"{\object\objemb{\*\objdata 01020304}}\bin4 }}}}c{\fs20 end}}")

html, err = to_html(word6.encode("latin-1"))
check("rtf->html runs", html is not None, err)
html = html or b""
p = parse(html)
check("html well formed", not p.bad and not p.stack, (p.bad, p.stack))
t = p.text()
check("title centred and bold", "text-align:center" in html.decode() and "b" in (p.fmt("Café Title")[0] or ()))
check("font table/info/colors skipped", "Times" not in t and "Test doc" not in t and "Leif" not in t, t)
check("bold/italic/underline/strike", "b" in p.fmt("bold")[0] and "i" in p.fmt("italic")[0] and
      "u" in p.fmt("underline")[0] and "s" in p.fmt("strike")[0])
check("monospace font", "monospace" in p.fmt("courier")[1])
check("font size", "font-size:10pt" in p.fmt("Plain text")[1])
check("quotes and dashes", "“hi” – done… €  & <x>" in t, repr(t))
check("\\u skips its fallback", "€€" not in t)
check("symbol bullets", "• Bullet one" in t, repr(t))
check("repeated spaces kept", "Bullet   two" in t, repr(t))
check("sub/sup", "sub" in p.fmt("2")[0])
check("fields show their result", "link text" in t and "HYPERLINK" not in t)
check("pictures, objects and \\bin skipped", "0102" not in t and "}}}" not in t and "end" in t, repr(t))
check("paragraph count", p.paras == 8, p.paras)

# Colours from RTF.
ch, err = to_html(r"{\rtf1{\colortbl;\red0\green0\blue0;\red255\green0\blue0;\red0\green0\blue128;}"
                  r"\pard plain {\cf2 red}{\cf3\b navy} {\cf1 black}{\cf9 bad}\cf2 x\plain qq\par}")
pc = parse(ch or b"<p></p>")
check("rtf colours", "color:#ff0000" in pc.fmt("red")[1] and "color:#000080" in pc.fmt("navy")[1] and
      "b" in pc.fmt("navy")[0], ch)
check("rtf colour edge cases", "color" not in (pc.fmt("bad")[1] or "") and pc.fmt("qq")[1] is not None and "color" not in pc.fmt("qq")[1]
      and "color:#000000" in pc.fmt("black")[1], ch)
cb, _ = to_html(rc or b"")
pcb = parse(cb or b"<p></p>")
check("colour round trip", "color:#cc0000" in pcb.fmt("red")[1] and "color:#008000" in pcb.fmt("green")[1] and
      "color" not in (pcb.fmt("blk")[1] or "x") , cb)

# Pictures inside RTF become data: images in the HTML.
import base64
from PIL import Image
pim = Image.new("RGB", (40, 20), (0, 160, 0))
pim.paste((255, 255, 0), (10, 5, 30, 15))
bb = io.BytesIO(); pim.save(bb, "BMP"); p_dib = bb.getvalue()[14:]
bb = io.BytesIO(); pim.save(bb, "PNG"); p_png = bb.getvalue()
bb = io.BytesIO(); pim.convert("P").save(bb, "BMP"); p_dib8 = bb.getvalue()[14:]
svg = b'<svg xmlns="http://www.w3.org/2000/svg" width="200" height="100"><rect x="10" y="10" width="180" height="80" fill="red"/></svg>'
p_wmf = lo_convert(svg, "svg", "wmf")
check("LibreOffice made a WMF", p_wmf is not None and p_wmf[:4] == bytes.fromhex("d7cdc69a"))
p_wmf = (p_wmf or b"\0" * 64)[22:]
def hx(d):
	return "\n".join(d[i:i + 64].hex() for i in range(0, len(d), 64))
prtf = (r"{\rtf1\ansi\deff0{\fonttbl{\f0\froman Times New Roman;}}"
	r"\pard Text before {\pict\dibitmap0\picw40\pich20\picwgoal600\pichgoal300 " + hx(p_dib) + r"} middle "
	r"{\pict\wmetafile8\picw5292\pich2646\picwgoal3000\pichgoal1500{\*\blipuid 0123456789abcdef}" + hx(p_wmf) + r"}"
	r"\par {\*\shppict{\pict\pngblip\picw40\pich20\picwgoal1200\pichgoal600 " + hx(p_png) + r"}}"
	r"{\nonshppict{\pict\wmetafile8 " + hx(p_wmf) + r"}}"
	r" pal {\pict\dibitmap0\picw40\pich20\picscalex200\picscaley200 " + hx(p_dib8) + r"}"
	r"\par {\object\objemb{\*\objclass Paint.Picture}{\*\objdata 0102030405}{\result {\pict\wmetafile8"
	r"\picwgoal1000\pichgoal500 " + hx(p_wmf) + r"}}} {\pict\macpict 0102} after\par}")
ph, err = to_html(prtf.encode())
check("pictures convert", ph is not None, err)
phs = (ph or b"").decode()
imgs = re.findall(r'<img src="data:([^;]+);base64,([^"]+)"([^>]*)>', phs)
check("picture count and types", [m for m, d, a2 in imgs] == ["image/bmp", "image/x-wmf", "image/png", "image/bmp", "image/x-wmf"],
      [m for m, d, a2 in imgs])
if len(imgs) == 5:
	pd = [base64.b64decode(d) for m, d, a2 in imgs]
	check("bmp file", pd[0][:2] == b"BM" and pd[0][14:] == p_dib and Image.open(io.BytesIO(pd[0])).size == (40, 20))
	check("palette bmp", pd[3][14:] == p_dib8 and Image.open(io.BytesIO(pd[3])).convert("RGB").getpixel((15, 10)) == (255, 255, 0))
	check("wmf gets placeable header", pd[1][:4] == bytes.fromhex("d7cdc69a") and pd[1][22:] == p_wmf)
	check("png as is", pd[2] == p_png)
	check("picture sizes", 'width="40" height="20"' in imgs[0][2] and 'width="200" height="100"' in imgs[1][2] and
	      'width="80" height="40"' in imgs[2][2] and 'width="80" height="40"' in imgs[3][2], [a2 for m, d, a2 in imgs])
	podt = lo_convert(ph, "html", "odt", "HTML (StarWriter)")
	pics = [n for n in zipfile.ZipFile(io.BytesIO(podt)).namelist() if n.startswith("Pictures/")] if podt else []
	check("LibreOffice imports the pictures", len(pics) == 5, pics)
check("text around pictures", "Text before" in phs and "middle" in phs and "after" in phs and "0102" not in
      re.sub(r'data:[^"]+', "", phs))

# A list bullet from an unknown symbol font, and LibreOffice-proof spacing.
sb_rtf, err = to_html((r"{\rtf1\ansi{\fonttbl{\f0\froman Times New Roman;}{\f1\fdecor Fancy Symbols;}}"
                       r"\pard\fi-360\li360{\f1 !}\tab one\par\pard\fi-360\li360{\f1 !}\tab two {\f1 !}\par}").encode())
sbs = (sb_rtf or b"").decode()
check("symbol-font bullets", sbs.count("•") == 2 and "</span>!</p>" in sbs, sbs)
check("explicit paragraph spacing", "margin-top:0pt;margin-bottom:0pt;" in sbs and "line-height:100%" in sbs, sbs)
sodt = lo_convert(sb_rtf or b"", "html", "odt", "HTML (StarWriter)")
sxml = zipfile.ZipFile(io.BytesIO(sodt)).read("content.xml").decode() if sodt else ""
check("LibreOffice: no paragraph gaps", 'fo:margin-bottom="0in"' in sxml and 'fo:line-height="100%"' in sxml, sxml[-1500:])

# Hidden text is dropped both ways.
hr_, err = to_rtf('<p>shown <span style="display:none">gone1</span><span style="visibility: hidden">gone2</span>'
                  '<b hidden>gone3</b><a href="http://x" style="display:none">gone4</a> <i>end</i></p>'
                  '<table><tr style="display:none"><td>gone5</td></tr><tr><td>c1</td><td>c2</td></tr></table>')
check("html hidden dropped", hr_ is not None and b"gone" not in hr_ and b"shown" in hr_ and b"\\i end" in hr_
      and b"field" not in hr_ and hr_.count(b"\\row") == 1 and hr_.count(b"\\cellx") == 2, repr(hr_))
hh, err = to_html(r"{\rtf1\ansi{\fonttbl{\f0 Times New Roman;}}\pard shown {\v hidden1}{\v\b hidden2\v0 back}"
                  r" {\v {\pict\dibitmap0 00}}x\v hidden3\plain  plain\par}".encode())
hhs = (hh or b"").decode()
check("rtf hidden dropped", "hidden" not in hhs and "shown" in hhs and "back" in hhs and "plain" in hhs and
      "<img" not in hhs and "b" in parse(hh or b"<p></p>").fmt("back")[0], hhs)

# Our own RTF back to HTML keeps the formatting.
back, err = to_html(rtf)
check("round trip runs", back is not None, err)
pb = parse(back or b"<p></p>")
check("round trip well formed", not pb.bad and not pb.stack)
check("round trip formatting", "b" in pb.fmt("bold")[0] and "u" in pb.fmt("both")[0] and
      "i" in pb.fmt("both")[0] and "monospace" in pb.fmt("mono")[1] and any(d == "2" and "sup" in tg for d, tg, st in pb.runs),
      [pb.fmt(w) for w in ("bold", "both", "mono")])
check("round trip text", "Café “naïve” — test" in pb.text() and
      "• one" in pb.text())

# RTF from a modern office suite (LibreOffice), with \uN and many destinations.
lo_rtf = lo_convert(("<html><body><h2>Head</h2><p>Some <b>bold</b> and <i>itälic</i> "
                     "Łódź 日本</p><ul><li>item</li></ul></body></html>").encode("utf-8"),
                    "html", "rtf:Rich Text Format", "HTML (StarWriter)")
check("LibreOffice made RTF", lo_rtf is not None)
if lo_rtf:
	lh, err = to_html(lo_rtf)
	check("LibreOffice RTF converts", lh is not None, err)
	pl = parse(lh or b"<p></p>")
	check("LibreOffice RTF well formed", not pl.bad and not pl.stack)
	lt = pl.text()
	check("LibreOffice RTF text", "Head" in lt and "itälic" in lt and "Łódź 日本" in lt,
	      repr(lt))
	check("LibreOffice RTF formatting", "b" in pl.fmt("bold")[0] and "i" in pl.fmt("itälic")[0])
	check("LibreOffice RTF no junk", "Liberation" not in lt and "Times" not in lt and "LibreOffice" not in lt,
	      repr(lt))

# --- robustness: random and truncated input must not crash ---------------------

random.seed(1)
crash = 0
for n in range(150):
	src = page.encode("utf-8") if n % 2 else word6.encode("latin-1")
	cut = src[:random.randrange(len(src))]
	noisy = bytearray(cut)
	for _ in range(random.randrange(20)):
		if noisy:
			noisy[random.randrange(len(noisy))] = random.randrange(256)
	for mode in ("-r", "-h"):
		out, err = conv(mode, bytes(noisy))
		if out is None:
			crash += 1
			print(err[:500])
check("random/truncated input", crash == 0, crash)
for blob in (b"", b"<", b"&", b"{", b"\\", b"{\\rtf1\\'", b"{\\rtf1\\u", b"\\bin999999999 ",
             b"<p style='font-size:99999pt'>x", b"\xff\xfe<", b"\xff\xfe<\x00", b"<a b=", b"<a b='"):
	for mode in ("-r", "-h"):
		out, err = conv(mode, blob)
		check("edge %r %s" % (blob, mode), out is not None, err)

print()
print("%d failure(s)" % failures)
sys.exit(1 if failures else 0)
