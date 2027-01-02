"""ci/shard_rerun.py: the gate follows a simulator shard that was rerun alone, and nothing else turns it green (no network)."""
import json
import os
import subprocess
import sys

import pytest

yaml = pytest.importorskip("yaml")
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import main_inherit  # noqa: E402
import shard_rerun as sr  # noqa: E402
import sim_pack  # noqa: E402
from sim_pack import shard  # noqa: E402

RUN = 1070
ENV = {"GITHUB_SERVER_URL": "https://forge.example", "GITHUB_REPOSITORY": "o/r", "GITHUB_RUN_NUMBER": str(RUN), "FORGE_TOKEN": "t"}
JOBS = ("changes", "unit", "floor", "sim", "boards", "mutation")


def _needs(**bad):
    return {j: {"result": bad.get(j, "success"), "outputs": {}} for j in JOBS}


def _tasks(*rows, run=RUN, first=100):
    """The forge's tasks for (name, status) rows, oldest row first; the list itself is newest first."""
    return [{"id": first + i, "name": n, "status": s, "run_number": run} for i, (n, s) in enumerate(rows)][::-1]


def _name(i, of=6):
    """A shard's task as the forge's list names it: the job's name and the matrix values after it (run 1179)."""
    return "sim (%d of %d) (map[id:%d of:%d])" % (i, of, i, of)


def _shards(*statuses, of=6):
    return [(_name(i, of), s) for i, s in enumerate(statuses)]


FIRST = _shards("success", "success", "success", "success", "failure", "success")   # run 1070 as it was
CALLER = [("matrix", "failure"), ("sim", "failure"), ("gate", "failure")]
RERUN = [(_name(4), "success"), ("matrix", "success")]   # the failed shard, then the check of every shard's record


@pytest.fixture
def forge(monkeypatch):
    """Sets the forge's task list, 50 to a page as the forge serves it; returns the pages that were read."""
    read = []

    def serve(tasks):
        def api(server, repo, path, token):
            page = int(path.rpartition("=")[2])
            read.append(page)
            return {"workflow_runs": tasks[(page - 1) * 50:page * 50]}
        monkeypatch.setattr(main_inherit, "api", api)
        return read
    return serve


def _result(needs=None):
    return sr.reread(needs or _needs(sim="failure"), ENV)[0]["sim"]["result"]


def test_a_shard_rerun_alone_turns_sim_green(forge):
    forge(_tasks(*FIRST, *CALLER))
    assert _result() == "failure"
    forge(_tasks(*FIRST, *CALLER, *RERUN))
    needs, line = sr.reread(_needs(sim="failure"), ENV)
    assert needs == _needs()
    assert "newest attempt passed" in line and "4 success" in line


@pytest.mark.parametrize("last", ["failure", "running", "waiting", "cancelled", "skipped", None])
def test_a_shard_that_did_not_pass_keeps_sim_failed(forge, last):
    rows = [r for r in FIRST if r[0] != _name(4)]
    forge(_tasks(*rows, *([(_name(4), last)] if last else []), ("matrix", "success")))   # None: cancelled before it started, so no task
    assert _result() == "failure"


def test_a_run_without_shards_keeps_sim_failed(forge):
    for matrix in ("failure", "success"):
        forge(_tasks(("plan", "failure"), ("matrix", matrix)))   # the plan or the build failed: no shard ran
        assert _result() == "failure"


def test_a_later_failure_counts_over_an_earlier_pass(forge):
    forge(_tasks(*_shards(*["success"] * 6), (_name(0), "failure"), ("matrix", "success")))
    assert _result() == "failure"
    forge(_tasks((_name(0, 1), "success"), (_name(0, 1), "failure")))   # and with no `matrix` job to ask
    assert _result() == "failure"


@pytest.mark.parametrize("matrix", ["failure", "running", "cancelled", "skipped"])
def test_a_matrix_job_that_did_not_pass_keeps_sim_failed(forge, matrix):
    """Its failure shows only as a failed `sim`: green shards must not hide it (Issue #201)."""
    forge(_tasks(*_shards(*["success"] * 6), ("matrix", matrix), ("sim", "failure")))
    assert _result() == "failure"
    forge(_tasks(*_shards(*["success"] * 6), ("matrix", "success"), ("matrix", matrix)))   # its newest attempt counts
    assert _result() == "failure"


def test_a_matrix_job_from_before_the_rerun_shard_does_not_count(forge):
    forge(_tasks(*FIRST, ("matrix", "success"), (_name(4), "success")))
    assert _result() == "failure"
    assert "matrix after them: no attempt" in sr.reread(_needs(sim="failure"), ENV)[1]


def test_another_runs_shards_do_not_count(forge):
    other = _tasks(*_shards(*["success"] * 6), ("matrix", "success"), run=RUN + 1, first=500)
    forge(other + _tasks(*FIRST))
    assert _result() == "failure"
    forge(_tasks(("matrix", "success"), run=RUN + 1, first=500) + _tasks(*_shards(*["success"] * 6)))
    assert _result() == "failure"


def test_a_plan_of_one_shard_is_read_the_same_way(forge):
    forge(_tasks((_name(0, 1), "failure"), (_name(0, 1), "success")))   # planned files: no `matrix` job
    assert _result() == "success"


def test_a_list_on_several_shards_has_no_matrix_job_to_ask(forge):
    """Issue #171: a pull request's list can take more than one shard, and only a full run has a `matrix` job."""
    def name(i):
        return "sim (%d of 3) (map[id:%d list:true nightly:false of:3])" % (i, i)
    first = [(name(0), "success"), (name(1), "failure"), (name(2), "success"), ("matrix", "skipped")]
    forge(_tasks(*first))
    assert _result() == "failure"
    forge(_tasks(*first, (name(1), "success")))
    assert _result() == "success"
    forge(_tasks(*first[:2], (name(1), "success")))   # shard 2 never started
    assert _result() == "failure"
    full = [("sim (%d of 3) (map[id:%d nightly:false of:3])" % (i, i), "success") for i in range(3)]
    forge(_tasks(*full, ("matrix", "skipped")))   # the same shards of a full run
    assert _result() == "failure"


def test_the_attempts_are_found_on_later_pages_and_no_page_is_read_after_them(forge):
    newer = _tasks(*[("build", "success")] * 120, run=RUN + 9, first=1000)
    older = _tasks(*[("build", "success")] * 200, run=RUN - 9, first=1)
    read = forge(newer + _tasks(*FIRST, *RERUN, first=700) + older)
    assert _result() == "success"
    assert read == [1, 2, 3]


def test_only_a_failed_sim_is_read_again(forge):
    read = forge(_tasks(*_shards(*["success"] * 6)))
    for state in ("success", "skipped", "cancelled"):
        assert _result(_needs(sim=state)) == state
    assert read == []


def test_another_failed_job_stays_failed(forge):
    forge(_tasks(*_shards(*["success"] * 6), ("matrix", "success")))
    assert sr.reread(_needs(sim="failure", boards="failure"), ENV)[0] == _needs(boards="failure")


@pytest.mark.parametrize("answer", [OSError("down"), {}, {"workflow_runs": [{"name": "sim (0 of 1)", "status": "success"}]}])
def test_an_unreadable_task_list_keeps_sim_failed(monkeypatch, answer):
    def api(*a):
        if isinstance(answer, Exception):
            raise answer
        return answer
    monkeypatch.setattr(main_inherit, "api", api)
    needs, line = sr.reread(_needs(sim="failure"), ENV)
    assert needs["sim"]["result"] == "failure" and "cannot be read" in line


# -- the workflows --

def _wf(name):
    with open(os.path.join(ROOT, ".github", "workflows", name)) as f:
        return yaml.safe_load(f)


def test_the_plan_gives_each_shard_a_name_the_gate_finds(tmp_path):
    job = _wf("sim-tests.yml")["jobs"]
    assert job["sim"]["name"] == "sim (${{ matrix.shard.id }} of ${{ matrix.shard.of }})"
    script = next(s for s in job["plan"]["steps"] if s.get("id") == "plan")["run"]
    tail = script[script.index('echo "plan: $p"'):].replace("ci/sim_pack.py", os.path.join(ROOT, "ci", "sim_pack.py"))
    full = sim_pack.shard_count(shard.load_times())
    assert full > 1
    half = sim_pack.pack("files role=repeater", shard.load_times())["count"]
    assert 1 < half < full
    for p, count in (("full", full), ("none", 1), ("files sim/tests/test_x.py", 1), ("files role=repeater", half), ("args", 1)):
        out = tmp_path / "out"
        out.write_text("")
        subprocess.run(["bash", "-e", "-c", 'NIGHTLY=false; p="%s"\n%s' % (p, tail)], check=True, cwd=tmp_path,
                       env=dict(os.environ, GITHUB_OUTPUT=str(out)))
        got = json.loads(dict(l.split("=", 1) for l in out.read_text().splitlines())["shards"])
        assert got == [{"id": i, "of": count, "nightly": False, **({"list": True} if p.startswith("files") else {})} for i in range(count)]
        for s in got:
            assert sr.SHARD.fullmatch("sim (%(id)d of %(of)d)" % s) and sr.SHARD.fullmatch(_name(s["id"], s["of"]))


@pytest.mark.parametrize("records,passed", [(5, True), (4, False), (6, False), (0, False)])
def test_the_matrix_job_runs_after_a_failed_shard_and_fails_without_its_record(tmp_path, records, passed):
    """A failed job can be rerun on the forge, a skipped or a passed one cannot."""
    job = _wf("sim-tests.yml")["jobs"][sr.MATRIX]
    assert "name" not in job and "!cancelled()" in job["if"]
    (tmp_path / "ci").mkdir()
    (tmp_path / "ci" / "matrix_check.py").write_text("import sys; assert len(sys.argv) == 7\n")
    for i in range(records):
        (tmp_path / "records" / str(i)).mkdir(parents=True)
        (tmp_path / "records" / str(i) / "r.json").write_text("{}")
    done = subprocess.run(["bash", "-e", "-c", job["steps"][-1]["run"]], cwd=tmp_path, capture_output=True, text=True,
                          env=dict(os.environ, COUNT="5"))   # as the plan says (ci/sim_pack.py)
    assert job["steps"][-1]["env"] == {"COUNT": "${{ needs.plan.outputs.count }}"}
    assert (done.returncode == 0) == passed, done.stdout + done.stderr


def test_a_listed_plan_runs_each_shard_with_its_own_index_and_count():
    run = next(s for s in _wf("sim-tests.yml")["jobs"]["sim"]["steps"] if "--plan" in s.get("run", ""))["run"]
    assert '--plan "$FILES" --shard ${{ matrix.shard.id }}/${{ matrix.shard.of }} ' in run


def _gate(tmp_path, needs, server):
    """The gate's own step, run as the job runs it."""
    step = next(s for s in _wf("ci.yml")["jobs"]["gate"]["steps"] if "run" in s)
    script = step["run"].replace("${{ needs.changes.outputs.inherited == 'true' && 'yes' || 'no' }}", "no")
    assert "${{" not in script
    (tmp_path / "ci").symlink_to(os.path.join(ROOT, "ci"))
    env = dict(os.environ, RESULTS=json.dumps(needs), FORGE_TOKEN="t", GITHUB_SERVER_URL=server, GITHUB_REPOSITORY="o/r", GITHUB_RUN_NUMBER=str(RUN),
               EVENT="pull_request", SERVER_URL=server, REPO="o/r", HEAVY="true", IDLE="false", CODE="true")   # ci/heavy_gate.py's
    env.update({k: "" for k in ("http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY")})
    return subprocess.run(["bash", "-e", "-c", script], env=env, cwd=tmp_path, capture_output=True, text=True)


@pytest.mark.parametrize("needs,passed", [
    (_needs(), True), (_needs(mutation="skipped"), True), (_needs(boards="failure"), False), (_needs(sim="cancelled"), False)])
def test_the_gate_step_judges_every_job(tmp_path, needs, passed):
    done = _gate(tmp_path, needs, "http://127.0.0.1:9")
    assert (done.returncode == 0) == passed, done.stdout + done.stderr


def test_the_gate_step_follows_a_rerun_shard(tmp_path):
    import http.server
    import threading
    tasks = {"now": _tasks(*FIRST)}

    class Forge(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            body = json.dumps({"workflow_runs": tasks["now"] if self.path.endswith("page=1") else []}).encode()
            self.send_response(200)
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *a):
            pass
    srv = http.server.HTTPServer(("127.0.0.1", 0), Forge)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    try:
        url = "http://127.0.0.1:%d" % srv.server_port
        for sub in ("a", "b"):
            (tmp_path / sub).mkdir()
        red = _gate(tmp_path / "a", _needs(sim="failure"), url)
        assert red.returncode == 1 and "sim=failure" in red.stdout and "4 failure" in red.stderr
        tasks["now"] = _tasks(*FIRST, *CALLER, *RERUN)
        green = _gate(tmp_path / "b", _needs(sim="failure"), url)
        assert green.returncode == 0, green.stdout + green.stderr
    finally:
        srv.shutdown()
        srv.server_close()
