"""The quarantine of flaky tests (Issue #177): sim/quarantine.txt, what the suite, the nightly and the conformance matrix make of it."""
import os
import subprocess
import sys
from datetime import datetime, timezone

import pytest

from sim import quarantine as q

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import matrix_check  # noqa: E402
import night_sim  # noqa: E402
import sim_plan  # noqa: E402

NOW = datetime(2027, 1, 2, 3, 0, tzinfo=timezone.utc)
# A suite of five tests, run with the real conftest.py as a plugin. Two functions, four of them, are in quarantine; one fails in the test, one after it.
SUITE = '''
import pytest

@pytest.fixture(scope="session", autouse=True)
def _binaries_present():   # in place of conftest.py's: no simulated board is started here
    pass

@pytest.fixture
def breaks_after():
    yield
    assert False, "teardown"

def test_good(): pass
@pytest.mark.parametrize("n", [1, 2, 3])
def test_flaky(n): assert n == 1
def test_late(breaks_after): pass
'''
LISTED = "test_suite.py::test_flaky 11\ntest_suite.py::test_late 12\n"


def write(path, text):
    path.write_text(text)
    return str(path)


def suite(tmp_path, *args, listed=LISTED):
    write(tmp_path / "test_suite.py", SUITE)
    write(tmp_path / "listed.py", "from sim import quarantine\nquarantine.PATH = %r\n" % write(tmp_path / "list.txt", listed))
    env = dict(os.environ, PYTHONPATH=os.pathsep.join([str(tmp_path), HERE, os.path.abspath(ROOT)]))
    r = subprocess.run([sys.executable, "-m", "pytest", "-p", "listed", "-p", "conftest", "-p", "no:cacheprovider", "--rootdir", str(tmp_path),
                        "-c", os.devnull, str(tmp_path / "test_suite.py"), "-q", *args], capture_output=True, text=True, env=env, cwd=str(tmp_path))
    return r.returncode, r.stdout + r.stderr


def test_every_line_of_the_list_names_a_test_that_exists():
    tests = matrix_check.tests_in(ROOT)
    for test in q.load():
        name, _, function = test.partition("::")
        assert function in tests.get(name, ()), test


def test_a_list_is_read_and_its_mistakes_are_refused(tmp_path):
    assert q.load(write(tmp_path / "a", "# why\n\ntest_a.py::test_x 7\ntest_a.py::test_y  8\n")) == {"test_a.py::test_x": 7, "test_a.py::test_y": 8}
    for bad in ("test_a.py::test_x", "test_a.py 7", "test_a.py::test_x[1] 7", "test_a.py::test_x #7", "test_a.py::test_x 0",
                "test_a.py::test_x 7\ntest_a.py::test_x 8", "test_a.py::test_x 7\ntest_a.py::test_y 7"):
        with pytest.raises(ValueError):
            q.load(write(tmp_path / "b", bad + "\n"))


def test_by_default_a_quarantined_test_runs_and_fails_as_any_other(tmp_path):
    code, out = suite(tmp_path)
    assert code == 1 and "3 passed" in out and "2 failed" in out and "1 error" in out, out


def test_ci_leaves_them_out_and_says_so(tmp_path):
    code, out = suite(tmp_path, "--quarantine", "leave-out")
    assert code == 0 and "1 passed, 4 deselected" in out, out
    assert "left out, in quarantine: test_suite.py::test_flaky (Issue #11)" in out
    assert "left out, in quarantine: test_suite.py::test_late (Issue #12)" in out


def test_a_plan_of_quarantined_tests_alone_passes_and_an_empty_one_does_not(tmp_path):
    assert suite(tmp_path, "--quarantine", "leave-out", "-k", "flaky")[0] == 0
    assert suite(tmp_path, "--quarantine", "leave-out", "-k", "nothing")[0] == 5


def test_a_list_moves_no_other_test_between_shards(tmp_path):
    def kept(listed, i):
        out = suite(tmp_path, "--quarantine", "leave-out", "--shard", "%d/2" % i, "-vv", listed=listed)[1]
        return {line.split()[0] for line in out.splitlines() if " PASSED" in line or " FAILED" in line}
    assert any("test_good" in t for t in kept("", 0) | kept("", 1))
    for i in range(2):
        assert kept(LISTED, i) == {t for t in kept("", i) if "flaky" not in t and "late" not in t}


def test_the_night_runs_them_and_only_reports(tmp_path):
    (tmp_path / "night").mkdir()
    code, out = suite(tmp_path, "--quarantine", "report", "--junitxml", str(tmp_path / "night" / "night-0.xml"))
    assert code == 0 and "3 xfailed" in out, out
    night = str(tmp_path / "night")
    tests = {"test_suite.py::test_%s" % t: n for n, t in enumerate(("flaky", "late", "good", "gone"), 11)}

    def nights(shards):
        got = night_sim.read_quarantined(night, tests, night_sim.read_results(night, shards))
        return [got[t] for t in tests]
    assert nights(1) == ["failed", "failed", "passed", "did not run"]
    assert nights(2) == ["failed", "failed", "unclear", "unclear"]   # shard 1 left no file: a case may have hung there
    os.remove(os.path.join(night, "night-0.xml"))
    assert nights(2) == ["did not run"] * 4   # the run never got to its tests
    code, out = suite(tmp_path, "--quarantine", "report", "--junitxml", os.path.join(night, "night-0.xml"))
    assert night_sim.verdict(night_sim.read_results(night, 1), {"sim": "success"})[0] == "success"


def test_the_night_still_fails_for_a_test_that_is_not_listed(tmp_path):
    code, out = suite(tmp_path, "--quarantine", "report", listed="test_suite.py::test_late 12\n")
    assert code == 1 and "2 failed" in out, out


def test_a_night_is_passed_only_when_every_case_that_ran_passed():
    assert q.night(["passed", "skipped"]) == "passed"
    assert q.night(["passed", "failed"]) == "failed"
    assert q.night(["skipped"]) == q.night([]) == "did not run"


def test_the_nights_in_a_row_are_counted_from_the_nightlys_own_comments():
    said, n = ["I saw this fail."], 0
    nights = [("passed", 1), ("passed", 2), ("failed", None), ("passed", 1), ("unclear", None), ("passed", 1), ("did not run", None)]
    for outcome, count in nights + [("passed", c) for c in range(2, 8)]:
        n += 1
        text = q.comment("t", outcome, "sha%d." % n, said)
        assert ("passed tonight, %d night" % count in text) if count else ("passed tonight" not in text)
        assert ("take its line out" in text) == (count == 7)
        # a person quoting the nightly, and the same words about another test, move no count
        said += [text, "> " + text.replace("passed tonight", "failed tonight"), text.replace("`t`", "`u`").replace("passed tonight, ", "passed tonight, 9")]


def test_a_night_reported_twice_counts_once():
    first = q.comment("t", "passed", "abc", [])
    assert q.comment("t", "passed", "abc", [first]) is None
    assert "2 nights in a row" in q.comment("t", "passed", "def", [first])


class FakeForge:
    def __init__(self, comments=()):
        self.comments, self.posted = comments, []

    def call(self, method, path, data=None):
        if method == "GET":
            return [{"body": b} for b in self.comments]
        self.posted.append((path, data["body"]))


def test_a_scheduled_night_comments_and_a_run_by_hand_only_prints():
    nights, issues = {"test_a.py::test_x": "passed"}, {"test_a.py::test_x": 7}
    forge = FakeForge([q.comment("test_a.py::test_x", "passed", "abc", [])])
    for event in ("workflow_dispatch", "schedule"):
        assert forge.posted == []
        assert night_sim.report_quarantined(forge, event, "def", nights, issues, "URL", NOW) == ["in quarantine: test_a.py::test_x passed (Issue #7)"]
    (path, body), = forge.posted
    assert path == "/issues/7/comments" and "2 nights in a row" in body and "Run: URL" in body
    night_sim.report_quarantined(forge, "schedule", "abc", nights, issues, "URL", NOW)   # that commit has its comment
    assert len(forge.posted) == 1


PAGE = """## Companion

| Capability | V3 | V4 | L1 | T1 | Test |
|---|---|---|---|---|---|
| Works | sim | sim | sim | sim | `test_a.py::test_x` |
"""


def test_the_matrix_takes_nothing_from_a_quarantined_test_and_names_its_rows():
    def t(**what):
        return dict({"outcome": "passed", "kinds": ["companion"], "ops": {"companion": ["op"]}, "offers": {"companion": ["op"]}}, **what)
    other = {"test_a.py::test_%s" % r: t(kinds=[r], ops={r: ["op"]}, offers={r: ["op"]}) for r in matrix_check.ROLES.values()}
    listed = {"test_a.py::test_x": 7}
    for run in (other, dict(other, **{"test_a.py::test_x[1]": t(outcome="failed")})):
        assert matrix_check.check_run(PAGE, run, listed) == []
        assert matrix_check.check_run(PAGE, run)   # and with no list it is a problem
    line, = matrix_check.not_checked(PAGE, listed)
    assert "Works: not checked, test_a.py::test_x is in quarantine (Issue #7)" in line


def test_a_line_in_or_out_cannot_fail_the_next_full_run():
    """An operation the quarantined test may be the only one to see answered is neither required nor forbidden."""
    def t(role, ops, offers=("op", "new", "helped", "other")):
        return {"outcome": "passed", "kinds": [role], "ops": {role: list(ops)}, "offers": {role: list(offers)}}
    sources = {"test_a.py": 'ask("new"); ask("op")', "test_b.py": 'ask("op"); ask("other"); ask("new.er")'}
    rest = {"test_b.py::test_%s" % r: t(r, ("op",), ("op",)) for r in matrix_check.ROLES.values()}
    rest["test_b.py::test_companion"] = t("companion", ("op",))
    listed = {"test_a.py::test_x": 7}
    loose = matrix_check.open_operations(rest, listed, sources)
    assert loose == {"new", "helped"}   # named in its file; named in no test file
    without = matrix_check.check_run("", rest, listed, loose)
    assert len(without) == 1 and "`other`" in without[0]   # only the other file asks for it: still a problem
    # the night, which runs the test, says the same whatever it saw answered, and with no list everything is judged
    assert matrix_check.check_run("", dict(rest, **{"test_a.py::test_x": t("companion", ("new", "other"))}), listed, loose) == without
    assert matrix_check.open_operations(rest, {}, sources) == set()
    assert len(matrix_check.check_run("", rest)) == 3


def test_a_line_in_or_out_plans_the_lists_own_check_only():
    tests, shared = sim_plan.load()
    assert sim_plan.plan(["sim/quarantine.txt"], tests, shared) == ["sim/tests/test_quarantine.py"]
    assert sim_plan.plan(["sim/quarantine.py"], tests, shared) == "full"


def test_the_workflow_reports_at_night_and_leaves_out_in_ci():
    yaml = pytest.importorskip("yaml")
    with open(os.path.join(ROOT, ".github", "workflows", "sim-tests.yml")) as f:
        step, = [s for s in yaml.safe_load(f)["jobs"]["sim"]["steps"] if "QUARANTINE" in s.get("env", {})]
    assert step["env"]["QUARANTINE"] == "${{ needs.plan.outputs.report == 'true' && 'report' || 'leave-out' }}"
    lines = [line for line in step["run"].splitlines() if "-m pytest" in line]
    assert len(lines) == 3
    for line in lines:   # a run by hand with arguments runs what it names
        assert ('--quarantine "$QUARANTINE"' in line) == ("$PYTEST_ARGS" not in line), line
