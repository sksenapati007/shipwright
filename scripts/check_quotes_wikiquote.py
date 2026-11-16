#!/usr/bin/env python3
"""Offline check of firmware/assets/quotes/quotes.txt against an English Wikiquote dump (pass 1).

Usage: python3 scripts/check_quotes_wikiquote.py enwikiquote-latest-pages-articles.xml.bz2 firmware/assets/quotes/quotes.txt out.json
Dump: https://dumps.wikimedia.org/enwikiquote/latest/. Pass 2 (work pages) is scripts/check_quotes_wikiquote_works.py.
"""
#   ok           first 6 words found on the stated author's page, not under a Misattributed/Disputed heading
#   misattrib    found on the author's page only under Misattributed / Disputed / Attributed
#   other_page   found only on other pages (listed)
#   not_found    not in Wikiquote
import bz2, json, re, sys, xml.etree.ElementTree as ET
dump, src, out = sys.argv[1:4]
rows = [l.rstrip("\n").split("|", 1) for l in open(src, encoding="utf-8") if l.strip() and not l.startswith("#")]
def words(s): return re.findall(r"[a-z0-9]+", s.lower().replace("’", "'").replace("'", ""))
N = 6
key = {}
for i, (a, t) in enumerate(rows):
    w = words(t)
    k = tuple(w[:N]) if len(w) >= N else tuple(w)
    key.setdefault(k, []).append(i)
lens = sorted({len(k) for k in key})
hits = {i: [] for i in range(len(rows))}
BAD = re.compile(r"misattribut|disputed|attributed|unsourced|about ", re.I)
ns = None
for ev, el in ET.iterparse(bz2.open(dump), events=("end",)):
    tag = el.tag.rsplit("}", 1)[-1]
    if tag != "page": continue
    title = el.findtext("{*}title") or ""
    nsv = el.findtext("{*}ns")
    text = el.findtext("{*}revision/{*}text") or ""
    el.clear()
    if nsv != "0" or not text: continue
    section = ""
    for line in text.split("\n"):
        m = re.match(r"^\s*=+\s*(.*?)\s*=+\s*$", line)
        if m: section = m.group(1); continue
        w = words(line)
        if len(w) < 2: continue
        for L in lens:
            for j in range(0, max(1, len(w) - L + 1)):
                k = tuple(w[j:j + L])
                if k in key:
                    for qi in key[k]: hits[qi].append((title, section))
res = []
for i, (a, t) in enumerate(rows):
    last = words(a)[-1] if words(a) else ""
    own = [(ti, se) for ti, se in hits[i] if last and last in words(ti)]
    good = [x for x in own if not BAD.search(x[1])]
    if good: st = "ok"
    elif own: st = "misattrib"
    elif hits[i]: st = "other_page"
    else: st = "not_found"
    res.append({"author": a, "text": t, "status": st, "pages": sorted({h[0] for h in hits[i]})[:6],
                "sections": sorted({h[1] for h in own})[:4]})
json.dump(res, open(out, "w"), indent=1, ensure_ascii=False)
from collections import Counter
print(Counter(r["status"] for r in res))
