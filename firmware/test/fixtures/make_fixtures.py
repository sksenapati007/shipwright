#!/usr/bin/env python3
"""Build test fixtures with the stdlib only. Outputs are committed; run again to regenerate.

  two_chapter.epub   2-chapter EPUB 3 (mimetype stored first, fixed timestamps => byte-reproducible)

Phase 3 (task 3A, test_session) fixtures; every word of their prose is unique so a reading position can be
checked by looking for one word on a re-laid-out page:
  epub3_nav.epub     EPUB 3, nav document only (no NCX), 3 chapters, nested TOC entry
  epub2_ncx.epub     EPUB 2, NCX only (no nav document), 2 chapters
  images.epub        inline PNG + baseline JPEG (no PIL: zlib + a tiny DC-only JPEG encoder)
  big_chapter.epub   a short chapter plus one ~300 KB chapter
  missing_chapter.epub  4 spine items; c1.xhtml is in the manifest but not in the zip (a chapter that fails)
  broken.epub        a valid EPUB cut off before its central directory (not a usable ZIP)
  encrypted.epub     valid EPUB carrying META-INF/encryption.xml (DRM, refused)
  plain.txt          UTF-8 text with a BOM, paragraphs split on blank lines
"""
import os
import struct
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
STAMP = (2026, 1, 1, 0, 0, 0)

CONTAINER = """<?xml version="1.0" encoding="UTF-8"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles>
    <rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/>
  </rootfiles>
</container>
"""

OPF = """<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:identifier id="uid">urn:uuid:shipwright-fixture-0001</dc:identifier>
    <dc:title>Shipwright Fixture</dc:title>
    <dc:creator>Test Author</dc:creator>
    <dc:language>en</dc:language>
  </metadata>
  <manifest>
    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
    <item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>
    <item id="ch1" href="ch1.xhtml" media-type="application/xhtml+xml"/>
    <item id="ch2" href="ch2.xhtml" media-type="application/xhtml+xml"/>
  </manifest>
  <spine toc="ncx">
    <itemref idref="ch1"/>
    <itemref idref="ch2"/>
  </spine>
</package>
"""

NAV = """<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
<head><title>Contents</title></head>
<body>
<nav epub:type="toc">
  <h1>Contents</h1>
  <ol>
    <li><a href="ch1.xhtml">Chapter One</a></li>
    <li><a href="ch2.xhtml">Chapter Two</a></li>
  </ol>
</nav>
</body>
</html>
"""

NCX = """<?xml version="1.0" encoding="UTF-8"?>
<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">
  <head><meta name="dtb:uid" content="urn:uuid:shipwright-fixture-0001"/></head>
  <docTitle><text>Shipwright Fixture</text></docTitle>
  <navMap>
    <navPoint id="n1" playOrder="1"><navLabel><text>Chapter One</text></navLabel><content src="ch1.xhtml"/></navPoint>
    <navPoint id="n2" playOrder="2"><navLabel><text>Chapter Two</text></navLabel><content src="ch2.xhtml"/></navPoint>
  </navMap>
</ncx>
"""

PARA = ("The ship rode at anchor while the crew mended sails and counted stores. "
        "Nobody spoke of the weather, because everybody had already noticed it. "
        "A long page of ordinary prose is needed so that the layout engine has to break "
        "the chapter into several screens, each one holding a few dozen lines of text.")


def chapter(title, n_paras, extra=""):
    paras = "\n".join("  <p>%s (paragraph %d)</p>" % (PARA, i + 1) for i in range(n_paras))
    return ("""<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml">
<head><title>%s</title></head>
<body>
  <h1>%s</h1>
%s
%s</body>
</html>
""" % (title, title, paras, extra))


FILES = [
    ("META-INF/container.xml", CONTAINER),
    ("OEBPS/content.opf", OPF),
    ("OEBPS/nav.xhtml", NAV),
    ("OEBPS/toc.ncx", NCX),
    ("OEBPS/ch1.xhtml", chapter("Chapter One", 24, '  <p id="anchor">This paragraph carries the anchor id.</p>\n')),
    ("OEBPS/ch2.xhtml", chapter("Chapter Two", 6)),
]


def build_epub(path):
    with zipfile.ZipFile(path, "w") as z:
        zi = zipfile.ZipInfo("mimetype", STAMP)
        zi.compress_type = zipfile.ZIP_STORED
        z.writestr(zi, "application/epub+zip")
        for name, body in FILES:
            zi = zipfile.ZipInfo(name, STAMP)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            z.writestr(zi, body.encode("utf-8"))


# ---------------------------------------------------------------- Phase 3 fixtures

_ALPHA = "abcdefghijklmnopqrstuvwxyz"


def uword(i):
    """Unique lowercase word for index i: 'x' + 4 base-26 letters (456,976 distinct words)."""
    return "x" + "".join(_ALPHA[(i // 26 ** k) % 26] for k in (3, 2, 1, 0))


def prose(first, n_words, per_para=40):
    """Paragraph strings built from consecutive unique words starting at word index `first`."""
    paras, i = [], first
    while i < first + n_words:
        k = min(per_para, first + n_words - i)
        paras.append(" ".join(uword(j) for j in range(i, i + k)) + ".")
        i += k
    return paras


def xhtml(title, paras, extra=""):
    body = "\n".join("  <p>%s</p>" % p for p in paras)
    return ("""<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml">
<head><title>%s</title></head>
<body>
  <h1>%s</h1>
%s
%s</body>
</html>
""" % (title, title, body, extra))


def opf(version, title, items, spine, nav=False, ncx=False, uid="urn:uuid:shipwright-fixture-%s"):
    manifest = []
    if nav:
        manifest.append('<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>')
    if ncx:
        manifest.append('<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>')
    manifest += items
    ids = "\n".join('    <itemref idref="%s"/>' % i for i in spine)
    return ("""<?xml version="1.0" encoding="UTF-8"?>
<package xmlns="http://www.idpf.org/2007/opf" version="%s" unique-identifier="uid">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:identifier id="uid">%s</dc:identifier>
    <dc:title>%s</dc:title>
    <dc:creator>Fixture Author</dc:creator>
    <dc:language>en</dc:language>
  </metadata>
  <manifest>
    %s
  </manifest>
  <spine%s>
%s
  </spine>
</package>
""" % (version, uid % title.replace(" ", "-").lower(), title, "\n    ".join(manifest),
       ' toc="ncx"' if ncx else "", ids))


def nav_doc(entries):
    lis = "\n".join('    <li><a href="%s">%s</a></li>' % e for e in entries)
    return ("""<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">
<head><title>Contents</title></head>
<body>
<nav epub:type="toc">
  <h1>Contents</h1>
  <ol>
%s
  </ol>
</nav>
</body>
</html>
""" % lis)


def ncx_doc(title, entries):
    pts = "\n".join(
        '    <navPoint id="n%d" playOrder="%d"><navLabel><text>%s</text></navLabel><content src="%s"/></navPoint>'
        % (i + 1, i + 1, t, h) for i, (h, t) in enumerate(entries))
    return ("""<?xml version="1.0" encoding="UTF-8"?>
<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">
  <head><meta name="dtb:uid" content="urn:uuid:shipwright-fixture"/></head>
  <docTitle><text>%s</text></docTitle>
  <navMap>
%s
  </navMap>
</ncx>
""" % (title, pts))


def write_zip(path, files):
    """files: [(name, bytes_or_str)]; mimetype first and stored, fixed timestamps."""
    with zipfile.ZipFile(path, "w") as z:
        zi = zipfile.ZipInfo("mimetype", STAMP)
        zi.compress_type = zipfile.ZIP_STORED
        z.writestr(zi, "application/epub+zip")
        for name, body in files:
            zi = zipfile.ZipInfo(name, STAMP)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            z.writestr(zi, body.encode("utf-8") if isinstance(body, str) else body)


def png_bytes(w, h):
    """RGB PNG with a diagonal gradient and a dark frame."""
    rows = []
    for y in range(h):
        row = bytearray([0])  # filter 0
        for x in range(w):
            edge = x < 3 or y < 3 or x >= w - 3 or y >= h - 3
            v = 0 if edge else (x * 255 // w + y * 255 // h) // 2
            row += bytes((v, v, v))
        rows.append(bytes(row))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b""))


def jpeg_bytes(w, h):
    """Baseline grayscale JPEG, DC-only 8x8 blocks (flat tiles forming a gradient). w and h multiples of 8."""
    dc_bits = [0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0]
    dc_vals = list(range(12))
    codes, code, k = {}, 0, 0
    for ln in range(1, 17):
        for _ in range(dc_bits[ln - 1]):
            codes[dc_vals[k]] = (code, ln)
            code += 1
            k += 1
        code <<= 1
    ac_bits = [1] + [0] * 15  # a single 1-bit code "0" for EOB (0x00)
    out = bytearray()
    acc, nacc = 0, 0

    def put(v, n):
        nonlocal acc, nacc
        acc = (acc << n) | (v & ((1 << n) - 1))
        nacc += n
        while nacc >= 8:
            b = (acc >> (nacc - 8)) & 0xFF
            out.append(b)
            if b == 0xFF:
                out.append(0)
            nacc -= 8
        acc &= (1 << nacc) - 1

    prev = 0
    for by in range(h // 8):
        for bx in range(w // 8):
            level = 40 + (bx * 160 // (w // 8) + by * 55 // (h // 8))
            dc = level - 128  # quantiser 8 => DC coefficient == mean - 128
            diff, prev = dc - prev, dc
            mag = abs(diff)
            cat = mag.bit_length()
            c, ln = codes[cat]
            put(c, ln)
            if cat:
                put(diff if diff > 0 else diff + (1 << cat) - 1, cat)
            put(0, 1)  # EOB
    if nacc:
        put((1 << (8 - nacc)) - 1, 8 - nacc)

    def seg(marker, data):
        return b"\xff" + bytes([marker]) + struct.pack(">H", len(data) + 2) + data

    j = b"\xff\xd8"
    j += seg(0xDB, bytes([0]) + bytes([8] * 64))
    j += seg(0xC0, struct.pack(">BHHB", 8, h, w, 1) + bytes([1, 0x11, 0]))
    j += seg(0xC4, bytes([0x00]) + bytes(dc_bits) + bytes(dc_vals))
    j += seg(0xC4, bytes([0x10]) + bytes(ac_bits) + bytes([0]))
    j += seg(0xDA, bytes([1, 1, 0x00, 0, 63, 0]))
    return j + bytes(out) + b"\xff\xd9"


def build_phase3(d):
    cont = CONTAINER
    # EPUB 3, nav only
    chs = [("Landfall", prose(0, 1500)), ("Open Water", prose(1500, 3000)), ("Home Port", prose(4500, 1000))]
    items = ['<item id="c%d" href="c%d.xhtml" media-type="application/xhtml+xml"/>' % (i, i) for i in range(3)]
    files = [("META-INF/container.xml", cont),
             ("OEBPS/content.opf", opf("3.0", "Nav Book", items, ["c0", "c1", "c2"], nav=True)),
             ("OEBPS/nav.xhtml", nav_doc([("c0.xhtml", "Landfall"), ("c1.xhtml", "Open Water"),
                                          ("c1.xhtml#mid", "Open Water, middle"), ("c2.xhtml", "Home Port")]))]
    for i, (t, p) in enumerate(chs):
        files.append(("OEBPS/c%d.xhtml" % i, xhtml(t, p, '  <p id="mid">Midpoint marker.</p>\n' if i == 1 else "")))
    write_zip(os.path.join(d, "epub3_nav.epub"), files)
    nav_files = files

    # EPUB 2, NCX only
    items = ['<item id="c%d" href="c%d.xhtml" media-type="application/xhtml+xml"/>' % (i, i) for i in range(2)]
    ch2 = [("Dawn Watch", prose(0, 600)), ("Dusk Watch", prose(600, 600))]
    files = [("META-INF/container.xml", cont),
             ("OEBPS/content.opf", opf("2.0", "Ncx Book", items, ["c0", "c1"], ncx=True)),
             ("OEBPS/toc.ncx", ncx_doc("Ncx Book", [("c0.xhtml", "Dawn Watch"), ("c1.xhtml", "Dusk Watch")]))]
    for i, (t, p) in enumerate(ch2):
        files.append(("OEBPS/c%d.xhtml" % i, xhtml(t, p)))
    write_zip(os.path.join(d, "epub2_ncx.epub"), files)

    # inline PNG + baseline JPEG
    items = ['<item id="c0" href="c0.xhtml" media-type="application/xhtml+xml"/>',
             '<item id="png" href="images/pic.png" media-type="image/png"/>',
             '<item id="jpg" href="images/pic.jpg" media-type="image/jpeg"/>']
    body = (prose(0, 80) + ['<img src="images/pic.png" alt="png"/>'] + prose(80, 80)
            + ['<img src="images/pic.jpg" alt="jpeg"/>'] + prose(160, 80))
    html = ('<?xml version="1.0" encoding="UTF-8"?>\n<html xmlns="http://www.w3.org/1999/xhtml">\n'
            '<head><title>Pictures</title></head>\n<body>\n  <h1>Pictures</h1>\n'
            + "\n".join(b if b.startswith("<img") else "  <p>%s</p>" % b for b in body)
            + "\n</body>\n</html>\n")
    files = [("META-INF/container.xml", cont),
             ("OEBPS/content.opf", opf("3.0", "Picture Book", items, ["c0"], nav=True)),
             ("OEBPS/nav.xhtml", nav_doc([("c0.xhtml", "Pictures")])),
             ("OEBPS/c0.xhtml", html),
             ("OEBPS/images/pic.png", png_bytes(160, 120)),
             ("OEBPS/images/pic.jpg", jpeg_bytes(128, 96))]
    write_zip(os.path.join(d, "images.epub"), files)

    # one big chapter (~300 KB of XHTML)
    items = ['<item id="c%d" href="c%d.xhtml" media-type="application/xhtml+xml"/>' % (i, i) for i in range(2)]
    files = [("META-INF/container.xml", cont),
             ("OEBPS/content.opf", opf("3.0", "Big Book", items, ["c0", "c1"], nav=True)),
             ("OEBPS/nav.xhtml", nav_doc([("c0.xhtml", "Preface"), ("c1.xhtml", "The Long Voyage")])),
             ("OEBPS/c0.xhtml", xhtml("Preface", prose(0, 100))),
             ("OEBPS/c1.xhtml", xhtml("The Long Voyage", prose(100, 50000)))]
    write_zip(os.path.join(d, "big_chapter.epub"), files)

    # a chapter that fails to lay out: c1 is listed in the manifest and the spine but missing from the zip
    items = ['<item id="c%d" href="c%d.xhtml" media-type="application/xhtml+xml"/>' % (i, i) for i in range(4)]
    files = [("META-INF/container.xml", cont),
             ("OEBPS/content.opf", opf("3.0", "Missing Chapter", items, ["c0", "c1", "c2", "c3"], nav=True)),
             ("OEBPS/nav.xhtml", nav_doc([("c0.xhtml", "One"), ("c2.xhtml", "Three")])),
             ("OEBPS/c0.xhtml", xhtml("One", prose(60000, 300))),
             ("OEBPS/c2.xhtml", xhtml("Three", prose(60300, 300))),
             ("OEBPS/c3.xhtml", xhtml("Four", prose(60600, 300)))]
    write_zip(os.path.join(d, "missing_chapter.epub"), files)

    # broken: cut before the central directory
    with open(os.path.join(d, "epub3_nav.epub"), "rb") as f:
        raw = f.read()
    with open(os.path.join(d, "broken.epub"), "wb") as f:
        f.write(raw[:len(raw) * 6 // 10])

    # encrypted: DRM marker
    enc = ('<?xml version="1.0"?>\n<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
           '<EncryptedData xmlns="http://www.w3.org/2001/04/xmlenc#"><EncryptionMethod Algorithm="http://www.w3.org/2001/04/xmlenc#aes128-cbc"/><CipherData><CipherReference URI="OEBPS/c0.xhtml"/>'
           '</CipherData></EncryptedData></encryption>\n')
    write_zip(os.path.join(d, "encrypted.epub"), nav_files + [("META-INF/encryption.xml", enc)])

    # plain text with a BOM
    txt = "\n\n".join(" ".join(uword(j) for j in range(i, i + 45)) + "." for i in range(0, 45 * 60, 45))
    with open(os.path.join(d, "plain.txt"), "wb") as f:
        f.write(b"\xef\xbb\xbf" + txt.encode("utf-8") + b"\n")


if __name__ == "__main__":
    out = os.path.join(HERE, "two_chapter.epub")
    build_epub(out)
    print("wrote", out, os.path.getsize(out), "bytes")
    build_phase3(HERE)
    for n in ("epub3_nav.epub", "epub2_ncx.epub", "images.epub", "big_chapter.epub", "broken.epub",
              "encrypted.epub", "plain.txt", "missing_chapter.epub"):
        print("wrote", n, os.path.getsize(os.path.join(HERE, n)), "bytes")
