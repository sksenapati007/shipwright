import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))  # tools/
sys.path.insert(0, HERE)

import io
import shutil

import pytest

import shipwright_flash as sf
from fakes import APP0, APP1, SW_MARKER, CP_MARKER, FakeFlash, build_image


def run(fake, *argv, backups=None, out=None):
    """Run the CLI against a FakeFlash. Returns (exit_code, output_text)."""
    buf = out or io.StringIO()
    args = ["--port", "FAKE"] + list(argv[:1])
    if backups is not None:
        args += ["--backups-dir", str(backups)]
    args += list(argv[1:])
    code = sf.main(args, runner=fake, out=buf)
    return code, buf.getvalue()


@pytest.fixture(scope="session")
def sw_image():
    # 3 MB: more than two 1 MB pieces, so resume tests can fail inside the third piece
    return build_image(9, 3_000_000, (SW_MARKER,), "shipwright-0.1", seed=21)


@pytest.fixture(scope="session")
def _backup_template(tmp_path_factory):
    d = tmp_path_factory.mktemp("backup-template")
    fake = FakeFlash()
    code, text = run(fake, "backup", backups=d)
    assert code == 0, text
    return d


@pytest.fixture
def backups(tmp_path, _backup_template):
    """A backups dir holding a verified double-read backup of the pristine FakeFlash device."""
    d = tmp_path / "backups"
    shutil.copytree(_backup_template, d)
    return d
