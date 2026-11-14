#!/usr/bin/env python3
"""Fail if the firmware image exceeds the size gate (bank minus 768 KB headroom), or if the static RAM of the linked
ELF exceeds its ceilings.

Usage: size_gate.py <firmware.bin> [--elf <firmware.elf>] [--no-elf] | size_gate.py --self-test
       size_gate.py <firmware.bin> --record-facts      (also rewrites the static-RAM block of docs/BUILD-FACTS.md)
The image limit is read from firmware/src/budget.h (IMAGE_SIZE_GATE) so there is one source.
Static RAM (Phase 5.5b): the ELF defaults to firmware.elf beside the .bin; its section sizes come from the toolchain
`size -A`. Internal DRAM (.dram0.data + .dram0.bss) must stay <= DRAM_MAX - DRAM_MARGIN_MIN (130000 - 4000) and IRAM code (.iram0.text) <= IRAM_MAX, which
leaves the rest of the ~320 KB internal SRAM to the heap, the stacks, Wi-Fi/BLE and TLS (budget.h 1.6). The size tool:
$SIZE_TOOL, else the PlatformIO xtensa toolchain, else xtensa-esp32s3-elf-size on PATH.
"""
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUDGET_H = os.path.join(ROOT, "firmware", "src", "budget.h")
EXPECTED = 5767168  # 0x640000 - 768 KiB
DRAM_MAX = 130000   # .dram0.data + .dram0.bss, bytes. Was 140000; the user lowered it to 130000 in Phase 8.5 (N6)
DRAM_MARGIN_MIN = 4000  # the gate also fails when DRAM is within this many bytes of DRAM_MAX (head-room for the heap, Wi-Fi/BLE, TLS)
IRAM_MAX = 120000   # .iram0.text, bytes. Was 100000; Phase 6 BLE (NimBLE + BT controller/PHY ISR code from the prebuilt core, whose sdkconfig is fixed) lifts it to ~105000. ESP32-S3 has 400 KB of IRAM/SRAM0, so 120000 leaves room.
FACTS = os.path.join(ROOT, "docs", "BUILD-FACTS.md")
FACTS_BEGIN = "<!-- static-ram:begin (written by scripts/size_gate.py --record-facts) -->"
FACTS_END = "<!-- static-ram:end -->"


def read_limit(path=BUDGET_H):
    m = re.search(r"IMAGE_SIZE_GATE\s*=\s*([0-9]+)", open(path).read())
    if not m:
        raise SystemExit("size_gate: IMAGE_SIZE_GATE not found in %s" % path)
    return int(m.group(1))


def check(bin_path, limit):
    if not os.path.isfile(bin_path):
        print("size_gate: FAIL: %s not found" % bin_path)
        return 1
    size = os.path.getsize(bin_path)
    if size == 0:
        print("size_gate: FAIL: %s is empty" % bin_path)
        return 1
    if size > limit:
        print("size_gate: FAIL: %d bytes > limit %d (over by %d)" % (size, limit, size - limit))
        return 1
    print("size_gate: ok: %d bytes <= limit %d (%.1f%%)" % (size, limit, 100.0 * size / limit))
    return 0


def find_size_tool():
    env = os.environ.get("SIZE_TOOL")
    if env:
        return env if os.path.isfile(env) else None
    core = os.environ.get("PLATFORMIO_CORE_DIR") or os.path.expanduser("~/.platformio")
    hits = sorted(glob.glob(os.path.join(core, "packages", "toolchain-xtensa-esp*", "bin", "xtensa-esp32s3-elf-size")))
    return hits[0] if hits else shutil.which("xtensa-esp32s3-elf-size")


def parse_sections(text):
    """`size -A` output -> {section name: size in bytes}."""
    out = {}
    for line in text.splitlines():
        m = re.match(r"^(\.[A-Za-z0-9_.]+)\s+([0-9]+)\s+[0-9]+\s*$", line.strip())
        if m:
            out[m.group(1)] = int(m.group(2))
    return out


def ram_numbers(sections):
    """(dram, iram) in bytes, or None when a section the gate needs is missing."""
    need = (".dram0.data", ".dram0.bss", ".iram0.text")
    if any(n not in sections for n in need):
        return None
    return sections[".dram0.data"] + sections[".dram0.bss"], sections[".iram0.text"]


def check_ram(sections, dram_max=DRAM_MAX, iram_max=IRAM_MAX, margin_min=DRAM_MARGIN_MIN):
    nums = ram_numbers(sections)
    if nums is None:
        print("size_gate: FAIL: ELF has no .dram0.data / .dram0.bss / .iram0.text section")
        return 1
    dram, iram = nums
    rc = 0
    if dram > dram_max:
        print("size_gate: FAIL: internal DRAM (.dram0.data + .dram0.bss) %d bytes > ceiling %d (over by %d)" % (dram, dram_max, dram - dram_max))
        rc = 1
    elif dram_max - dram < margin_min:
        print("size_gate: FAIL: internal DRAM %d bytes leaves a margin of %d < the required %d under the ceiling %d" % (
            dram, dram_max - dram, margin_min, dram_max))
        rc = 1
    else:
        print("size_gate: ok: internal DRAM %d bytes <= ceiling %d (.dram0.data %d + .dram0.bss %d)" % (
            dram, dram_max, sections[".dram0.data"], sections[".dram0.bss"]))
        print("size_gate: DRAM margin: %d bytes (at least %d required)" % (dram_max - dram, margin_min))
    if iram > iram_max:
        print("size_gate: FAIL: IRAM text (.iram0.text) %d bytes > ceiling %d (over by %d)" % (iram, iram_max, iram - iram_max))
        rc = 1
    else:
        print("size_gate: ok: IRAM text %d bytes <= ceiling %d" % (iram, iram_max))
    return rc


def elf_sections(elf_path, tool=None):
    """Section sizes of the ELF, or None (with a message) when the ELF or the size tool is missing or fails."""
    if not os.path.isfile(elf_path):
        print("size_gate: FAIL: %s not found (build x4c first, or pass --no-elf)" % elf_path)
        return None
    tool = tool or find_size_tool()
    if not tool:
        print("size_gate: FAIL: toolchain size tool not found (set SIZE_TOOL, or install the PlatformIO xtensa toolchain)")
        return None
    try:
        r = subprocess.run([tool, "-A", elf_path], capture_output=True, text=True, timeout=120)
    except (OSError, subprocess.SubprocessError) as e:
        print("size_gate: FAIL: cannot run %s: %s" % (tool, e))
        return None
    if r.returncode != 0:
        print("size_gate: FAIL: %s exited %d: %s" % (tool, r.returncode, r.stderr.strip()))
        return None
    return parse_sections(r.stdout)


def check_elf(elf_path, tool=None):
    sec = elf_sections(elf_path, tool)
    return 1 if sec is None else check_ram(sec)


def record_facts(elf_path, tool=None):
    """Rewrite the static-RAM block of docs/BUILD-FACTS.md (appended when absent) from the ELF."""
    sec = elf_sections(elf_path, tool)
    nums = ram_numbers(sec) if sec else None
    if nums is None:
        print("size_gate: cannot record facts")
        return 1
    dram, iram = nums
    block = "\n".join([
        FACTS_BEGIN,
        "## Static RAM (x4c ELF, toolchain `size -A`)",
        "",
        "| Region | Sections | Bytes | Ceiling |",
        "|---|---|---|---|",
        "| Internal DRAM | `.dram0.data` %d + `.dram0.bss` %d | %d | %d |" % (sec[".dram0.data"], sec[".dram0.bss"], dram, DRAM_MAX),
        "| IRAM code | `.iram0.text` | %d | %d |" % (iram, IRAM_MAX),
        "",
        "DRAM margin: %d bytes (ceiling %d minus %d; the gate requires at least %d)." % (DRAM_MAX - dram, DRAM_MAX, dram, DRAM_MARGIN_MIN),
        "",
        "`scripts/size_gate.py` fails the build over either ceiling. Re-record with `python3 scripts/size_gate.py "
        "firmware/.pio/build/x4c/firmware.bin --record-facts`.",
        FACTS_END,
    ])
    text = open(FACTS).read() if os.path.isfile(FACTS) else ""
    a, b = text.find(FACTS_BEGIN), text.find(FACTS_END)
    if a >= 0 and b > a:
        text = text[:a] + block + text[b + len(FACTS_END):]
    else:
        text = text.rstrip("\n") + "\n\n" + block + "\n"
    with open(FACTS, "w") as f:
        f.write(text)
    print("size_gate: recorded static RAM in %s: DRAM %d, IRAM %d" % (FACTS, dram, iram))
    return 0


def _sizes_text(dram_data, dram_bss, iram_text, extra=""):
    return ("x.elf  :\nsection  size  addr\n.iram0.vectors 1028 1077362688\n.iram0.text %d 1077363716\n"
            ".dram0.data %d 1070172672\n.dram0.bss %d 1070201520\n.flash.text 1381472 1107296288\n%sTotal 99\n"
            % (iram_text, dram_data, dram_bss, extra))


def self_test_ram():
    fails = []
    ok = parse_sections(_sizes_text(100, 200, 300))
    if ok.get(".dram0.data") != 100 or ok.get(".dram0.bss") != 200 or ok.get(".iram0.text") != 300 or "Total" in ok:
        fails.append("parse")
    cases = [  # name, sections, want
        ("ram at the margin and the iram ceiling", parse_sections(_sizes_text(40000, DRAM_MAX - DRAM_MARGIN_MIN - 40000, IRAM_MAX)), 0),
        ("dram one inside the margin", parse_sections(_sizes_text(40000, DRAM_MAX - DRAM_MARGIN_MIN - 40000 + 1, 1000)), 1),
        ("dram at the ceiling", parse_sections(_sizes_text(40000, DRAM_MAX - 40000, 1000)), 1),
        ("dram one over", parse_sections(_sizes_text(40000, DRAM_MAX - 40000 + 1, 1000)), 1),
        ("iram one over", parse_sections(_sizes_text(1000, 1000, IRAM_MAX + 1)), 1),
        ("both over", parse_sections(_sizes_text(DRAM_MAX, 1, IRAM_MAX + 1)), 1),
        ("section missing", {".dram0.data": 1, ".dram0.bss": 1}, 1),
    ]
    for name, sec, want in cases:
        if check_ram(sec) != want:
            fails.append(name)
    # end to end through a fake size tool (a shell script that prints a canned `size -A`)
    with tempfile.TemporaryDirectory() as d:
        elf = os.path.join(d, "fw.elf")
        open(elf, "wb").write(b"\x7fELF")
        def tool(name, text, code=0):
            t = os.path.join(d, name)
            open(t, "w").write("#!/bin/sh\ncat <<'EOF'\n%sEOF\nexit %d\n" % (text, code))
            os.chmod(t, 0o755)
            return t
        if check_elf(elf, tool("good", _sizes_text(30000, 50000, 50000))) != 0:
            fails.append("tool good")
        if check_elf(elf, tool("fat", _sizes_text(30000, 110000, 50000))) != 1:
            fails.append("tool fat dram")
        if check_elf(elf, tool("hot", _sizes_text(30000, 50000, IRAM_MAX + 20000))) != 1:
            fails.append("tool fat iram")
        if check_elf(elf, tool("broken", "", 3)) != 1:
            fails.append("tool exit code")
        if check_elf(os.path.join(d, "missing.elf"), tool("good2", _sizes_text(1, 1, 1))) != 1:
            fails.append("elf missing")
        if check_elf(elf, os.path.join(d, "no-such-tool")) != 1:
            fails.append("tool missing")
    return fails


def self_test():
    fails = []
    limit = read_limit()
    if limit != EXPECTED:
        fails.append("budget.h limit %d != %d" % (limit, EXPECTED))
    with tempfile.TemporaryDirectory() as d:
        def mk(name, n):
            p = os.path.join(d, name)
            with open(p, "wb") as f:
                f.write(b"\0" * n)
            return p
        cases = [("at-limit", mk("a", limit), 0), ("one-over", mk("b", limit + 1), 1),
                 ("tiny", mk("c", 1024), 0), ("empty", mk("e", 0), 1),
                 ("missing", os.path.join(d, "nope"), 1)]
        for name, p, want in cases:
            if check(p, limit) != want:
                fails.append(name)
    fails += self_test_ram()
    if fails:
        print("size_gate self-test FAILED: %s" % ", ".join(fails))
        return 1
    print("size_gate self-test: ok")
    return 0


def main(argv):
    if argv == ["--self-test"]:
        return self_test()
    args = list(argv)
    elf = None
    no_elf = record = False
    pos = []
    while args:
        a = args.pop(0)
        if a == "--elf" and args:
            elf = args.pop(0)
        elif a == "--no-elf":
            no_elf = True
        elif a == "--record-facts":
            record = True
        elif a.startswith("--"):
            print(__doc__)
            return 2
        else:
            pos.append(a)
    if len(pos) != 1:
        print(__doc__)
        return 2
    rc = check(pos[0], read_limit())
    elf = elf or os.path.splitext(pos[0])[0] + ".elf"
    if record:
        return rc or record_facts(elf)
    if not no_elf:
        rc |= check_elf(elf)
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
