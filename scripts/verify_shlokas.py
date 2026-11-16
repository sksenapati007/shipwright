#!/usr/bin/env python3
"""Maintainer tool (NETWORK, never part of check.sh or a build): looks every record of firmware/assets/shlokas/shlokas.txt up on
Sanskrit Wikisource (sa.wikisource.org, public API) and reports whether the verse text occurs there.

Matching is spelling-tolerant: only Devanagari letters, vowel signs and virama are compared; anusvara, candrabindu, avagraha and a
nasal letter+virama before a consonant (the usual sandhi spelling variants) are dropped on both sides.
  VERIFIED  the whole verse (both lines, in order) is a substring of a Wikisource page
  LINES     each line is found, but not as one continuous text (the edition splits it differently)
  MISSING   a line is not found on any page the search returned (check by hand: another edition, or a mistake)
Run: python scripts/verify_shlokas.py [--write-report]   (curl is used for HTTPS so the system certificates apply)
"""
import json
import re
import subprocess
import sys
import time
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "firmware/assets/shlokas/shlokas.txt"
HOST = "sa.wikisource.org"
_cache = {}


def api(**p):
    p["format"] = "json"
    url = f"https://{HOST}/w/api.php?" + urllib.parse.urlencode(p)
    for attempt in range(8):  # the API answers 429 / HTML when asked too fast: back off and retry
        out = subprocess.run(["curl", "-s", "-m", "60", "-A", "shipwright-shloka-check/1 (text verification)", url], capture_output=True).stdout
        try:
            return json.loads(out)
        except ValueError:
            time.sleep(2 + 3 * attempt)
    return {}


def norm(s):
    s = re.sub(r"[^ऀ-ॿ]", "", s)
    s = re.sub(r"[।-९॑-॔]", "", s)  # danda, digits, accents
    s = re.sub(r"[ङञणनम]्(?=[क-ह]|$)", "", s)  # nasal + virama before a consonant (or at the end)
    s = re.sub(r"[ँंऽ]", "", s)  # candrabindu, anusvara, avagraha
    s = s.replace("़", "")  # nukta
    return s


def page_text(title):
    import hashlib
    import os

    cdir = os.environ.get("VERIFY_CACHE_DIR")  # optional: keeps fetched pages between runs
    cfile = Path(cdir) / (hashlib.md5(title.encode()).hexdigest() + ".txt") if cdir else None
    if title not in _cache and cfile is not None and cfile.exists():
        _cache[title] = cfile.read_text(encoding="utf-8")
    if title not in _cache:
        r = api(action="query", prop="revisions", rvprop="content", rvslots="main", titles=title, redirects=1)
        pages = r.get("query", {}).get("pages", {})
        txt = ""
        for pg in pages.values():
            revs = pg.get("revisions")
            if revs:
                txt = revs[0]["slots"]["main"].get("*", "")
        if not txt:
            return ""  # not cached: a failed fetch must not look like an empty page
        _cache[title] = norm(txt)
        if cfile is not None:
            cfile.parent.mkdir(parents=True, exist_ok=True)
            cfile.write_text(_cache[title], encoding="utf-8")
        time.sleep(0.05)
    return _cache[title]


def search_titles(words):
    r = api(action="query", list="search", srsearch=words, srlimit=6, srnamespace=0)
    time.sleep(0.05)
    return [x["title"] for x in r.get("query", {}).get("search", [])]


def records():
    for ln, line in enumerate(SRC.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        flag = line.startswith("?")
        verse, source, _ = [x.strip() for x in line.lstrip("? ").split("|", 2)]
        yield ln, flag, verse.split(" / "), source


# Pages that hold the source texts, found by title prefix (one fast list call each) ...
PREFIXES = ["भगवद्गीता/", "ईशावास्य", "कठोपनिषत्", "मुण्डकोपनिषत्", "मुण्डकोपनिषद्", "मुण्डक उपनिषद्", "तैत्तिरीय उपनिषद्", "बृहदारण्यक उपनिषद्",
            "माण्डूक्य", "छान्दोग्य उपनिषद्", "केनोपनिषत्", "केनोपनिषद्", "ऐतरेय उपनिषद्", "हितोपदेश", "मनुस्मृति", "नीतिशतक", "सुभाषित",
            "शुक्लयजुर्वेदः/", "किरातार्जुनीयम्/द्वितीयः", "कुमारसम्भवम्/पञ्चमः", "चाणक्यनीति", "गुरुगीता", "विदुरनीति", "श्वेताश्वतरोपनिषत्",
            "महाभारतम्-05-उद्योगपर्व-033", "महाभारतम्-12-शांतिपर्व-17", "वाल्मीकिरामायणम्-किष्किन्धाकाण्डम्", "पञ्चतन्त्रम् 0"]


def list_prefix(pre):
    r = api(action="query", list="allpages", apprefix=pre, aplimit=80)
    return [x["title"] for x in r.get("query", {}).get("allpages", [])]


def main():
    from concurrent.futures import ThreadPoolExecutor

    recs = list(records())
    with ThreadPoolExecutor(3) as ex:
        listed = list(ex.map(list_prefix, PREFIXES))
    uniq = sorted({t for ts in listed for t in ts})
    print(f"{len(recs)} records, {len(uniq)} pages from {len(PREFIXES)} source prefixes", flush=True)

    def fetch(t):
        page_text(t)
        print(f"fetched {t}", file=sys.stderr, flush=True)

    with ThreadPoolExecutor(3) as ex:
        list(ex.map(fetch, uniq))

    def find(full, pool):
        for t in pool:
            if full and full in _cache.get(t, ""):
                return t
        return ""

    result = []
    for ln, flag, vlines, source in recs:
        full = norm("".join(vlines))
        where = find(full, uniq)
        status = "VERIFIED" if where else "MISSING"
        if not where:  # the Vedas and other texts whose page names are not known: ask the search for the rarest word of each line
            extra = []
            for vl in vlines:
                words = sorted(re.sub(r"[।॥\d]", "", vl).split(), key=lambda w: -len(norm(w)))
                extra += search_titles(words[0])[:4] if words else []
            extra = [t for t in dict.fromkeys(extra) if t not in uniq]
            for t in extra:
                page_text(t)
            where = find(full, extra)
            if where:
                status = "VERIFIED"
            elif all(any(norm(vl) in _cache.get(t, "") for t in uniq + extra) for vl in vlines):
                status = "LINES"
        result.append((ln, flag, source, status, where))
        print(f"line {ln:4d} {status:8s} {'?' if flag else ' '} {source}" + (f"  [{where}]" if where else ""), flush=True)
    counts = {k: sum(1 for r in result if r[3] == k) for k in ("VERIFIED", "LINES", "MISSING")}
    print(counts)
    if "--write-report" in sys.argv:
        rows = [f"line {ln:4d} {st:8s} {'?' if fl else ' '} {src}" + (f"  [{w}]" if w else "") for ln, fl, src, st, w in result]
        (ROOT / "firmware/assets/shlokas/verify-report.txt").write_text("\n".join(rows) + f"\n{counts}\n", encoding="utf-8")


if __name__ == "__main__":
    main()
