"""ci/heavy_gate.py: the heavy jobs run only on an approved head, and the gate is red until they did (Issue #172)."""
import http.server
import io
import json
import os
import re
import sys
import threading

import pytest
import yaml

ROOT = os.path.join(os.path.dirname(__file__), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import heavy_gate  # noqa: E402
import main_inherit  # noqa: E402

HEAD, OLD = "a" * 40, "b" * 40
GATE = main_inherit.GATE_CONTEXT


def review(i, state="APPROVED", commit=HEAD, user="r", dismissed=False, official=True):
    return {"id": i, "state": state, "commit_id": commit, "user": {"login": user}, "dismissed": dismissed, "official": official}


@pytest.mark.parametrize("reviews,ok", [
    ([], False),
    ([review(1)], True),
    ([review(1, commit=OLD)], False),
    ([review(1, dismissed=True)], False),
    ([review(1, official=False)], False),
    ([review(1), review(2, "REQUEST_CHANGES", official=False)], True),
    ([review(1, "COMMENT")], False),
    ([review(1), review(2, "REQUEST_CHANGES")], False),
    ([review(2), review(1, "REQUEST_CHANGES")], True),
    ([review(1), review(2, "COMMENT")], True),
    ([review(1), review(2, "REQUEST_CHANGES", user="other")], True),
])
def test_what_approves_a_head(reviews, ok):
    assert heavy_gate.approved(reviews, HEAD) is ok


def test_who_starts_the_heavy_jobs():
    run, wait, idle = ({"heavy": h, "idle": i} for h, i in ((True, False), (False, False), (False, True)))
    d = heavy_gate.decide
    assert d("pull_request", True, False, None) == wait
    assert d("pull_request", True, True, None) == d("pull_request", True, None, None) == run
    assert d("pull_request_review", True, True, "failure") == d("pull_request_review", True, True, None) == run
    assert d("pull_request_review", True, True, "success") == idle   # this head passed in full already
    assert d("pull_request_review", True, False, "failure") == idle   # a comment, a change request, an older head
    for event in ("pull_request", "pull_request_review"):   # another run has the heavy jobs (Issue #227)
        assert d(event, True, True, "failure", True) == idle and d(event, True, None, None, True) == idle
    assert d("pull_request", True, False, None, True) == wait
    for event, on_forge in (("push", True), ("workflow_dispatch", True), ("pull_request", False)):
        assert d(event, on_forge, False, None) == run


def needs(**results):
    return {k: {"result": results.get(k, "success")} for k in ("changes", "unit", "floor", "sim", "boards", "mutation")}


def test_the_verdict():
    v = heavy_gate.verdict
    assert v(needs(floor="skipped"), True, False, True, None)[0]
    assert v(needs(), False, False, True, None) == (False, heavy_gate.WAITS)
    assert v(needs(), False, False, False, None)[0]   # documentation only
    for r in ("failure", "cancelled"):
        assert v(needs(sim=r), True, False, True, None) == (False, "not passed: sim=" + r)
    assert not v(needs(changes="skipped"), True, False, True, None)[0]
    assert v(needs(), False, True, False, "success")[0]
    assert not any(v(needs(), False, True, False, g)[0] for g in ("failure", "pending", None))


class FakeForge:
    """The calls heavy_gate.py makes, on a real socket."""

    def __init__(self):
        self.reviews, self.pull, self.rows, self.broken = [], {"draft": False, "labels": []}, [], ()
        self.runs = {}   # state of each run by its id; its number on the forge is another one
        me = self

        class H(http.server.BaseHTTPRequestHandler):
            def answer(self, code, data):
                self.send_response(code)
                self.end_headers()
                self.wfile.write(json.dumps(data).encode())

            def do_GET(self):
                assert self.headers["Authorization"] == "token t"
                page1 = "page=" not in self.path or self.path.endswith("page=1")
                one = re.fullmatch(r"/api/v1/repos/o/r/actions/runs/(\d+)", self.path)
                if one:
                    known = "runs" not in me.broken and int(one.group(1)) in me.runs
                    return self.answer(200 if known else 500, {"index_in_repo": int(one.group(1)) + 100, "status": me.runs.get(int(one.group(1)))})
                what = "reviews" if "/pulls/7/reviews" in self.path else "pull" if self.path.endswith("/pulls/7") else "rows"
                if what == "rows":
                    assert "/commits/%s/statuses" % HEAD in self.path
                if what in me.broken:
                    return self.answer(500, {})
                self.answer(200, getattr(me, what) if page1 else [])

            def do_POST(self):
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if "post" in me.broken:
                    return self.answer(403, {})
                assert self.path.endswith("/statuses/" + HEAD)
                me.rows.append({"id": len(me.rows) + 1, "context": body["context"], "status": body["state"], "description": body["description"]})
                self.answer(201, {})

            def log_message(self, *a):
                pass
        self.httpd = http.server.HTTPServer(("127.0.0.1", 0), H)
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def gate(self):
        return main_inherit.newest_gate_state(self.rows)


@pytest.fixture
def forge(monkeypatch):
    f = FakeForge()
    monkeypatch.setattr(heavy_gate.time, "sleep", lambda s: None)
    monkeypatch.setattr(heavy_gate.Forge.post, "__defaults__", (lambda s: None,))
    for k, v in {"SERVER_URL": "http://127.0.0.1:%d" % f.httpd.server_port, "REPO": "o/r", "PR": "7", "HEAD_SHA": HEAD,
                 "FORGE_TOKEN": "t", "GITHUB_RUN_ID": "1", "LABELLED": "false"}.items():
        monkeypatch.setenv(k, v)
    yield f
    f.httpd.shutdown()
    f.httpd.server_close()


@pytest.fixture
def run(forge, monkeypatch, capsys):
    """One CI run: decide, the called workflows' reading of the record, and the verdict (a native gate status follows on a
    pull request event, none on a review event)."""
    def go(event, run_id, results=None):
        monkeypatch.setenv("EVENT", event)
        monkeypatch.setenv("GITHUB_RUN_ID", str(run_id))
        capsys.readouterr()
        assert heavy_gate.main(["x", "decide"]) == 0
        d = dict(l.split("=") for l in capsys.readouterr().out.split())
        ran = heavy_gate.recorded(forge.rows, str(run_id)) is not False
        monkeypatch.setenv("HEAVY", d["heavy"])
        monkeypatch.setenv("IDLE", d["idle"])
        monkeypatch.setenv("CODE", "false" if d["idle"] == "true" else "true")
        monkeypatch.setattr(sys, "stdin", io.StringIO(json.dumps(results or needs())))
        code = heavy_gate.main(["x", "verdict"])
        forge.runs[run_id] = "failure" if code else "success"
        if event == "pull_request":
            forge.rows.append({"id": len(forge.rows) + 1, "context": GATE, "status": "failure" if code else "success"})
        return ran, code == 0
    return go


def test_the_heavy_jobs_run_once_on_the_approved_head(forge, run):
    assert run("pull_request", 1) == (False, False) and forge.gate() == "failure"
    forge.reviews = [review(1, "COMMENT")]
    assert run("pull_request_review", 2) == (False, False) and forge.gate() == "failure"
    forge.reviews.append(review(2))
    assert run("pull_request_review", 3) == (True, True) and forge.gate() == "success"
    assert [r["status"] for r in forge.rows if r["context"] == GATE] == ["failure", "pending", "success"]
    forge.reviews.append(review(3, user="second"))
    assert run("pull_request_review", 4) == (False, True) and forge.gate() == "success"   # not again


def test_a_failed_heavy_job_reds_the_gate_after_an_approval(forge, run):
    forge.reviews = [review(1)]
    assert run("pull_request_review", 1, needs(sim="failure")) == (True, False) and forge.gate() == "failure"
    assert run("pull_request_review", 2) == (False, False) and forge.gate() == "failure"   # the set is not repeated (Issue #227)
    assert run("pull_request_review", 2) == (True, True) and forge.gate() == "success"   # started again by hand


@pytest.mark.parametrize("state", ["waiting", "blocked", "running", "failure", "success"])
@pytest.mark.parametrize("first,second", [("pull_request", "pull_request_review"), ("pull_request_review", "pull_request")])
def test_a_second_run_of_a_head_starts_no_heavy_job(forge, run, first, second, state):
    forge.reviews = [review(1)]
    assert run(first, 1, needs(sim="failure")) == (True, False)
    forge.runs[1] = state
    before = [r for r in forge.rows if r["context"] == GATE]
    assert run(second, 2) == (False, state == "success" and second == "pull_request")
    if second == "pull_request_review":   # it posts nothing over the verdict of the run that has the jobs
        assert [r for r in forge.rows if r["context"] == GATE] == before
    assert run(first, 3)[0] is False   # nor does a third


@pytest.mark.parametrize("state", ["cancelled", "skipped", None])
def test_an_earlier_run_that_left_them_undone_does_not_count(forge, run, state):
    forge.reviews = [review(1)]
    run("pull_request", 1, needs(sim="cancelled"))
    forge.runs[1] = state
    assert run("pull_request_review", 2) == (True, True) and forge.gate() == "success"


@pytest.mark.parametrize("context", heavy_gate.UNIT)
def test_an_earlier_run_whose_unit_tests_failed_does_not_count(forge, run, context):
    forge.reviews = [review(1)]
    run("pull_request", 1, needs(unit="failure"))
    unit = {"id": 90, "context": context, "status": "failure", "target_url": "/o/r/actions/runs/101/jobs/1"}
    other = {**unit, "target_url": "/o/r/actions/runs/1012/jobs/1"}
    forge.rows.append(other)   # another run's
    assert run("pull_request_review", 2)[0] is False
    forge.rows[forge.rows.index(other)] = unit
    assert run("pull_request_review", 3)[0] is True


def test_an_earlier_run_that_cannot_be_read_does_not_count(forge, run):
    forge.reviews = [review(1)]
    run("pull_request", 1, needs(sim="failure"))
    forge.broken = ("runs",)
    assert run("pull_request_review", 2)[0] is True


def test_a_head_that_waited_gets_its_jobs_from_the_approval(forge, run):
    assert run("pull_request", 1) == (False, False)
    forge.runs[1] = "running"
    forge.reviews = [review(1)]
    assert run("pull_request_review", 2) == (True, True)


def test_the_full_ci_label_runs_them_on_an_unapproved_head(forge, run, monkeypatch):
    forge.pull = {"draft": False, "labels": [{"name": "full-ci"}]}   # set after the event: read from the forge
    assert run("pull_request", 1) == (True, True)
    forge.pull["draft"] = True
    assert run("pull_request", 2) == (False, False)
    monkeypatch.setenv("LABELLED", "true")   # in the event
    assert run("pull_request", 3) == (True, True)   # asked for on purpose, although run 1 had them
    assert run("pull_request_review", 4)[0] is False


def test_reviews_that_cannot_be_read_run_the_jobs(forge, run):
    forge.broken = ("reviews",)
    assert run("pull_request", 1) == (True, True)


def test_a_decision_that_cannot_be_written_runs_the_jobs(forge, run):
    forge.broken = ("post",)
    assert run("pull_request", 1) == (True, True)


def test_a_verdict_that_cannot_be_posted_fails_the_job(forge, monkeypatch):
    forge.broken = ("post",)
    monkeypatch.setenv("EVENT", "pull_request_review")
    monkeypatch.setenv("HEAVY", "true")
    monkeypatch.setattr(sys, "stdin", io.StringIO(json.dumps(needs())))
    with pytest.raises(OSError):
        heavy_gate.main(["x", "verdict"])


def test_the_workflow_starts_on_a_review_and_hands_the_decision_to_the_gate():
    with open(os.path.join(ROOT, ".github", "workflows", "ci.yml")) as f:
        wf = yaml.safe_load(f)
    assert wf[True]["pull_request_review"] == {"types": ["submitted"]}
    # the forge's own name for the event may differ (pull_request_approved): the payload decides
    for step in [s for s in wf["jobs"]["changes"]["steps"] if s.get("id") in ("paths", "reuse")] + wf["jobs"]["gate"]["steps"][-1:]:
        assert step["env"]["EVENT"] == "${{ github.event.review && 'pull_request_review' || github.event_name }}"
    # a push cancels what runs; a review never does
    assert wf["concurrency"]["cancel-in-progress"] == "${{ github.event_name == 'pull_request' }}"
    changes, gate = wf["jobs"]["changes"], wf["jobs"]["gate"]
    assert gate["if"] == "always()" and {"sim", "boards", "mutation"} <= set(gate["needs"])
    env = gate["steps"][-1]["env"]
    for k in ("heavy", "idle", "code"):
        assert env[k.upper()] == "${{ needs.changes.outputs.%s }}" % k and k in changes["outputs"]
    for job in (changes, gate):
        assert job["permissions"]["statuses"] == "write" and job["permissions"]["pull-requests"] == "read"
    script = [s for s in changes["steps"] if s.get("id") == "paths"][0]["run"]
    assert re.search(r"idle=true heavy.txt; then .*code=false", script)
