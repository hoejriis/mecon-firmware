"""ci/upstream_check.py: every upstream file changed here has a row in docs/UPSTREAM_DELTA.md (Issue #175)."""
import os
import subprocess
import sys

import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "ci"))
import upstream_check as uc  # noqa: E402

KNOWN = {"src/Mesh.h", "src/Mesh.cpp", "src/ui/a/Task.cpp", "src/ui/b/Task.cpp", "src/ui/b/Task.h", "src/ui/My.h",
         "app/MyMesh.h", "app/main.cpp", "app/iface.h", "platformio.ini", ".gitignore"}


def register(*cells, after=""):
    return "x\n\n| Path | Change | Why |\n|---|---|---|\n" + "".join("| %s | c | w |\n" % c for c in cells) + "\n" + after


def names(cell):
    return [paths for _, paths in uc.resolve(cell, KNOWN)]


@pytest.mark.parametrize("cell, want", [
    ("`src/Mesh.h`, `Mesh.cpp`", [["src/Mesh.h"], ["src/Mesh.cpp"]]),
    ("`src/Mesh.h`/`.cpp`", [["src/Mesh.h"], ["src/Mesh.cpp"]]),
    ("`src/Mesh.*`", [["src/Mesh.cpp", "src/Mesh.h"]]),
    ("`src/ui/a/Task.cpp`, `b/Task.cpp`, `Task.h`", [["src/ui/a/Task.cpp"], ["src/ui/b/Task.cpp"], ["src/ui/b/Task.h"]]),
    ("`app/`", [["app/MyMesh.h", "app/iface.h", "app/main.cpp"]]),
    ("`src/ui/*.h`", [["src/ui/My.h"]]),                      # one name, not the directories below
    ("`src/Mesh.cpp` (`loop()`, `app/main.cpp` (old))", [["src/Mesh.cpp"]]),
    ("`.gitignore`", [[".gitignore"]]),
    ("`src/Mesh.h`, `main.cpp`", [["src/Mesh.h"], []])])      # not in that directory nor above it: written in full instead
def test_a_path_is_read_in_full_or_short_for_the_one_before_it(cell, want):
    assert names(cell) == want


def test_a_changed_or_removed_upstream_file_without_a_row_is_named():
    changes = {"src/Mesh.h": "M", "src/Mesh.cpp": "M", "app/main.cpp": "D", "app/iface.h": "A"}
    bad = uc.check(register("`src/Mesh.h`"), changes, KNOWN)
    assert len(bad) == 2
    assert bad[0].startswith("app/main.cpp is removed here and has no row") and bad[1].startswith("src/Mesh.cpp is changed here")
    assert uc.check(register("`src/Mesh.*`", "`app/main.cpp`"), changes, KNOWN) == []


def test_a_row_that_outlived_its_change_and_one_that_names_nothing_fail():
    bad = uc.check(register("`src/Mesh.h`", "`src/Gone.h`"), {}, KNOWN)
    assert len(bad) == 2 and "src/Mesh.h is registered, but is the same as upstream" in bad[0] and "`src/Gone.h` names no file" in bad[1]
    # a directory or a pattern may hold unchanged files as well
    assert uc.check(register("`src/ui/`"), {"src/ui/My.h": "M"}, KNOWN) == []


def test_a_row_cut_off_from_the_table_does_not_count():
    text = register("`src/Mesh.h`", after="| `src/Mesh.cpp` | c | w |\n\n| Other | table |\n|---|---|\n| `app/main.cpp` | x |\n")
    bad = uc.check(text, {"src/Mesh.h": "M", "src/Mesh.cpp": "M"}, KNOWN)
    assert len(bad) == 2 and "cut off from its table: `src/Mesh.cpp`" in bad[0] and "src/Mesh.cpp is changed here" in bad[1]


def test_the_counts_are_of_the_code_and_show_what_the_pull_request_moved():
    now = uc.counts({"src/a": "M", "src/b": "A", "platformio.ini": "M", "docs/x.md": "M", "variants/q": "D"})
    assert now == {"M": 2, "D": 1, "A": 1}
    text = uc.summary(now, {"M": 1, "D": 1, "A": 4})
    assert "changed | 2 (+1) |" in text and "removed | 1 |" in text and "own files | 1 (-3) |" in text
    assert "(" not in uc.summary(now)


@pytest.fixture
def repo(tmp_path, monkeypatch):
    """A fork: an upstream commit, then this project's commit with a change to src/a.h and its row."""
    def git(*a):
        return subprocess.run(("git", "-c", "user.name=t", "-c", "user.email=t@example.test") + a, cwd=tmp_path, check=True,
                              capture_output=True, text=True).stdout.strip()

    def commit(**files):
        for name, text in files.items():
            path = tmp_path / {"a": "src/a.h", "b": "src/b.h", "new": "src/new.h", "reg": uc.REGISTER}[name]
            path.parent.mkdir(exist_ok=True)
            path.write_text(text)
        git("add", "-A")
        git("commit", "-qm", "x")
        return git("rev-parse", "HEAD")
    git("init", "-q")
    up = commit(a="1\n", b="1\n")
    fork = commit(a="2\n", reg="(upstream commit `%s`)\n" % up + register("`src/a.h`"))
    monkeypatch.chdir(tmp_path)
    monkeypatch.setenv("GITHUB_STEP_SUMMARY", str(tmp_path / "summary.md"))
    return commit, fork, tmp_path / "summary.md", git


def test_a_pull_request_that_edits_an_upstream_file_without_a_row_fails_with_the_file_named(repo, capsys):
    commit, fork, summary, git = repo
    assert uc.main([]) == 0
    commit(b="2\n", new="n\n")
    capsys.readouterr()
    assert uc.main(["--base", fork]) == 1
    out = capsys.readouterr().out
    assert "::error::src/b.h is changed here and has no row" in out and "src/new.h" not in out
    text = summary.read_text()
    assert "changed | 2 (+1) |" in text and "own files | 1 (+1) |" in text and "- src/b.h is changed here" in text


def test_a_pin_that_is_not_an_ancestor_or_is_missing_stops_the_check(repo):
    commit, _, _, git = repo
    commit(reg="(upstream commit `%s`)\n" % ("0" * 40))
    with pytest.raises(SystemExit, match="not an ancestor"):
        uc.main([])
    commit(reg="no pin\n")
    with pytest.raises(SystemExit, match="no pinned upstream commit"):
        uc.main([])
