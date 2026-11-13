#!/usr/bin/env python3
"""Builds test/test_reader/cover_book.epub (task 3D): a 2-chapter EPUB 3 whose manifest marks a PNG as the
cover image, so test_reader can check the cover-then-page-1 open. Reuses the helpers of test/fixtures."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "fixtures"))
import make_fixtures as mf  # noqa: E402

items = ['<item id="c0" href="c0.xhtml" media-type="application/xhtml+xml"/>',
         '<item id="c1" href="c1.xhtml" media-type="application/xhtml+xml"/>',
         '<item id="cover" href="images/cover.png" media-type="image/png" properties="cover-image"/>']
files = [("META-INF/container.xml", mf.CONTAINER),
         ("OEBPS/content.opf", mf.opf("3.0", "Cover Book", items, ["c0", "c1"], nav=True)),
         ("OEBPS/nav.xhtml", mf.nav_doc([("c0.xhtml", "First Leg"), ("c1.xhtml", "Second Leg")])),
         ("OEBPS/c0.xhtml", mf.xhtml("First Leg", mf.prose(0, 700))),
         ("OEBPS/c1.xhtml", mf.xhtml("Second Leg", mf.prose(700, 400))),
         ("OEBPS/images/cover.png", mf.png_bytes(240, 360))]
out = os.path.join(HERE, "cover_book.epub")
mf.write_zip(out, files)
print("wrote", out, os.path.getsize(out), "bytes")
