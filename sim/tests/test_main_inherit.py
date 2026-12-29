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
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, "headsha", "abc"))
    monkeypatch.setattr(main_inherit, "gate_state", lambda *a: "success")
    monkeypatch.setattr(main_inherit, "git", lambda *a: "tree1")
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: "success")
    main_inherit.main(["x", "push", "https://forge.example", "o/r", "abc"])
    assert capsys.readouterr().out.strip() == "inherited=true"


def test_only_a_passed_gate_on_the_head_gives_the_subset():
    for state in ("failure", "error", "pending", "warning", None, ""):
        assert D("push", True, "t1", "t1", True, state) == "full", state
    assert D("push", True, "t1", "t1", True, "success") == "subset"


def test_a_push_that_is_not_the_merge_commit_gives_the_full_set():
    assert D("push", True, "t1", "t1", True, "success", False) == "full"


def test_the_newest_gate_row_wins_and_other_contexts_are_ignored():
    G = main_inherit.GATE_CONTEXT
    rows = [
        {"id": 1, "context": G, "status": "failure", "updated_at": "2026-12-17T07:00:00Z"},
        {"id": 3, "context": G, "status": "success", "updated_at": "2026-12-17T07:30:00Z"},
        {"id": 4, "context": "CI / gate (push)", "status": "failure", "updated_at": "2026-12-17T08:00:00Z"},
    ]
    assert main_inherit.newest_gate_state(rows) == "success"
    rows.append({"id": 5, "context": G, "status": "pending", "updated_at": "2026-12-17T07:45:00Z"})
    assert main_inherit.newest_gate_state(rows) == "pending"
    assert main_inherit.newest_gate_state([{"context": "other", "status": "success"}]) is None
    assert main_inherit.newest_gate_state([{"context": G, "state": "success"}]) == "success"


def _main_with(monkeypatch, capsys, state, merge_sha="abc"):
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, "headsha", merge_sha))
    monkeypatch.setattr(main_inherit, "gate_state", lambda *a: state)
    monkeypatch.setattr(main_inherit, "git", lambda *a: "tree1")
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: "success")
    main_inherit.main(["x", "push", "https://forge.example", "o/r", "abc"])
    return capsys.readouterr().out.strip()


def test_main_runs_the_full_set_for_a_failed_pending_or_missing_gate(capsys, monkeypatch):
    for state in ("failure", "pending", None):
        assert _main_with(monkeypatch, capsys, state) == "inherited=false", state


def test_main_runs_the_full_set_when_the_push_is_not_the_merge_commit(capsys, monkeypatch):
    assert _main_with(monkeypatch, capsys, "success", merge_sha="other") == "inherited=false"


def test_main_runs_the_full_set_when_the_status_api_fails(capsys, monkeypatch):
    def boom(*a):
        raise OSError("down")
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, "headsha", "abc"))
    monkeypatch.setattr(main_inherit, "gate_state", boom)
    monkeypatch.setattr(main_inherit, "git", lambda *a: "tree1")
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: "success")
    main_inherit.main(["x", "push", "https://forge.example", "o/r", "abc"])
    assert capsys.readouterr().out.strip() == "inherited=false"


def test_a_missing_head_is_fetched_from_the_pull_request_ref(monkeypatch):
    import subprocess
    calls, have = [], {"head": False}

    def git(*a):
        calls.append(a)
        if a[0] == "fetch":
            have["head"] = True
            return ""
        if not have["head"]:
            raise subprocess.CalledProcessError(128, "git")
        return "tree1"
    monkeypatch.setattr(main_inherit, "git", git)
    assert main_inherit.tree_of("headsha", 7) == "tree1"
    assert ("fetch", "--no-tags", "origin", "refs/pull/7/head") in calls


# ---- the first main run after a red one (Issue #211)


def test_only_a_passed_main_run_of_the_previous_commit_gives_the_subset():
    for parent in ("failure", "error", "cancelled", "pending", "warning", None, ""):
        assert D("push", True, "t1", "t1", True, "success", True, parent) == "full", parent
    assert D("push", True, "t1", "t1", True, "success", True, "success") == "subset"


def _forge(monkeypatch, parent_rows):
    """A push that inherits by every other rule: only the statuses of the previous commit on main vary."""
    head = [{"id": 1, "context": main_inherit.GATE_CONTEXT, "status": "success"}]
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (208, "headsha", "abc"))
    monkeypatch.setattr(main_inherit, "all_statuses", lambda s, r, sha, t: {"headsha": head, "parentsha": parent_rows}[sha])
    monkeypatch.setattr(main_inherit, "git", lambda *a: "parentsha" if a[-1] == "HEAD^1" else "tree1")


def _rows(*states, context=main_inherit.MAIN_GATE_CONTEXT):
    return [{"id": i, "context": context, "status": s} for i, s in enumerate(states)]


def _inherited(capsys):
    main_inherit.main(["x", "push", "https://forge.example", "o/r", "abc"])
    out = capsys.readouterr()
    return out.out.strip(), out.err


def test_the_push_after_a_red_main_runs_the_full_set(monkeypatch, capsys):
    _forge(monkeypatch, _rows("pending", "failure"))
    out, err = _inherited(capsys)
    assert out == "inherited=false"
    assert "previous main gate failure: full set" in err


def test_the_push_after_a_main_run_not_finished_or_not_found_runs_the_full_set(monkeypatch, capsys):
    # its verdict may still be red, and this push would then turn main green without the job that failed
    for rows in (_rows("pending"), [], _rows("success", context=main_inherit.GATE_CONTEXT)):
        _forge(monkeypatch, rows)
        assert _inherited(capsys)[0] == "inherited=false", rows


def test_the_push_after_a_green_main_still_inherits_and_a_rerun_that_passed_counts_as_green(monkeypatch, capsys):
    for rows in (_rows("success"), _rows("failure", "success")):
        _forge(monkeypatch, rows)
        assert _inherited(capsys)[0] == "inherited=true", rows
