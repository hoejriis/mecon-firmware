"""ci/main_inherit.py: a push to main inherits its pull request's run only for the same tree (Issue #57)."""
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "ci"))
import main_inherit  # noqa: E402
import sim_plan  # noqa: E402

D = main_inherit.decide


def test_same_tree_gives_the_subset():
    assert D("push", True, "t1", "t1", True) == "subset"


def test_a_different_tree_gives_a_scoped_run():
    assert D("push", True, "t1", "t2", True) == "scoped"


def test_a_different_tree_is_scoped_only_after_every_other_check():
    assert D("pull_request", True, "t1", "t2", True) == "full"
    assert D("schedule", True, "t1", "t2", True) == "full"
    assert D("push", False, "t1", "t2", True) == "full"
    assert D("push", True, "t1", "t2", False) == "full"
    assert D("push", True, "t1", "t2", True, "failure") == "full"
    assert D("push", True, "t1", "t2", True, None) == "full"
    assert D("push", True, "t1", "t2", True, "success", False) == "full"
    assert D("push", True, "t1", "t2", True, "success", True, "failure") == "full"
    assert D("push", True, None, "t2", True) == "full"


def test_no_pull_request_gives_the_full_set():
    assert D("push", True, None, "t1", True) == "full"
    assert D("push", True, "", "t1", True) == "full"
    assert D("push", True, None, None, True) == "full"   # two unreadable trees are not the same tree
    assert D("push", True, "", "", True) == "full"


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
    assert "**full set**, because the gate on main's previous commit is failure, not success" in err


def test_the_push_after_a_main_run_not_finished_or_not_found_runs_the_full_set(monkeypatch, capsys):
    # its verdict may still be red, and this push would then turn main green without the job that failed
    for rows in (_rows("pending"), [], _rows("success", context=main_inherit.GATE_CONTEXT)):
        _forge(monkeypatch, rows)
        assert _inherited(capsys)[0] == "inherited=false", rows


def test_the_push_after_a_green_main_still_inherits_and_a_rerun_that_passed_counts_as_green(monkeypatch, capsys):
    for rows in (_rows("success"), _rows("failure", "success")):
        _forge(monkeypatch, rows)
        assert _inherited(capsys)[0] == "inherited=true", rows


def test_a_previous_main_run_that_cannot_be_read_gives_the_full_set(monkeypatch, capsys):
    _forge(monkeypatch, _rows("success"))

    def down(*a):
        raise OSError("down")
    monkeypatch.setattr(main_inherit, "parent_gate_state", down)
    out, err = _inherited(capsys)
    assert out == "inherited=false" and "no usable previous main run: OSError" in err


# ---- the reason, in the log and the run summary (Issue #170)


def _run(monkeypatch, tmp_path, event="push", server="https://forge.example", state="success", merge="abc", trees=("t", "t"),
         parent="success"):
    summary = tmp_path / "summary.md"
    summary.write_text("")
    monkeypatch.setenv("GITHUB_STEP_SUMMARY", str(summary))
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, "0123456789abcdef", merge))
    monkeypatch.setattr(main_inherit, "gate_state", lambda *a: state)
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: parent)
    monkeypatch.setattr(main_inherit, "tree_of", lambda *a: trees[0])
    monkeypatch.setattr(main_inherit, "git", lambda *a: trees[1])
    main_inherit.main(["x", event, server, "o/r", "abc"])
    return summary.read_text()


def test_the_summary_says_why_a_push_runs_the_subset(monkeypatch, tmp_path):
    assert _run(monkeypatch, tmp_path) == (
        "Main run: **gate subset**, because the pull request's run passed on this exact tree, and "
        "main's previous gate passed "
        "(pull request 7, head 01234567).\n")


def test_the_summary_says_why_a_push_runs_the_full_set(monkeypatch, tmp_path):
    for kw, why in (({"state": "failure"}, "is failure, not success"),
                    ({"state": None}, "is missing, not success"),
                    ({"parent": "failure"}, "main's previous commit is failure, not success"),
                    ({"parent": None}, "main's previous commit is missing, not success"),
                    ({"merge": "other"}, "not the pull request's merge commit"),
                    ({"server": "https://github.com"}, "not on the forge")):
        text = _run(monkeypatch, tmp_path, **kw)
        assert text.startswith("Main run: **full set**, because ") and why in text, (kw, text)


def test_the_summary_names_a_failed_lookup(monkeypatch, tmp_path):
    summary = tmp_path / "s.md"
    monkeypatch.setenv("GITHUB_STEP_SUMMARY", str(summary))

    def boom(*a):
        raise OSError("down")
    monkeypatch.setattr(main_inherit, "lookup", boom)
    main_inherit.main(["x", "push", "https://forge.example", "o/r", "abc"])
    assert summary.read_text() == "Main run: **full set**, because no usable pull request: OSError.\n"


def test_a_pull_request_writes_no_summary_line(monkeypatch, tmp_path):
    assert _run(monkeypatch, tmp_path, event="pull_request") == ""


def test_an_unwritable_summary_does_not_change_the_decision(monkeypatch, tmp_path, capsys):
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, "headsha", "abc"))
    monkeypatch.setattr(main_inherit, "gate_state", lambda *a: "success")
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: "success")
    monkeypatch.setattr(main_inherit, "git", lambda *a: "tree1")
    monkeypatch.setenv("GITHUB_STEP_SUMMARY", str(tmp_path / "no" / "such" / "dir"))
    main_inherit.main(["x", "push", "https://forge.example", "o/r", "abc"])
    assert capsys.readouterr().out.strip() == "inherited=true"


# ---- a scoped push: the union of what main brought and the pull request's own change


def _repo(tmp_path, monkeypatch, squash=True):
    """A branch, main moving under it, then its merge. Returns (head, sha of the merge)."""
    monkeypatch.chdir(tmp_path)

    def git(*a):
        return subprocess.check_output(("git", "-c", "user.name=t", "-c", "user.email=t@example.invalid",
                                        "-c", "commit.gpgsign=false") + a, text=True).strip()

    def commit(name, text):
        os.makedirs(os.path.dirname(name) or ".", exist_ok=True)
        with open(name, "w") as f:
            f.write(text)
        git("add", name)
        git("commit", "-q", "-m", name)

    git("init", "-q", "-b", "main")
    commit(main_inherit.BUDGET, "a 1 1\n")
    commit("old.cpp", "moved\n")
    git("checkout", "-q", "-b", "pr")
    commit("src/first.cpp", "1\n")
    commit(main_inherit.BUDGET, "a 2 1\n")
    head = git("rev-parse", "HEAD")
    git("checkout", "-q", "main")
    git("mv", "old.cpp", "new.cpp")
    git("commit", "-q", "-m", "moved")
    commit("lib/brought.h", "2\n")
    if squash:
        git("merge", "-q", "--squash", "pr")
        git("commit", "-q", "-m", "squash")
    else:   # one commit on main for each of the branch's
        git("cherry-pick", head + "~1", head)
    return head, git("rev-parse", "HEAD")


UNION = [main_inherit.BUDGET, "lib/brought.h", "new.cpp", "old.cpp", "src/first.cpp"]


def test_the_union_is_what_main_brought_and_the_pull_requests_own_change(tmp_path, monkeypatch):
    head, sha = _repo(tmp_path, monkeypatch)
    assert main_inherit.moved_files(head, sha) == UNION


def test_a_git_failure_gives_no_union(tmp_path, monkeypatch):
    head, sha = _repo(tmp_path, monkeypatch)
    assert main_inherit.moved_files("0" * 40, sha) is None
    assert main_inherit.moved_files(head, "0" * 40) is None


def test_a_merge_of_several_commits_gives_no_union(tmp_path, monkeypatch):
    head, sha = _repo(tmp_path, monkeypatch, squash=False)
    assert main_inherit.moved_files(head, sha) is None


def _scope(monkeypatch, capsys, head, sha, state="success", parent="success"):
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, head, sha))
    monkeypatch.setattr(main_inherit, "gate_state", lambda *a: state)
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: parent)
    monkeypatch.delenv("GITHUB_STEP_SUMMARY", raising=False)
    main_inherit.main(["x", "scope", "push", "https://forge.example", "o/r", sha])
    return capsys.readouterr()


def test_the_scope_mode_writes_the_planners_inputs(tmp_path, monkeypatch, capsys):
    head, sha = _repo(tmp_path, monkeypatch)
    got = _scope(monkeypatch, capsys, head, sha)
    assert got.out == "scope=scoped\n"
    assert got.err.startswith("Main run: **scoped run**, because main moved") and got.err.endswith(", 5 changed files.\n")
    assert (tmp_path / "changed.txt").read_text().split() == UNION
    assert (tmp_path / "budget-base.txt").read_text() == "a 1 1\n"     # main before the merge
    assert (tmp_path / "budget-base-2.txt").read_text() == "a 2 1\n"   # the pull request's head


def test_the_scope_mode_is_full_without_a_passed_gate_and_writes_nothing(tmp_path, monkeypatch, capsys):
    head, sha = _repo(tmp_path, monkeypatch)
    assert _scope(monkeypatch, capsys, head, sha, state="failure").out == "scope=full\n"
    assert not (tmp_path / "changed.txt").exists()


def test_the_scope_mode_is_full_after_main_commits_none_of_which_passed(tmp_path, monkeypatch, capsys):
    # Issue #211: a job that failed on main may not be in the plan of this push's own files
    head, sha = _repo(tmp_path, monkeypatch)
    monkeypatch.setattr(main_inherit, "all_statuses", lambda *a: [])
    for parent in ("failure", "pending", None):
        got = _scope(monkeypatch, capsys, head, sha, parent=parent)
        assert got.out == "scope=full\n" and "main's previous commit" in got.err, parent
    assert not (tmp_path / "changed.txt").exists()


def test_the_scope_mode_is_full_when_the_files_cannot_be_listed(tmp_path, monkeypatch, capsys):
    head, sha = _repo(tmp_path, monkeypatch)
    monkeypatch.setattr(main_inherit, "moved_files", lambda *a: None)
    got = _scope(monkeypatch, capsys, head, sha)
    assert got.out == "scope=full\n" and "could not be listed" in got.err


def test_the_scope_mode_is_full_when_a_budget_cannot_be_read(tmp_path, monkeypatch, capsys):
    head, sha = _repo(tmp_path, monkeypatch)
    monkeypatch.setattr(main_inherit, "BUDGET", "ci/no-such-file")
    assert _scope(monkeypatch, capsys, head, sha).out == "scope=full\n"


def test_the_old_mode_does_not_inherit_a_scoped_push_and_writes_no_files(tmp_path, monkeypatch, capsys):
    head, sha = _repo(tmp_path, monkeypatch)
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, head, sha))
    monkeypatch.setattr(main_inherit, "gate_state", lambda *a: "success")
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: "success")
    main_inherit.main(["x", "push", "https://forge.example", "o/r", sha])
    assert capsys.readouterr().out == "inherited=false\n"
    assert not (tmp_path / "changed.txt").exists()


# ---- after a main run that did not pass: scoped from the last commit that did (Issue #264)


def _main_history(tmp_path, monkeypatch, states, budget=None, moved=False):
    """A pull request merged on top of main commits: states[i] is the main gate of the i-th commit after the base commit
    (None: no status), oldest first; the base commit's gate passed. Commit i adds sim/tests/test_red<i>.py (and, with
    `budget`, rewrites the size budget). With `moved`, then a red squash of a second pull request that branched before
    the last of those commits. Returns (head, sha of the merge, {commit: its status rows}, {commit: its pull request})."""
    monkeypatch.chdir(tmp_path)

    def git(*a):
        return subprocess.check_output(("git", "-c", "user.name=t", "-c", "user.email=t@example.invalid",
                                        "-c", "commit.gpgsign=false") + a, text=True).strip()

    def commit(name, text):
        os.makedirs(os.path.dirname(name) or ".", exist_ok=True)
        with open(name, "w") as f:
            f.write(text)
        git("add", name)
        git("commit", "-q", "-m", name)
        return git("rev-parse", "HEAD")

    git("init", "-q", "-b", "main")
    rows = {commit(main_inherit.BUDGET, "a 1 1\n"): _rows("success")}
    for i, state in enumerate(states):
        if budget and i == 0:
            commit_id = commit(main_inherit.BUDGET, budget)
        else:
            commit_id = commit("sim/tests/test_red%d.py" % i, "%d\n" % i)
        rows[commit_id] = _rows(state) if state else []
    pulls = {}
    if moved:
        git("checkout", "-q", "-b", "other", "HEAD^")
        other = commit("sim/tests/test_other_pr.py", "1\n")
        git("checkout", "-q", "main")
        git("merge", "-q", "--squash", "other")
        git("commit", "-q", "-m", "other")
        merged = git("rev-parse", "HEAD")
        rows[merged], pulls[merged] = _rows("failure"), (5, other, merged)
    git("checkout", "-q", "-b", "pr")
    head = commit("sim/tests/test_own.py", "1\n")
    git("checkout", "-q", "main")
    git("merge", "-q", "--squash", "pr")
    git("commit", "-q", "-m", "squash")
    return head, git("rev-parse", "HEAD"), rows, pulls


def _walk(tmp_path, monkeypatch, capsys, states, budget=None, boom=None, moved=False, pull_of=None):
    """A commit of `states` is its own pull request's head and merge commit; `pull_of(commit)` overrides the lookup."""
    head, sha, rows, pulls = _main_history(tmp_path, monkeypatch, states, budget, moved)
    rows[head] = _rows("success", context=main_inherit.GATE_CONTEXT)
    read = []

    def statuses(s, r, commit, t):
        read.append(commit)
        if boom is not None and len(read) > boom:
            raise OSError("down")
        return rows.get(commit, [])
    def lookup(s, r, commit, t):
        if commit == sha:
            return 7, head, sha
        return pull_of(commit) if pull_of else pulls.get(commit, (1, commit, commit))
    monkeypatch.setattr(main_inherit, "lookup", lookup)
    monkeypatch.setattr(main_inherit, "all_statuses", statuses)
    monkeypatch.delenv("GITHUB_STEP_SUMMARY", raising=False)
    main_inherit.main(["x", "scope", "push", "https://forge.example", "o/r", sha])
    return capsys.readouterr()


def _changed(tmp_path):
    return (tmp_path / "changed.txt").read_text().split()


def test_a_red_parent_is_scoped_over_its_files_and_this_commits(tmp_path, monkeypatch, capsys):
    got = _walk(tmp_path, monkeypatch, capsys, ["failure"])
    assert got.out == "scope=scoped\n", got.err
    assert "previous commit is failure, not success: the plan covers every commit since" in got.err
    assert _changed(tmp_path) == ["sim/tests/test_own.py", "sim/tests/test_red0.py"]
    # the parent's failing area is in the simulator plan
    picked = sim_plan.plan(_changed(tmp_path), {"sim/tests/test_red0.py": "", "sim/tests/test_other.py": ""})
    assert "sim/tests/test_red0.py" in picked and "sim/tests/test_other.py" not in picked


def test_a_pending_parent_is_scoped_from_the_passed_grandparent(tmp_path, monkeypatch, capsys):
    got = _walk(tmp_path, monkeypatch, capsys, ["success", "pending"])
    assert got.out == "scope=scoped\n", got.err
    assert _changed(tmp_path) == ["sim/tests/test_own.py", "sim/tests/test_red1.py"]


def test_every_commit_since_the_passed_one_is_in_the_union(tmp_path, monkeypatch, capsys):
    got = _walk(tmp_path, monkeypatch, capsys, ["success", "failure", None, "pending", "cancelled"])
    assert got.out == "scope=scoped\n", got.err
    assert _changed(tmp_path) == ["sim/tests/test_own.py"] + ["sim/tests/test_red%d.py" % i for i in (1, 2, 3, 4)]


def test_the_oldest_commit_within_the_bound_still_counts(tmp_path, monkeypatch, capsys):
    got = _walk(tmp_path, monkeypatch, capsys, ["failure"] * 9)   # the base commit is the tenth back
    assert got.out == "scope=scoped\n", got.err
    assert len(_changed(tmp_path)) == 10


def test_no_passed_commit_within_the_bound_is_full(tmp_path, monkeypatch, capsys):
    got = _walk(tmp_path, monkeypatch, capsys, ["failure"] * 10)   # the base commit is the eleventh back
    assert got.out == "scope=full\n"
    assert "no commit of main within 10 passed" in got.err
    assert not (tmp_path / "changed.txt").exists()


def test_an_api_error_in_the_walk_is_full(tmp_path, monkeypatch, capsys):
    got = _walk(tmp_path, monkeypatch, capsys, ["success", "failure"], boom=2)   # the head and the parent are read
    assert got.out == "scope=full\n"
    assert "no usable previous main run: OSError" in got.err
    assert not (tmp_path / "changed.txt").exists()


def test_a_passed_parent_reads_no_further_back(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(main_inherit, "last_passed", lambda *a: 1 / 0)
    assert _walk(tmp_path, monkeypatch, capsys, ["failure", "success"]).out == "scope=subset\n"


def test_a_budget_row_changed_by_a_red_commit_is_compared_with_the_passed_one(tmp_path, monkeypatch, capsys):
    got = _walk(tmp_path, monkeypatch, capsys, ["failure"], budget="a 2 1\n")
    assert got.out == "scope=scoped\n", got.err
    assert main_inherit.BUDGET in _changed(tmp_path)
    assert (tmp_path / "budget-base.txt").read_text() == "a 1 1\n"


def test_what_main_brought_under_a_walked_pull_request_is_planned(tmp_path, monkeypatch, capsys):
    # the red commit's own run covered the passed commit's file too: main moved under its pull request
    got = _walk(tmp_path, monkeypatch, capsys, ["success"], moved=True)
    assert got.out == "scope=scoped\n", got.err
    assert _changed(tmp_path) == ["sim/tests/test_other_pr.py", "sim/tests/test_own.py", "sim/tests/test_red0.py"]


def test_a_walked_commit_without_a_pull_request_is_full(tmp_path, monkeypatch, capsys):
    def missing(commit):
        raise OSError("404")

    for i, (pull_of, error) in enumerate(((missing, "OSError"), (lambda c: (1, c, "other"), "LookupError"))):
        (tmp_path / str(i)).mkdir()
        got = _walk(tmp_path / str(i), monkeypatch, capsys, ["failure"], pull_of=pull_of)
        assert got.out == "scope=full\n"
        assert "no usable list of changed files: %s" % error in got.err
        assert not (tmp_path / str(i) / "changed.txt").exists()


def test_a_walked_pull_request_head_that_cannot_be_fetched_is_full(tmp_path, monkeypatch, capsys):
    got = _walk(tmp_path, monkeypatch, capsys, ["failure"], pull_of=lambda c: (1, "0" * 40, c))
    assert got.out == "scope=full\n" and "no usable list of changed files" in got.err
