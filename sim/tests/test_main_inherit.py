"""ci/main_inherit.py: a push to main inherits its pull request's run only for the same tree (Issue #57)."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "ci"))
import main_inherit  # noqa: E402

D = main_inherit.decide


def test_same_tree_gives_the_subset():
    assert D("push", True, "t1", "t1", True) == "subset"


def test_a_different_tree_gives_the_full_set():
    assert D("push", True, "t1", "t2", True) == "full"


def test_no_pull_request_gives_the_full_set():
    assert D("push", True, None, "t1", True) == "full"
    assert D("push", True, "", "t1", True) == "full"


def test_an_api_error_gives_the_full_set():
    assert D("push", True, "t1", "t1", False) == "full"


def test_github_com_gives_the_full_set():
    assert D("push", False, "t1", "t1", True) == "full"


def test_other_events_are_unaffected():
    assert D("pull_request", True, "t1", "t1", True) == "full"
    assert D("workflow_dispatch", True, "t1", "t1", True) == "full"


def test_main_prints_false_when_the_lookup_fails(capsys, monkeypatch):
    def boom(*a):
        raise OSError("down")
    monkeypatch.setattr(main_inherit, "lookup", boom)
    main_inherit.main(["x", "push", "https://forge.example", "o/r", "abc"])
    assert capsys.readouterr().out.strip() == "inherited=false"


def test_main_prints_true_for_the_same_tree(capsys, monkeypatch):
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, "headsha"))
    monkeypatch.setattr(main_inherit, "git", lambda *a: "tree1")
    main_inherit.main(["x", "push", "https://forge.example", "o/r", "abc"])
    assert capsys.readouterr().out.strip() == "inherited=true"
