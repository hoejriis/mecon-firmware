"""ci/called_plan.py: a workflow called by CI decides its own work, since the caller's needs never reach it (Issue #86)."""
import json
import os
import re
import subprocess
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


def test_heavy_work_withheld_for_want_of_an_approval_plans_none():
    assert D("pull_request", CODE, False, "success", False) == {"skip": True, "mutation": False}


def test_a_called_workflow_obeys_the_record_of_its_own_run(monkeypatch, capsys):
    import heavy_gate
    monkeypatch.setenv("GITHUB_RUN_ID", "7")

    def row(i, run, text):
        return {"id": i, "context": heavy_gate.RECORD, "status": "success", "description": "run %s: %s" % (run, text)}
    src = ["src/helpers/mqtt/MqttCore.cpp"]
    withheld, go = row(1, 7, heavy_gate.WAITS), row(2, 7, heavy_gate.RUN)
    none, all_ = {"skip": "true", "mutation": "false"}, {"skip": "false", "mutation": "true"}
    assert _main(monkeypatch, capsys, "pull_request", src, [withheld]) == none
    assert _main(monkeypatch, capsys, "pull_request", src, [row(1, 7, "nothing to do")]) == none
    assert _main(monkeypatch, capsys, "pull_request", src, [go, withheld]) == all_   # a re-run's newer answer
    assert _main(monkeypatch, capsys, "pull_request", src, [row(9, 77, heavy_gate.WAITS)]) == all_   # another run's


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
    new = None   # the forge's answer for the page after a last full one
    assert len(main_inherit.all_statuses("https://forge", "o/r", "sha", "t")) == 50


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
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: "success")
    assert _main(monkeypatch, capsys, "push", [], [])["skip"] == "true"


def test_main_runs_the_simulator_and_the_boards_on_the_push_after_a_red_main(monkeypatch, capsys):
    # Issue #211: main went red on `memory`, and the fix's own push planned no board, so nothing measured the row again
    monkeypatch.setattr(main_inherit, "lookup", lambda *a: (208, "head", "abc"))
    monkeypatch.setattr(main_inherit, "gate_state", lambda *a: "success")
    monkeypatch.setattr(main_inherit, "git", lambda *a: "tree1")
    monkeypatch.setattr(main_inherit, "parent_gate_state", lambda *a: "failure")
    assert _main(monkeypatch, capsys, "push", [], [])["skip"] == "false"


def test_the_plan_jobs_fetch_the_history_the_main_rule_reads():
    # the previous commit on main (HEAD^1): with a shallow checkout every push would run the full set
    for name, job in (("ci.yml", "changes"), ("sim-tests.yml", "plan"), ("target-boards.yml", "plan")):
        checkout = next(s for s in _wf(name)["jobs"][job]["steps"] if "actions/checkout" in s.get("uses", ""))
        assert checkout["with"]["fetch-depth"] == 0, name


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


def test_ci_decides_the_main_run_in_one_step_of_its_own():
    steps = _wf("ci.yml")["jobs"]["changes"]["steps"]
    deciding = [i for i, s in enumerate(steps) if "ci/main_inherit.py" in s.get("run", "")]
    assert len(deciding) == 1
    step = steps[deciding[0]]
    assert step["name"] == "Main run: full set or gate subset"
    assert step["env"]["FORGE_TOKEN"] == "${{ github.token }}"
    paths = next(i for i, s in enumerate(steps) if s.get("id") == "paths")
    assert deciding[0] < paths and "cat inherit.txt >> plan.txt" in steps[paths]["run"]


def _pr_build_plan(tmp_path, scope):
    """Runs the plan step of PR Build Check with a stand-in for ci/main_inherit.py; returns its envs."""
    step = next(s for s in _wf("pr-build-check.yml")["jobs"]["plan"]["steps"] if s.get("id") == "plan")
    assert step["env"]["FORGE_TOKEN"] == "${{ github.token }}"
    (tmp_path / "ci").mkdir(exist_ok=True)
    (tmp_path / "ci" / "main_inherit.py").write_text("print('scope=%s')\n" % scope)
    out = tmp_path / "out"
    out.write_text("")
    subprocess.run(["bash", "-e", "-c", re.sub(r"\$\{\{.*?\}\}", "x", step["run"])], check=True, cwd=tmp_path,
                   env=dict(os.environ, FULL="true", GITHUB_OUTPUT=str(out)))
    return json.loads(out.read_text().split("envs=", 1)[1])


def test_pr_build_check_builds_nothing_the_short_list_or_everything(tmp_path):
    assert _pr_build_plan(tmp_path, "subset") == []
    assert len(_pr_build_plan(tmp_path, "scoped")) == 4
    assert len(_pr_build_plan(tmp_path, "full")) == 15
    build = _wf("pr-build-check.yml")["jobs"]["build"]
    assert build["if"] == "needs.plan.outputs.envs != '[]'"
    assert "'[\"none\"]'" in build["strategy"]["matrix"]["environment"]   # never an empty matrix


def _push_plan(tmp_path, workflow, scope):
    """Runs a called workflow's plan step for a push, with stand-ins for the ci/ scripts; returns what the planner saw."""
    step = next(s for s in _wf(workflow)["jobs"]["plan"]["steps"] if s.get("id") == "plan")
    ci = tmp_path / "ci"
    ci.mkdir(exist_ok=True)
    (ci / "called_plan.py").write_text("import sys\nprint('EVENT=push' if sys.argv[1] == 'context' else 'skip=false')\n")
    (ci / "main_inherit.py").write_text(
        "import sys\nassert sys.argv[1:3] == ['scope', 'push']\n"
        "if %r == 'scoped': open('changed.txt', 'w').write('src/x.cpp\\n')\nprint('scope=%s')\n" % (scope, scope))
    (ci / "board_plan.py").write_text("import os\nprint('SAW', os.environ['FULL'], open('changed.txt').read().split())\n")
    (ci / "sim_plan.py").write_text("print('files ' + ' '.join(open('changed.txt').read().split()))\n")
    (tmp_path / "out").write_text("")
    done = subprocess.run(["bash", "-e", "-c", re.sub(r"\$\{\{.*?\}\}", "x", step["run"])], check=True, cwd=tmp_path,
                          capture_output=True, text=True, env=dict(os.environ, GITHUB_OUTPUT=str(tmp_path / "out"),
                                                                   GITHUB_SERVER_URL="https://forge", SKIP="false"))
    return done.stdout


def test_a_scoped_push_plans_boards_and_tests_like_a_pull_request(tmp_path):
    assert "SAW false ['src/x.cpp']" in _push_plan(tmp_path, "target-boards.yml", "scoped")
    assert "plan: files src/x.cpp" in _push_plan(tmp_path, "sim-tests.yml", "scoped")


def test_a_push_that_is_not_scoped_plans_everything(tmp_path):
    assert "SAW true []" in _push_plan(tmp_path, "target-boards.yml", "full")
    assert "plan: full" in _push_plan(tmp_path, "sim-tests.yml", "full")


def _nightly_plan(tmp_path, tested):
    """Runs the boards plan step for a scheduled run, with stand-ins for curl and the ci/ scripts."""
    step = next(s for s in _wf("target-boards.yml")["jobs"]["plan"]["steps"] if s.get("id") == "plan")
    (tmp_path / "ci").mkdir(exist_ok=True)
    (tmp_path / "ci" / "called_plan.py").write_text("print('EVENT=schedule')\n")
    (tmp_path / "ci" / "board_plan.py").write_text(
        "import os, sys\nif sys.argv[1:2] == ['tested']:\n    print('%s')\nelse:\n"
        "    print('SAW', os.environ['FULL'], os.environ['NIGHTLY'])\n" % tested)
    (tmp_path / "curl").write_text("#!/bin/sh\necho '{}'\n")
    (tmp_path / "curl").chmod(0o755)
    (tmp_path / "out").write_text("")
    done = subprocess.run(["bash", "-e", "-c", re.sub(r"\$\{\{.*?\}\}", "x", step["run"])], check=True, cwd=tmp_path,
                          capture_output=True, text=True,
                          env=dict(os.environ, PATH="%s:%s" % (tmp_path, os.environ["PATH"]), SKIP="false",
                                   GITHUB_OUTPUT=str(tmp_path / "out"), GITHUB_SERVER_URL="https://forge"))
    return done.stdout, (tmp_path / "out").read_text()


def test_the_nightly_builds_every_env_on_the_nightly_lane(tmp_path):
    out, outputs = _nightly_plan(tmp_path, "false")
    assert "SAW true true" in out and "nightly=true" in outputs


def test_the_nightly_skips_a_commit_already_tested(tmp_path):
    out, outputs = _nightly_plan(tmp_path, "true")
    assert "SAW" not in out and "envs=[]" in outputs and "nightly=false" in outputs


def test_every_checkout_of_a_run_that_a_review_started_takes_the_pull_requests_head():
    n = 0
    for name in ("ci.yml", "sim-tests.yml", "target-boards.yml", "mutation.yml", "run-unit-tests.yml", "floor-layout.yml"):
        for job in _wf(name)["jobs"].values():
            for step in job.get("steps", []):
                if step.get("uses", "").startswith("actions/checkout@"):
                    n += 1
                    assert step["with"]["ref"] == "${{ github.event.review && github.event.pull_request.head.sha || '' }}", name
    assert n > 10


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


def _ctx(tmp_path, name, ref, payload=None):
    env = {"GITHUB_EVENT_NAME": name, "GITHUB_REF": ref}
    if payload is not None:
        p = tmp_path / "event.json"
        p.write_text(__import__("json").dumps(payload))
        env["GITHUB_EVENT_PATH"] = str(p)
    return called_plan.context(env)


PR_PAYLOAD = {"pull_request": {"draft": False, "base": {"sha": "3ce5f3ced757d9c21dabf021cc41054fba1e4855"},
                               "labels": [{"name": "P2"}]}}


def test_a_called_job_knows_a_pull_request_by_its_ref_or_payload_whatever_its_event_name(tmp_path):
    # Issue #86: inside a called workflow on the forge, github.event_name is not the caller's pull_request
    ev, base, full_ci, _ = _ctx(tmp_path, "workflow_call", "refs/pull/93/head", PR_PAYLOAD)
    assert (ev, base, full_ci) == ("pull_request", "3ce5f3ced757d9c21dabf021cc41054fba1e4855", False)
    assert _ctx(tmp_path, "", "refs/pull/93/head")[0] == "pull_request"
    assert _ctx(tmp_path, "push", "refs/heads/main", PR_PAYLOAD)[0] == "pull_request"


def test_a_called_job_knows_a_push_by_its_branch_ref(tmp_path):
    assert _ctx(tmp_path, "workflow_call", "refs/heads/main", {"ref": "refs/heads/main"})[:3] == ("push", "", False)
    assert _ctx(tmp_path, "push", "refs/tags/v0.4.20")[0] == "push"


def test_a_run_by_hand_or_a_schedule_keeps_its_name(tmp_path):
    assert _ctx(tmp_path, "workflow_dispatch", "refs/heads/main")[0] == "workflow_dispatch"
    assert _ctx(tmp_path, "schedule", "refs/heads/main")[0] == "schedule"


def test_full_ci_needs_the_label_on_a_ready_pull_request(tmp_path):
    ready = {"pull_request": {"draft": False, "base": {"sha": "abcdef1"}, "labels": [{"name": "full-ci"}]}}
    draft = {"pull_request": {"draft": True, "base": {"sha": "abcdef1"}, "labels": [{"name": "full-ci"}]}}
    assert _ctx(tmp_path, "x", "refs/pull/1/head", ready)[2] is True
    assert _ctx(tmp_path, "x", "refs/pull/1/head", draft)[2] is False


def test_the_context_prints_only_safe_shell_assignments(tmp_path, monkeypatch, capsys):
    evil = {"pull_request": {"draft": False, "base": {"sha": "$(touch pwned)"}, "labels": []}}
    p = tmp_path / "e.json"
    p.write_text(__import__("json").dumps(evil))
    monkeypatch.setenv("GITHUB_EVENT_PATH", str(p))
    monkeypatch.setenv("GITHUB_EVENT_NAME", "a;b")
    monkeypatch.setenv("GITHUB_REF", "refs/pull/1/head")
    # the bad base falls back to origin/<base ref>, which exists in a push checkout of main: name one that does not
    monkeypatch.setenv("GITHUB_BASE_REF", "no-such-branch-for-this-test")
    called_plan.main(["x", "context"])
    out = capsys.readouterr().out.splitlines()
    assert out == ["EVENT=pull_request", "BASE_SHA=", "HEAD_SHA=", "FULL_CI=false"]


def test_the_called_plan_steps_use_the_derived_event_not_the_expression():
    for name, job, step in (("sim-tests.yml", "plan", "plan"), ("target-boards.yml", "plan", "plan"),
                            ("mutation.yml", "list", "list")):
        steps = _wf(name)["jobs"][job]["steps"]
        run = next(s for s in steps if s.get("id") == step)
        assert 'ctx=$(python3 ci/called_plan.py context)' in run["run"] and 'eval "$ctx"' in run["run"], name
        assert "${{ github.event_name }}" not in run["run"], name
        assert "github.event_name" not in str(run.get("env") or {}), name
        assert "github.event.pull_request.base.sha" not in run["run"], name


def test_no_call_job_carries_an_event_condition():
    # a caller's `if` is evaluated again in the called jobs, where the event name is not the caller's
    jobs = _wf("ci.yml")["jobs"]
    for name, job in jobs.items():
        if "uses" in job:
            assert "event_name" not in str(job.get("if", "")), name


def test_a_pull_request_without_a_base_in_its_payload_uses_the_base_branch_tip(tmp_path, monkeypatch):
    calls = []

    def fake(cmd, **kw):
        calls.append(cmd)
        return "1111111111111111111111111111111111111111\n"
    monkeypatch.setattr(called_plan.subprocess, "check_output", fake)
    env = {"GITHUB_EVENT_NAME": "workflow_call", "GITHUB_REF": "refs/pull/7/head", "GITHUB_BASE_REF": "main"}
    ev, base, _, _ = called_plan.context(env)
    assert (ev, base) == ("pull_request", "1" * 40)
    assert calls and calls[0][-1] == "origin/main^{commit}"
    # a hostile ref name is not handed to git
    calls.clear()
    env["GITHUB_BASE_REF"] = "main;rm -rf /"
    assert called_plan.context(env)[1] == "" and not calls


def test_full_ci_holds_when_the_payload_has_no_draft_key(tmp_path):
    nodraft = {"pull_request": {"base": {"sha": "abcdef1"}, "labels": [{"name": "full-ci"}]}}
    assert _ctx(tmp_path, "x", "refs/pull/1/head", nodraft)[2] is True


def test_the_boards_plan_exports_full_for_board_plan():
    run = next(s for s in _wf("target-boards.yml")["jobs"]["plan"]["steps"] if s.get("id") == "plan")["run"]
    assert "export FULL" in run and run.index("export FULL") < run.index("python3 ci/board_plan.py")


def test_a_called_mutation_run_has_a_group_of_its_own_by_its_ref():
    # inside a called run github.event_name is not the caller's (Issue #86): the group may only compare it with 'schedule',
    # which no caller is (ci.yml has no schedule trigger), so a called run always falls through to the ref
    group = _wf("mutation.yml")["concurrency"]["group"]
    assert "startsWith(github.ref, 'refs/pull/')" in group
    assert group.replace("github.event_name == 'schedule'", "").count("event_name") == 0
    assert "schedule" not in _wf("ci.yml").get("on", _wf("ci.yml").get(True, {}))


def test_the_weekly_mutation_run_cannot_cancel_the_run_a_push_to_main_calls():
    # a push to main calls mutation.yml with ref refs/heads/main, as the weekly run has (Issue #102 review)
    conc = _wf("mutation.yml")["concurrency"]
    assert conc["group"].startswith("${{ github.event_name == 'schedule' && 'mutation-schedule' ||")
    assert conc["cancel-in-progress"] == "${{ github.event_name == 'schedule' }}"


def test_a_change_with_no_mutants_gives_the_mutant_job_a_matrix_to_skip():
    # on the forge a matrix that expands to nothing gets no task and blocks the run (PR runs with 0 mutants hung the gate)
    job = _wf("mutation.yml")["jobs"]["mutant"]
    matrix = job["strategy"]["matrix"]["mutant"]
    assert "needs.list.outputs.mutants != '[]' && needs.list.outputs.mutants ||" in matrix
    fallback = __import__("re").search(r"\|\|\s*'(\[.*\])'\s*\)", matrix).group(1)
    assert __import__("json").loads(fallback) == [{"m": "none", "nightly": False}]
    assert job["if"].strip() == "needs.list.outputs.mutants != '[]'"


def test_the_placeholder_asks_for_the_short_lane_and_batches_keep_theirs():
    # the forge skips the placeholder only once a runner takes it: on the gating lane it waited behind sim jobs and held
    # the gate of run 1009 for an hour (Issue #155). Real batches still go to the CI or nightly runners.
    job = _wf("mutation.yml")["jobs"]["mutant"]
    forge = job["runs-on"].split("${{ ", 1)[1]
    assert forge.startswith("matrix.mutant.m == 'none' && 'short' || (matrix.mutant.nightly &&")
    assert job["timeout-minutes"].startswith("${{ matrix.mutant.m == 'none' && 15 ||")


def test_the_nightly_label_comes_from_the_matrix_not_the_event():
    # the forge evaluates runs-on itself, where a scheduled run's event reads as push: run 827's 24 shards got only the
    # image label (Issue #102). The plan and list steps, where the event is right, put the choice in each entry.
    import json, re
    build = _wf("all-boards.yml")["jobs"]["build"]["runs-on"]
    mutant = _wf("mutation.yml")["jobs"]["mutant"]["runs-on"]
    for runs_on, field in ((build, "matrix.shard.nightly"), (mutant, "matrix.mutant.nightly")):
        assert "event_name" not in runs_on
        assert field + " && fromJSON('[\"mecon-fw-ci\", \"nightly\"]') || 'mecon-fw-ci'" in runs_on
    plan = _wf("all-boards.yml")["jobs"]["plan"]
    fallback = re.search(r"\|\|\s*'(\[.*\])'", plan["outputs"]["shards"]).group(1)
    assert json.loads(fallback) == [{"id": 0, "envs": "", "nightly": False}]
    step = next(s for s in plan["steps"] if s.get("id") == "plan")
    assert "github.event_name == 'schedule'" in step["env"]["NIGHTLY"]
    assert '--nightly "$NIGHTLY"' in step["run"] and '"nightly": false' in step["run"]
    listing = next(s for s in _wf("mutation.yml")["jobs"]["list"]["steps"] if s.get("id") == "list")["run"]
    assert 'nightly: $nightly' in listing and '--argjson nightly "$NIGHTLY"' in listing
    assert listing.index("NIGHTLY=false") < listing.index("batches=$(jq")


def test_every_job_asks_for_a_forge_runner():
    # CI runs on the forge only (Issue #176): no job branches on the server or names a runner label the forge does not have
    import glob, json, os, re
    root = os.path.join(os.path.dirname(__file__), "..", "..", ".github")
    files = glob.glob(root + "/workflows/*.yml") + glob.glob(root + "/actions/*/action.yml")
    assert len(files) > 5
    for path in files:
        assert "github.server_url" not in open(path).read(), path
    for path in glob.glob(root + "/workflows/*.yml"):
        for name, job in _wf(os.path.basename(path))["jobs"].items():
            if "uses" in job:
                continue
            runs_on = job["runs-on"]
            labels = {runs_on}
            if "${{" in runs_on:   # every quoted value is a label or a JSON list of them, but for the placeholder's name
                quoted = [q for q in re.findall(r"'([^']*)'", runs_on) if q != "none"]
                labels = {x for q in quoted for x in (json.loads(q) if q.startswith("[") else [q])}
            assert labels and labels <= {"short", "mecon-fw-ci", "nightly"}, (path, name, labels)
