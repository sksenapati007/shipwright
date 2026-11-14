"""Analytics ship (task 8N): chart of a configured JSON series; fixtures in dock/tests/fixtures/analytics."""
import json
import os

import pytest
from PIL import Image

import test_games as g

AN = os.path.join(g.SHIPS, "analytics.lua")
FIX = os.path.join(g.ROOT, "dock", "tests", "fixtures", "analytics")


def configured(tmp_path, url="https://data.test/a.json"):
    text = open(AN).read().replace('local URL = ""', 'local URL = "%s"' % url, 1)
    p = tmp_path / "analytics.lua"
    p.write_text(text)
    return str(p)


def test_lints_clean():
    g.lint_clean(AN)


def test_configured_copy_lints_clean(tmp_path):
    g.lint_clean(configured(tmp_path))


def test_no_default_url():
    assert 'local URL = ""' in open(AN).read()


def test_unset_golden(tmp_path):
    g.golden("analytics_unset", AN, "", tmp_path)


def test_chart_golden(tmp_path):
    g.golden("analytics_chart", configured(tmp_path), "ok,wait:300", tmp_path, "--fixtures", FIX)


def test_offline_differs_from_chart(tmp_path):
    p = configured(tmp_path)
    a = g.shot(p, str(tmp_path / "a.png"), "ok,wait:300", "--fixtures", FIX)
    b = g.shot(p, str(tmp_path / "b.png"), "ok,wait:300")
    assert g.digest(a) != g.digest(b)


def test_bad_and_error_do_not_crash(tmp_path):
    for url in ("https://data.test/bad.json", "https://data.test/err.json", "https://offline.test/x"):
        out = tmp_path / "o.png"
        r = g.drydock("shot", configured(tmp_path, url), "--keys", "ok,wait:300", "-o", out, "--fixtures", FIX)
        assert r.returncode == 0, "%s: %s" % (url, r.stderr)
        assert Image.open(out).size == (480, 800)


def test_cache_survives_relaunch(tmp_path):
    p = configured(tmp_path)
    sd = tmp_path / "sd"
    sd.mkdir()
    g.shot(p, str(tmp_path / "a.png"), "ok,wait:300", "--fixtures", FIX, "--sd", sd)
    b = g.shot(p, str(tmp_path / "b.png"), "", "--sd", sd)
    fresh = g.shot(p, str(tmp_path / "c.png"), "")
    assert g.digest(b) != g.digest(fresh)


def test_ago_line_advances(tmp_path):
    p = configured(tmp_path)
    a = g.shot(p, str(tmp_path / "a.png"), "ok,wait:300", "--fixtures", FIX)
    b = g.shot(p, str(tmp_path / "b.png"), "ok,wait:300,wait:130000", "--fixtures", FIX)
    assert g.digest(a) != g.digest(b)


def test_fixture_shape():
    pts = json.load(open(os.path.join(FIX, "series.json")))["points"]
    assert len(pts) >= 2 and all("t" in p and "v" in p for p in pts)
