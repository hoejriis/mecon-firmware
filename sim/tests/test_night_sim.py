"""ci/night_sim.py and the nightly half of sim-tests.yml: the skip, the verdict, the report and the plan step (no network)."""
import json
import os
import subprocess
import sys
from datetime import datetime, timezone

import pytest

yaml = pytest.importorskip("yaml")
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import forge_alarm  # noqa: E402
import night_sim as ns  # noqa: E402
import sim_pack  # noqa: E402

NOW = datetime(2026, 12, 30, 3, 0, tzinfo=timezone.utc)
SHA = "a" * 40
URL = "https://forge.example/o/r/actions/runs/42"
GREEN = {"plan": "success", "build": "success", "sim": "success"}


def _run(sha=SHA, status="success", trigger="schedule", wf="sim-tests.yml"):
    return {"workflow_id": wf, "trigger_event": trigger, "status": status, "commit_sha": sha}


def test_only_a_finished_scheduled_run_of_this_commit_skips_the_night():
    assert ns.tested([_run()], SHA)
    assert ns.tested([_run(status="failure")], SHA)   # its alarm is raised already
    for other in (_run(sha="b" * 40), _run(status="cancelled"), _run(status="running"), _run(trigger="push"),
                  _run(trigger="workflow_dispatch"), _run(wf="all-boards.yml")):
        assert not ns.tested([other], SHA), other
    assert not ns.tested([], SHA)


def _shard(root, i, body):
    d = root / ("night-%d" % i)
    d.mkdir()
    (d / ("night-%d.xml" % i)).write_text(body)


CASE = '<testcase classname="sim.tests.test_x" name="%s">%s</testcase>'


def _xml(*cases):
    return "<testsuites><testsuite>%s</testsuite></testsuites>" % "".join(CASE % c for c in cases)


def test_a_green_night_is_a_success_with_no_issue(tmp_path):
    for i in range(2):
        _shard(tmp_path, i, _xml(("test_a", ""), ("test_b", "<skipped/>")))
    assert ns.verdict(ns.read_results(str(tmp_path), 2), GREEN) == ("success", "2 tests passed in 2 shards", "")


def test_a_failure_names_the_shard_and_the_test(tmp_path):
    _shard(tmp_path, 0, _xml(("test_a", "")))
    _shard(tmp_path, 1, _xml(("test_b[x]", "<failure/>"), ("test_c", "<error/>"), ("test_d", "")))
    state, what, text = ns.verdict(ns.read_results(str(tmp_path), 2), dict(GREEN, sim="failure"))
    assert (state, what) == ("failure", "2 failed, 0 of 2 shards did not finish")
    assert "- Shard 1: 2 failed\n  - `test_x::test_b[x]`\n  - `test_x::test_c`" in text
    assert "Shard 0" not in text and "test_d" not in text


def test_a_shard_without_results_is_a_failure_even_when_every_job_says_success(tmp_path):
    _shard(tmp_path, 0, _xml(("test_a", "")))
    _shard(tmp_path, 1, "<testsuites><testsui")   # stopped while writing
    _shard(tmp_path, 2, _xml())
    state, what, text = ns.verdict(ns.read_results(str(tmp_path), 4), GREEN)
    assert (state, what) == ("failure", "0 failed, 3 of 4 shards did not finish")
    for i in (1, 2, 3):
        assert "Shard %d: did not finish" % i in text


def test_a_job_that_failed_with_green_tests_is_a_failure(tmp_path):
    _shard(tmp_path, 0, _xml(("test_a", "")))
    state, what, text = ns.verdict(ns.read_results(str(tmp_path), 1), dict(GREEN, sim="cancelled"))
    assert (state, what) == ("failure", "sim cancelled") and "sim cancelled" in text


def test_a_red_conformance_matrix_is_a_failure_and_a_run_without_one_is_not(tmp_path, monkeypatch, capsys):
    _shard(tmp_path, 0, _xml(("test_a", "")))
    for k, v in {"GITHUB_EVENT_NAME": "schedule", "GITHUB_REF": "refs/heads/main", "GITHUB_EVENT_PATH": "/nonexistent",
                 "FORGE_TOKEN": "t", "GITHUB_SERVER_URL": "https://forge.example", "GITHUB_REPOSITORY": "o/r",
                 "GITHUB_RUN_ID": "42", "GITHUB_SHA": SHA}.items():
        monkeypatch.setenv(k, v)
    f = FakeForge()
    monkeypatch.setattr(forge_alarm, "Forge", lambda *a: f)
    args = ["report", "--results", str(tmp_path), "--shards", "1", "--plan", "success", "--build", "success", "--sim", "success"]
    for extra, state in (([], "success"), (["--matrix", "success"], "success"), (["--matrix", "failure"], "failure"),
                         (["--matrix", "skipped"], "failure")):
        f.sent.clear()
        assert ns.main(args + extra) == 0
        assert f.sent[0][1]["state"] == state, extra
    assert "matrix skipped" in f.sent[0][1]["description"]


def test_a_long_list_is_cut_and_counted(tmp_path):
    _shard(tmp_path, 0, _xml(*[("test_%d" % i, "<failure/>") for i in range(25)]))
    text = ns.verdict(ns.read_results(str(tmp_path), 1), dict(GREEN, sim="failure"))[2]
    assert text.count("  - `") == ns.NAMES_MAX and "and 5 more" in text


class FakeForge(forge_alarm.Forge):
    def __init__(self, issues=()):
        super().__init__("https://forge.example", "o/r", "SECRET-TOKEN-VALUE")
        self.sent, self.issues = [], list(issues)

    def call(self, method, path, data=None):
        if method == "GET":
            return self.issues
        self.sent.append((path, data))
        return {}


def test_the_night_posts_a_status_on_the_commit_and_opens_or_comments_on_one_issue():
    f = FakeForge()
    ns.report(f, "schedule", SHA, URL, "failure", "1 failed", "- Shard 3: 1 failed", NOW)
    (p1, status), (p2, issue) = f.sent
    assert p1 == "/statuses/" + SHA and p2 == "/issues"
    assert status == {"state": "failure", "context": "nightly / sim", "description": "1 failed", "target_url": URL}
    assert issue["title"] == ns.TITLE and SHA in issue["body"] and "Shard 3" in issue["body"] and URL in issue["body"]
    f = FakeForge([{"number": 9, "title": ns.TITLE}])
    ns.report(f, "schedule", SHA, URL, "failure", "x", "text", NOW)
    assert f.sent[1][0] == "/issues/9/comments"


def test_a_green_night_posts_the_status_only():
    f = FakeForge()
    ns.report(f, "schedule", SHA, URL, "success", "9 tests passed", "", NOW)
    assert [p for p, _ in f.sent] == ["/statuses/" + SHA]


def test_a_run_by_hand_never_speaks_as_the_night_and_opens_no_issue():
    f = FakeForge()
    log = "\n".join(ns.report(f, "workflow_dispatch", SHA, URL, "failure", "1 failed", "- Shard 0: 1 failed", NOW))
    assert [(p, d["context"]) for p, d in f.sent] == [("/statuses/" + SHA, "nightly / sim (by hand)")]
    assert ns.TITLE in log and "Shard 0" in log and "SECRET" not in log


def test_a_run_called_by_ci_reports_nothing(monkeypatch, capsys):
    monkeypatch.setenv("GITHUB_EVENT_NAME", "push")
    monkeypatch.setenv("GITHUB_REF", "refs/heads/main")
    monkeypatch.setenv("GITHUB_EVENT_PATH", "/nonexistent")
    monkeypatch.setattr(forge_alarm, "Forge", None)   # would raise if used
    assert ns.main("report --results x --shards 6 --plan failure --build skipped --sim skipped".split()) == 0
    assert "called by CI" in capsys.readouterr().out


# -- the plan step of sim-tests.yml, run as the job runs it --

def _wf():
    with open(os.path.join(ROOT, ".github", "workflows", "sim-tests.yml")) as f:
        return yaml.safe_load(f)


def _plan(tmp_path, event, runs, report="", pytest_args=""):
    """The plan step's outputs, with curl answering the run list (None: it fails)."""
    step = next(s for s in _wf()["jobs"]["plan"]["steps"] if s.get("id") == "plan")
    script = step["run"].replace("${{ github.repository }}", "o/r")
    script = script.replace("${{ github.sha }}", SHA)
    assert "${{" not in script
    curl = tmp_path / "bin" / "curl"
    curl.parent.mkdir(exist_ok=True)
    (tmp_path / "runs.json").write_text(json.dumps({"workflow_runs": runs or []}))
    curl.write_text("#!/bin/sh\n" + ("exit 22\n" if runs is None else "cat '%s'\n" % (tmp_path / "runs.json")))
    curl.chmod(0o755)
    out = tmp_path / "out"
    out.write_text("")
    env = dict(os.environ, PATH="%s:%s" % (curl.parent, os.environ["PATH"]), GITHUB_OUTPUT=str(out), SKIP="false",
               GITHUB_EVENT_NAME=event, GITHUB_REF="refs/heads/main", GITHUB_EVENT_PATH="/nonexistent", REPORT=report,
               PYTEST_ARGS=pytest_args,
               FORGE_TOKEN="t", GITHUB_SERVER_URL="https://forge.example")
    subprocess.run(["bash", "-e", "-c", script], env=env, cwd=ROOT, check=True, capture_output=True)
    got = dict(l.split("=", 1) for l in out.read_text().splitlines())
    return got["mode"], got["report"], json.loads(got["shards"])


FULL = sim_pack.shard_count(sim_pack.shard.load_times())   # a full run's shards (ci/sim_pack.py)


def _ids(n, nightly):
    return [{"id": i, "of": n, "nightly": nightly} for i in range(n)]


def test_the_night_runs_every_shard_on_the_nightly_lane(tmp_path):
    assert _plan(tmp_path, "schedule", [_run(sha="b" * 40)]) == ("full", "true", _ids(FULL, True))


def test_the_night_runs_when_the_run_list_cannot_be_read(tmp_path):
    assert _plan(tmp_path, "schedule", None) == ("full", "true", _ids(FULL, True))


def test_the_night_skips_a_tested_commit_and_reports_nothing(tmp_path):
    assert _plan(tmp_path, "schedule", [_run()]) == ("none", "false", _ids(1, False))


def test_a_run_by_hand_runs_every_shard_off_the_nightly_lane_and_reports_only_when_asked(tmp_path):
    assert _plan(tmp_path, "workflow_dispatch", [_run()]) == ("full", "false", _ids(FULL, False))
    assert _plan(tmp_path, "workflow_dispatch", [_run()], report="true") == ("full", "true", _ids(FULL, False))


def test_the_shards_take_their_lane_from_the_matrix():
    jobs = _wf()["jobs"]
    runs_on = jobs["sim"]["runs-on"]
    assert "matrix.shard.nightly && fromJSON('[\"mecon-fw-ci\", \"nightly\"]') || 'mecon-fw-ci'" in runs_on
    assert "event_name" not in runs_on and "event_name" not in jobs["report"]["if"]


def test_the_report_waits_for_the_matrix_and_passes_its_result_on():
    report = _wf()["jobs"]["report"]
    assert report["needs"] == ["plan", "build", "sim", "matrix"]
    assert "--matrix ${{ needs.matrix.result }}" in report["steps"][-1]["run"]


def test_a_run_by_hand_with_arguments_is_one_job(tmp_path):
    got = _plan(tmp_path, "workflow_dispatch", [_run()], report="true", pytest_args="sim/tests/test_x.py -k a")
    assert got == ("args", "true", _ids(1, False))


@pytest.mark.parametrize("mode,count,build,matrix,want", [
    ("full", "5", "success", "success", "--results night --shards 5 --plan success --sim success --build success --matrix success"),
    ("args", "1", "skipped", "skipped", "--results night --shards 1 --plan success --sim success"),   # one job: no build, no matrix
    ("", "", "skipped", "skipped", "--results night --shards 1 --plan success --sim success --build skipped --matrix skipped")])
def test_the_report_step_names_the_jobs_the_run_has(tmp_path, mode, count, build, matrix, want):
    script = _wf()["jobs"]["report"]["steps"][-1]["run"]
    for job, result in (("plan", "success"), ("build", build), ("sim", "success"), ("matrix", matrix)):
        script = script.replace("${{ needs.%s.result }}" % job, result)
    assert "${{" not in script
    (tmp_path / "ci").mkdir()
    (tmp_path / "ci" / "night_sim.py").write_text("import sys; print(' '.join(sys.argv[1:]))\n")
    out = subprocess.run(["bash", "-e", "-c", script], cwd=tmp_path, env=dict(os.environ, MODE=mode, COUNT=count), check=True,
                         capture_output=True, text=True).stdout
    assert out.strip() == "report " + want
