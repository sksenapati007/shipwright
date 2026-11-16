#!/usr/bin/env python3
"""Offline check of firmware/assets/shlokas/shlokas.txt against a Sanskrit Wikisource dump.

Usage: python3 scripts/check_shlokas_wikisource.py sawikisource-latest-pages-articles.xml.bz2 firmware/assets/shlokas/shlokas.txt out.json
Dump: https://dumps.wikimedia.org/sawikisource/latest/ (no API, so no rate limit). Used for the Nov 2026 verification.
"""
# a verse must appear as one contiguous run of letters. The Devanagari digits right after the match are reported, so
# 'Bhagavad Gita 2.47' can be checked against e.g. '२४७' / '२-४७'.
import bz2, json, re, sys, unicodedata, xml.etree.ElementTree as ET
dump, src, out = sys.argv[1:4]
recs = []
for l in open(src, encoding="utf-8"):
    if not l.strip() or l.startswith("#"): continue
    flag = l.startswith("?")
    v, s, m = [x.strip() for x in l.lstrip("?").split("|", 2)]
    recs.append({"verse": v, "source": s, "flag": flag})
LET = re.compile(r"[ऀ-ॣॱ-ॿ]")
def norm_letters(t):
    t = unicodedata.normalize("NFC", t)
    return "".join(c for c in t if LET.match(c))
def norm_page(t):
    t = unicodedata.normalize("NFC", t)
    return "".join(c for c in t if LET.match(c) or "०" <= c <= "९")
D2A = {chr(0x966 + i): str(i) for i in range(10)}
for r in recs:
    r["key"] = norm_letters(r["verse"])
    halves = [norm_letters(h) for h in r["verse"].split("/")]
    r["halves"] = [h for h in halves if len(h) >= 8]
    r["full"] = []; r["half"] = set()
for ev, el in ET.iterparse(bz2.open(dump), events=("end",)):
    if el.tag.rsplit("}", 1)[-1] != "page": continue
    title = el.findtext("{*}title") or ""
    text = el.findtext("{*}revision/{*}text") or ""
    el.clear()
    if not text: continue
    p = norm_page(text)
    if len(p) < 20: continue
    for r in recs:
        k = r["key"]
        if len(r["full"]) < 6:
            i = p.find(k)
            if i >= 0:
                tail = p[i + len(k): i + len(k) + 8]
                digits = "".join(D2A.get(c, "") for c in re.match(r"[०-९]*", tail).group(0))
                r["full"].append((title, digits))
        if not r["full"]:
            for h in r["halves"]:
                if h in p: r["half"].add(title[:60])
res = []
for r in recs:
    st = "full" if r["full"] else ("half" if r["half"] else "not_found")
    res.append({"verse": r["verse"], "source": r["source"], "flag": r["flag"], "status": st,
                "full": r["full"][:6], "half": sorted(r["half"])[:6]})
json.dump(res, open(out, "w"), indent=1, ensure_ascii=False)
from collections import Counter
print(Counter(x["status"] for x in res))
