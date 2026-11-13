#!/usr/bin/env python3
"""Fail if the firmware image exceeds the size gate (bank minus 768 KB headroom).

Usage: size_gate.py <firmware.bin> | size_gate.py --self-test
The limit is read from firmware/src/budget.h (IMAGE_SIZE_GATE) so there is one source.
"""
import os
import re
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUDGET_H = os.path.join(ROOT, "firmware", "src", "budget.h")
EXPECTED = 5767168  # 0x640000 - 768 KiB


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
    if fails:
        print("size_gate self-test FAILED: %s" % ", ".join(fails))
        return 1
    print("size_gate self-test: ok")
    return 0


if __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1] == "--self-test":
        sys.exit(self_test())
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(check(sys.argv[1], read_limit()))
