"""ci/called_plan.py: a workflow called by CI decides its own work, since the caller's needs never reach it (Issue #86)."""
import os
import sys

import yaml

ROOT = os.path.join(os.path.dirname(__file__), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import called_plan  # noqa: E402
import main_inherit  # noqa: E402

CODE = {"code": True, "floor": False, "mutation": True}
TOOLS = {"code": True, "floor": False, "mutation": False}
DOCS = {"code": False, "floor": False, "mutation": False}
D = called_plan.decide


def test_a_pull_request_that_changes_code_has_work_and_a_spot_check():
    assert D("pull_request", CODE, False, "success") == {"skip": False, "mutation": True}


def test_a_pull_request_that_reaches_no_mutated_code_has_work_but_no_spot_check():
    assert D("pull_request", TOOLS, False, "success") == {"skip": False, "mutation": False}


def test_a_docs_only_pull_request_has_no_work():
    assert D("pull_request", DOCS, False, "success") == {"skip": True, "mutation": False}


def test_an_inherited_push_has_no_work():
    assert D("push", CODE, True, "success")["skip"] is True


def test_a_push_that_does_not_inherit_runs_the_full_set_but_no_spot_check():
    assert D("push", CODE, False, "success") == {"skip": False, "mutation": False}


def test_a_failed_unit_run_stops_the_heavy_work():
    for state in ("failure", "error", "cancelled"):
        assert D("pull_request", CODE, False, state) == {"skip": True, "mutation": False}


def test_a_unit_run_not_finished_or_not_found_does_not_stop_it():
    for state in (None, "pending", "running"):
        assert D("pull_request", CODE, False, state) == {"skip": False, "mutation": True}


def test_a_run_by_hand_or_a_schedule_runs_everything():
    for event in ("workflow_dispatch", "schedule"):
        assert D(event, DOCS, True, "failure") == {"skip": False, "mutation": True}


def test_every_status_page_is_read_and_the_newest_row_wins(monkeypatch):
    old = [{"id": i, "context": "other", "status": "success", "updated_at": "2026-12-18T10:00:00Z"} for i in range(49)]
    old.append({"id": 900, "context": "CI / unit (pull_request)", "status": "pending", "updated_at": "2026-12-18T10:00:00Z"})
    new = [{"id": 950, "context": "CI / unit (pull_request)", "status": "failure", "updated_at": "2026-12-18T10:05:00Z"}]
    pages = []

    def api(server, repo, path, token):
        pages.append(path)
        return old if "page=1" in path else new

    monkeypatch.setattr(main_inherit, "api", api)
    rows = main_inherit.all_statuses("https://forge", "o/r", "sha", "t")
    assert len(rows) == 51 and len(pages) == 2
    assert called_plan.unit_state_of(rows, "pull_request") == "failure"


def _main(monkeypatch, capsys, event, changed, statuses, sha="abc"):
    monkeypatch.setattr(called_plan, "changed_files", lambda base: changed)
    monkeypatch.setattr(main_inherit, "all_statuses", lambda *a: statuses)
    called_plan.main(["called_plan.py", event, "https://forge", "o/r", sha, "base"])
    return dict(l.split("=") for l in capsys.readouterr().out.split())


def test_main_plans_work_for_a_source_change(monkeypatch, capsys):
    unit = [{"id": 1, "context": "CI / unit (pull_request)", "status": "success"}]
    assert _main(monkeypatch, capsys, "pull_request", ["src/helpers/mqtt/MqttCore.cpp"], unit) == {
        "skip": "false", "mutation": "true"}


def test_main_plans_nothing_for_a_docs_change(monkeypatch, capsys):
    assert _main(monkeypatch, capsys, "pull_request", ["docs/MQTT.md"], []) == {"skip": "true", "mutation": "false"}


def test_main_runs_everything_when_no_base_is_found(monkeypatch, capsys):
    assert _main(monkeypatch, capsys, "pull_request", None, []) == {"skip": "false", "mutation": "true"}


def test_main_runs_the_work_when_the_status_api_fails(monkeypatch, capsys):
    def boom(*a):
        raise OSError("down")
    monkeypatch.setattr(called_plan, "changed_files", lambda base: ["src/x.cpp"])
    monkeypatch.setattr(main_inherit, "all_statuses", boom)
    called_plan.main(["called_plan.py", "pull_request", "https://forge", "o/r", "abc", "base"])
    assert "skip=false" in capsys.readouterr().out


def test_main_skips_an_inherited_push(monkeypatch, capsys):
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (7, "head", "abc"))
    monkeypatch.setattr(main_inherit, "gate_state", lambda *a: "success")
    monkeypatch.setattr(main_inherit, "git", lambda *a: "tree1")
    monkeypatch.setattr(main_inherit, "tree_of", lambda *a: "tree1")
    assert _main(monkeypatch, capsys, "push", [], [])["skip"] == "true"


# ---- the shape of the workflows: nothing derived from needs is handed to a called workflow


def _wf(name):
    with open(os.path.join(ROOT, ".github", "workflows", name)) as f:
        return yaml.safe_load(f)


def test_ci_hands_no_needs_value_to_a_called_workflow():
    jobs = _wf("ci.yml")["jobs"]
    called = {k: j for k, j in jobs.items() if "uses" in j}
    assert {"sim", "boards", "mutation"} <= set(called)
    for name, job in called.items():
        assert "needs." not in str(job.get("with", {})), name
    for name in ("sim", "boards", "mutation"):
        assert "needs." not in str(called[name].get("if", "")), name


def test_the_called_plan_jobs_decide_their_own_work():
    for name, job, step in (("sim-tests.yml", "plan", "plan"), ("target-boards.yml", "plan", "plan"),
                            ("mutation.yml", "list", "list")):
        steps = _wf(name)["jobs"][job]["steps"]
        run = next(s for s in steps if s.get("id") == step)
        assert "python3 ci/called_plan.py " in run["run"], name
        assert "grep -qx" in run["run"], name   # and its answer is used
        assert run["env"].get("FORGE_TOKEN") == "${{ github.token }}", name


def test_no_called_workflow_takes_a_skip_input():
    for name in ("sim-tests.yml", "target-boards.yml"):
        call = _wf(name)[True]["workflow_call"] or {}
        assert "skip" not in (call.get("inputs") or {}), name


def test_the_gate_state_reads_every_status_page(monkeypatch):
    first = [{"id": i, "context": "other", "status": "success"} for i in range(50)]
    gate = [{"id": 99, "context": main_inherit.GATE_CONTEXT, "status": "success", "updated_at": "2026-12-18T10:00:00Z"}]
    pages = {"page=1": first, "page=2": gate}
    monkeypatch.setattr(main_inherit, "api", lambda s, r, path, t: next((v for k, v in pages.items() if k in path), []))
    assert main_inherit.gate_state("https://forge", "o/r", "head", "t") == "success"


def test_a_failed_called_unit_job_counts_even_when_the_call_job_reads_success():
    rows = [{"id": 1, "context": "CI / unit (pull_request)", "status": "success"},
            {"id": 2, "context": "CI / test (pull_request)", "status": "failure"}]
    assert called_plan.unit_state_of(rows, "pull_request") == "failure"


def test_the_unit_state_comes_from_either_row_and_is_none_without_one():
    assert called_plan.unit_state_of([{"id": 2, "context": "CI / test (push)", "status": "success"}], "push") == "success"
    assert called_plan.unit_state_of([{"id": 3, "context": "CI / unit (push)", "status": "pending"}], "push") == "pending"
    assert called_plan.unit_state_of([{"id": 4, "context": "CI / test (pull_request)", "status": "failure"}], "push") is None
