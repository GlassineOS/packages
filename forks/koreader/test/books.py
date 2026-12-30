#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# The test's books, into the folder given: colors.cbz (pages of pictures: colour bars, a grey
# ramp, a square that moves with the page) and text.epub (a picture and many paragraphs).
import struct, sys, zipfile, zlib

def png(w, h, pixel):
    raw = b"".join(b"\0" + bytes(c for x in range(w) for c in pixel(x, y)) for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))

COLOURS = [(220, 30, 30), (30, 170, 60), (40, 70, 220), (240, 200, 0)]

def page(n):
    def pixel(x, y):
        if y < 300:
            return COLOURS[(x // 200 + n) % 4]
        if y < 500:
            return (x * 255 // 1403,) * 3
        if 80 + n * 120 <= x < 200 + n * 120 and 600 < y < 900:
            return (0, 0, 0)
        return (255, 255, 255)
    return pixel

with zipfile.ZipFile(sys.argv[1] + "/colors.cbz", "w") as z:
    for i in range(6):
        z.writestr(f"p{i}.png", png(1404, 1872, page(i)))

picture = png(600, 200, lambda x, y: COLOURS[x // 200] if y < 100 else (x * 255 // 599,) * 3)
paragraphs = "".join(
    f'<p>Paragraph {i}. The quick brown fox jumps over the lazy dog, and the page turns. '
    '<span style="color: red">A red word</span> and <b>bold</b> text follow.</p>' for i in range(200))
with zipfile.ZipFile(sys.argv[1] + "/text.epub", "w") as z:
    z.writestr("mimetype", "application/epub+zip")
    z.writestr("META-INF/container.xml",
        '<?xml version="1.0"?><container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
        '<rootfiles><rootfile full-path="c.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
    z.writestr("c.opf",
        '<?xml version="1.0"?><package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="i">'
        '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>T</dc:title>'
        '<dc:identifier id="i">t</dc:identifier><dc:language>en</dc:language></metadata>'
        '<manifest><item id="a" href="a.xhtml" media-type="application/xhtml+xml"/>'
        '<item id="p" href="i.png" media-type="image/png"/></manifest><spine><itemref idref="a"/></spine></package>')
    z.writestr("a.xhtml",
        '<html xmlns="http://www.w3.org/1999/xhtml"><body><h1>Chapter</h1><p><img src="i.png"/></p>'
        + paragraphs + "</body></html>")
    z.writestr("i.png", picture)
