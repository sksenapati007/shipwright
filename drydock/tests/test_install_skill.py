"""drydock install-skill tests (Phase 4.5, task L4). Temp HOME; no sim binary needed."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DRYDOCK = os.path.join(os.path.dirname(HERE), "bin", "drydock")


def run(home, *args, cwd=None):
    env = dict(os.environ, HOME=str(home))
    return subprocess.run([sys.executable, DRYDOCK, "install-skill"] + list(args), env=env, cwd=cwd,
                          capture_output=True, text=True)


def test_claude_home(tmp_path):
    r = run(tmp_path, "--claude")
    assert r.returncode == 0, r.stderr
    d = tmp_path / ".claude" / "skills" / "shipwright-ships"
    assert (d / "SKILL.md").is_file() and (d / "reference" / "ship-api.md").is_file()
    assert (d / "examples" / "hello.lua").is_file()


def test_codex_project(tmp_path):
    home, proj = tmp_path / "h", tmp_path / "p"
    home.mkdir(), proj.mkdir()
    r = run(home, "--codex", "--project", str(proj))
    assert r.returncode == 0, r.stderr
    assert (proj / ".codex" / "skills" / "shipwright-ships" / "SKILL.md").is_file()
    assert (proj / ".codex" / "skills" / "shipwright-ships" / "AGENTS.md").is_file()
    assert not (home / ".codex").exists()


def test_no_overwrite_without_force(tmp_path):
    assert run(tmp_path, "--claude").returncode == 0
    f = tmp_path / ".claude" / "skills" / "shipwright-ships" / "SKILL.md"
    f.write_text("mine")
    r = run(tmp_path, "--claude")
    assert r.returncode == 1 and "--force" in r.stderr
    assert f.read_text() == "mine"
    assert run(tmp_path, "--claude", "--force").returncode == 0
    assert f.read_text() != "mine"


def test_dry_run_writes_nothing(tmp_path):
    r = run(tmp_path, "--claude", "--codex", "--agents-md", "--dry-run")
    assert r.returncode == 0 and "copy" in r.stdout
    assert os.listdir(tmp_path) == []


def test_agents_md_section(tmp_path):
    proj = tmp_path / "p"
    proj.mkdir()
    (proj / "AGENTS.md").write_text("# Mine\n")
    assert run(tmp_path, "--codex", "--agents-md", "--project", str(proj)).returncode == 0
    t = (proj / "AGENTS.md").read_text()
    assert t.startswith("# Mine\n") and "BEGIN shipwright-ships" in t and "SKILL.md" in t
    r = run(tmp_path, "--codex", "--agents-md", "--project", str(proj), "--force")
    assert r.returncode == 0
    t2 = (proj / "AGENTS.md").read_text()
    assert t2.count("BEGIN shipwright-ships") == 1 and t2.startswith("# Mine\n")


def test_agents_md_no_overwrite(tmp_path):
    proj = tmp_path / "p"
    proj.mkdir()
    assert run(tmp_path, "--codex", "--agents-md", "--project", str(proj)).returncode == 0
    r = run(tmp_path, "--codex", "--agents-md", "--project", str(proj))
    assert r.returncode == 1


def test_usage_errors(tmp_path):
    assert run(tmp_path).returncode == 2
    assert run(tmp_path, "--claude", "--agents-md").returncode == 2
    assert run(tmp_path, "--bogus").returncode == 2
