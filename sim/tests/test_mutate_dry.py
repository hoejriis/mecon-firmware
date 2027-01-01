"""sim/mutate.sh --dry (sim/dry_report.py) says why the tests that the mutants name do not collect (Issue #219)."""
import os
import shutil
import subprocess

import pytest

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
GOOD = "def test_there():\n    pass\n"


@pytest.fixture
def dry(tmp_path):
    """Runs the real script in a small tree: one mutated file, one test file, one topic with one mutant per test id."""
    def go(ids, test_file=GOOD, conftest=None):
        (tmp_path / "sim" / "mutants").mkdir(parents=True)
        for f in ("mutate.sh", "dry_report.py"):
            shutil.copy(os.path.join(ROOT, "sim", f), tmp_path / "sim")
        build = tmp_path / "sim" / "build.sh"
        build.write_text("#!/bin/sh\n")
        build.chmod(0o755)
        (tmp_path / "mutated.py").write_text("x = 1\n")
        (tmp_path / "test_named.py").write_text(test_file)
        if conftest:
            (tmp_path / "conftest.py").write_text(conftest)
        (tmp_path / "sim" / "mutants" / "1_a.sh").write_text("".join(
            "mutate m%d mutated.py 'x = 1' 'x = 2' test_named.py::%s\n" % (i, t) for i, t in enumerate(ids)))
        r = subprocess.run(["sh", "sim/mutate.sh", "--dry"], cwd=tmp_path, capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr
    return go


def test_every_test_there_passes(dry):
    code, out = dry(["test_there"])
    assert code == 0 and "DRY CHECK: every mutant target and test exists" in out, out


def test_a_missing_test_id_is_named(dry):
    code, out = dry(["test_there", "test_gone"])
    assert code == 1 and "test_named.py::test_gone" in out and "TEST ID MISSING" in out, out
    assert "COLLECTION FAILED" not in out


def test_an_import_error_is_shown_with_its_file_and_not_called_a_missing_id(dry):
    code, out = dry(["test_there"], 'open("no-such-file")\n' + GOOD)
    assert code == 1 and "COLLECTION FAILED" in out, out
    assert "FileNotFoundError" in out and "no-such-file" in out and "ERROR collecting test_named.py" in out, out
    assert "TEST ID MISSING" not in out, out


def test_a_syntax_error_is_shown(dry):
    code, out = dry(["test_there"], "def broken(:\n")
    assert code == 1 and "COLLECTION FAILED" in out and "SyntaxError" in out, out


def test_a_failure_of_another_kind_shows_the_end_of_pytests_output(dry):
    code, out = dry(["test_there"], conftest="def pytest_configure():\n    raise RuntimeError('pytest did not start')\n")
    assert code == 1 and "COLLECTION FAILED: pytest" in out and "RuntimeError: pytest did not start" in out, out
