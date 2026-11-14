"""Doc check (task 1G): every installer invocation in the docs uses a real subcommand and real flags.

Reads docs/INSTALL.md, docs/RECOVERY.md and docs/ON-DEVICE-CHECKLIST.md, finds each
`shipwright_flash.py ... <subcommand> ...` occurrence, and compares against the live `--help` output.
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools" / "shipwright_flash.py"
DOCS = ["INSTALL.md", "RECOVERY.md", "ON-DEVICE-CHECKLIST.md"]
GLOBAL_FLAGS = {"--port", "--baud"}
SUBS = ["check", "backup", "install", "revert", "select", "status"]


def _help(*args):
    r = subprocess.run([sys.executable, str(TOOL), *args, "--help"], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    return r.stdout


def _invocations():
    out = []
    for name in DOCS:
        p = ROOT / "docs" / name
        assert p.exists(), f"{name} missing"
        for n, line in enumerate(p.read_text().splitlines(), 1):
            for m in re.finditer(r"shipwright_flash\.py\b([^`\n]*)", line):
                out.append((name, n, m.group(1).split()))
    return out


def test_docs_exist_and_mention_the_installer():
    assert len(_invocations()) >= 6


def test_every_subcommand_and_flag_exists():
    top = _help()
    flags_by_sub = {s: _help(s) for s in SUBS}
    for s in SUBS:
        assert s in top
    seen = set()
    bad = []
    for name, n, toks in _invocations():
        sub = None
        i = 0
        while i < len(toks):
            t = toks[i]
            if t in ("--port", "--baud"):
                i += 2
                continue
            if t.startswith("-"):
                if sub is None:
                    if t.split("=")[0] not in GLOBAL_FLAGS:
                        bad.append(f"{name}:{n} unknown global flag {t}")
                elif t.split("=")[0] not in flags_by_sub[sub]:
                    bad.append(f"{name}:{n} flag {t} not in `{sub} --help`")
                i += 1
                continue
            if sub is None:
                if t in SUBS:
                    sub = t
                    seen.add(t)
                elif re.fullmatch(r"[a-z]+", t) and not t.startswith(("<", "[")):
                    bad.append(f"{name}:{n} unknown subcommand {t}")
            i += 1
    assert not bad, "\n".join(bad)
    assert seen == set(SUBS), f"docs never show: {set(SUBS) - seen}"


def test_recovery_has_s4_ladder_with_unverified_label():
    text = (ROOT / "docs" / "RECOVERY.md").read_text()
    # Plan 9B: no UNVERIFIED label may remain without a note from the user session. The owner verified the GPIO0 step on
    # this unit (14 Nov 2026), so the label was replaced by that note; either form satisfies the rule.
    assert "UNVERIFIED" in text or "Verified by the owner" in text
    for key in ("Back", "revert", "download mode", "GPIO0"):
        assert key in text
