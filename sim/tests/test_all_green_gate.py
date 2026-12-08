"""ci/all_green_gate.py's verdict (.github/workflows/all-green.yml): green only when every other check run and workflow run on
the head commit finished as success, skipped or neutral; the latest of each name counts; the gate itself never counts."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "ci"))
import all_green_gate as all_green  # noqa: E402

GATE_PATH = ".github/workflows/all-green.yml"


def chk(i, name, status="completed", conclusion="success"):
    return {"id": i, "name": name, "status": status, "conclusion": conclusion}


def run(i, wf, name, status="completed", conclusion="success", path=None):
    return {"id": i, "workflow_id": wf, "name": name, "status": status, "conclusion": conclusion,
            "path": path or ".github/workflows/w%d.yml" % wf}


def test_green_when_all_passed_or_skipped():
    done, red, _ = all_green.verdict([chk(1, "sim (1)"), chk(2, "memory", conclusion="skipped"), chk(3, "layout", conclusion="neutral")],
                                     [run(10, 1, "Simulated boards")])
    assert done and red == []
    assert all_green.outcome(done, red, [])[:2] == ("completed", "success")


def test_nothing_else_runs_is_green():
    done, red, lines = all_green.verdict([], [])
    assert done and red == [] and lines == ["0 checks, 0 workflows"]


def test_red_on_one_failure():
    done, red, _ = all_green.verdict([chk(1, "sim (1)"), chk(2, "memory", conclusion="failure")], [run(10, 1, "Simulated boards")])
    assert red == ["check memory: failure"]
    status, conclusion, _, summary = all_green.outcome(done, red, [])
    assert (status, conclusion) == ("completed", "failure") and "check memory: failure" in summary
    _, red, _ = all_green.verdict([chk(1, "x", conclusion="cancelled")], [])
    assert red, "cancelled is not green"


def test_waits_while_anything_runs():
    done, red, _ = all_green.verdict([chk(1, "sim (1)", "in_progress", None)], [run(10, 1, "Simulated boards", "queued", None)])
    assert not done and red == []
    done, _, _ = all_green.verdict([chk(1, "sim (1)", "in_progress", None)], [run(10, 1, "Simulated boards")])
    assert not done, "a check still running holds it, even when its workflow reads completed"
    done, _, _ = all_green.verdict([chk(1, "sim (1)")], [run(10, 1, "Simulated boards", "in_progress", None)])
    assert not done, "a workflow still running holds it"
    assert all_green.outcome(False, [], [])[:2] == ("in_progress", None)


def test_red_wins_over_still_running():
    done, red, _ = all_green.verdict([chk(1, "a", conclusion="failure"), chk(2, "b", "in_progress", None)], [])
    assert not done and red == ["check a: failure"]
    assert all_green.outcome(done, red, [])[:2] == ("completed", "failure"), "the first red one ends it, no waiting"


def test_a_rerun_that_succeeded_replaces_the_earlier_failure():
    checks = [chk(1, "sim (1)", conclusion="failure"), chk(5, "sim (1)")]
    runs = [run(10, 1, "Simulated boards", conclusion="failure"), run(11, 1, "Simulated boards")]
    done, red, _ = all_green.verdict(checks, runs)
    assert done and red == [], red
    # and the other way round: a rerun that failed after a success is red
    done, red, _ = all_green.verdict([chk(1, "a"), chk(2, "a", conclusion="failure")], [])
    assert red == ["check a: failure"]


def test_the_gate_itself_never_counts():
    checks = [chk(1, "sim (1)"), chk(2, "all-green", "in_progress", None), chk(3, "all-green-gate", "in_progress", None)]
    runs = [run(10, 1, "Simulated boards"), run(800, 9, "ci", conclusion="cancelled", path=GATE_PATH),
            run(801, 9, "ci", "in_progress", None, path=GATE_PATH + "@refs/pull/7/merge")]
    done, red, lines = all_green.verdict(checks, runs)
    assert done and red == [], red
    assert lines == ["1 checks, 1 workflows"]


def test_a_workflow_that_failed_before_any_job_is_red():
    _, red, _ = all_green.verdict([], [run(10, 1, "Target boards", conclusion="startup_failure")])
    assert red == ["workflow Target boards: startup_failure"]


def test_a_pass_waits_until_the_oldest_run_has_settled():
    run = {"created_at": "2026-12-07T21:00:00Z", "path": ".github/workflows/unit.yml"}
    gate = {"created_at": "2026-12-07T20:00:00Z", "path": ".github/workflows/all-green.yml"}
    t0 = 1796677200.0   # 2026-12-07T21:00:00Z
    assert all_green.settle_wait([run], t0 + 30) == 60
    assert all_green.settle_wait([run, gate], t0 + 30) == 60   # the gate's own older run does not count
    assert all_green.settle_wait([run], t0 + 90) == 0
    assert all_green.settle_wait([run], t0 + 500) == 0
    assert all_green.settle_wait([], t0) == 0


def test_every_verdict_is_a_new_check_run_never_an_edit(monkeypatch):
    calls = []
    monkeypatch.setattr(all_green, "api", lambda method, path, body=None: calls.append((method, path, body)) or {})
    monkeypatch.setattr(all_green, "pages", lambda *a: [{"id": 5, "name": "all-green", "status": "in_progress",
                                                         "app": {"id": all_green.ACTIONS_APP_ID}}])
    all_green.write("o/r", "abc", "in_progress", None, "Waiting", "s")
    all_green.write("o/r", "abc", "completed", "success", "All checks passed", "s")
    assert [(m, p) for m, p, _ in calls] == [("POST", "/repos/o/r/check-runs")] * 2
    assert calls[0][2] == {"name": "all-green", "head_sha": "abc", "status": "in_progress",
                           "output": {"title": "Waiting", "summary": "s"}}
    assert calls[1][2]["conclusion"] == "success" and calls[1][2]["status"] == "completed"
