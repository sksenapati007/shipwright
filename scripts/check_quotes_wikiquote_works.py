# Pass 2: accept an 'other_page' quote when the page it was found on names the author in its intro (a work page such as
# 'Hamlet' or 'Dhammapada') and the match is not under a Misattributed/Disputed/Attributed heading.
import bz2, json, re, sys, xml.etree.ElementTree as ET
dump, res_path, src, out = sys.argv[1:5]
res = json.load(open(res_path))
rows = [l.rstrip("\n").split("|", 1) for l in open(src, encoding="utf-8") if l.strip() and not l.startswith("#")]
import unicodedata
def fold(s): return "".join(c for c in unicodedata.normalize("NFKD", s) if not unicodedata.combining(c))
def words(s): return re.findall(r"[a-z0-9]+", fold(s).lower().replace("'", ""))
MEDIA = re.compile(r"\((?:\d{4} )?(?:film|tv|tv series|season|series|video game|game|miniseries|musical|album|song)", re.I)
need = {}
for i, x in enumerate(res):
    if x["status"] == "other_page":
        for t in x["pages"]: need.setdefault(t, []).append(i)
N = 6
BAD = re.compile(r"misattribut|disputed|attributed|unsourced|about ", re.I)
accept = {}
for ev, el in ET.iterparse(bz2.open(dump), events=("end",)):
    if el.tag.rsplit("}", 1)[-1] != "page": continue
    title = el.findtext("{*}title") or ""
    text = el.findtext("{*}revision/{*}text") or ""
    el.clear()
    if title not in need or MEDIA.search(title): continue
    intro = " ".join(words(text[:1500]))
    for i in need[title]:
        a, t = rows[i]
        last = words(a)[-1]
        own_page = last in words(title)  # an accent variant of the author's own page (e.g. Bronte)
        if not own_page and not re.search(r"\bby (?:[a-z0-9]+ ){0,3}%s\b" % re.escape(last), intro): continue
        key = words(t)[:N]
        section = ""
        for line in text.split("\n"):
            m = re.match(r"^\s*=+\s*(.*?)\s*=+\s*$", line)
            if m: section = m.group(1); continue
            w = words(line)
            if any(w[j:j + len(key)] == key for j in range(len(w))):
                if not BAD.search(section): accept[i] = title
                break
for i, t in accept.items():
    res[i]["status"] = "ok_work"; res[i]["work"] = t
json.dump(res, open(out, "w"), indent=1, ensure_ascii=False)
from collections import Counter
print(Counter(x["status"] for x in res))
