"""ci/sim_pack.py: a simulator run takes as few jobs as keep each between 2 and 45 minutes, from the measured times (Issue
#249). Uses only time tables and the workflow's text: no simulated board is started."""
import json
import math
import os
import random
import subprocess
import sys

import pytest

yaml = pytest.importorskip("yaml")
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import sim_pack  # noqa: E402
from sim_pack import FLOOR_S, LIMIT_S, OWN_BUILD_S, TARGET_S, shard  # noqa: E402

SLOW_HOST = 1.2   # the most a shard ran over its measured time on a busy host (runs 1077-1283)


def _loads(times):
    return shard.assign(list(times), sim_pack.shard_count(times), times)[1]


def _table(*seconds):
    return {"test_x.py::t%d" % i: s for i, s in enumerate(seconds)}


def test_the_full_suite_stays_within_the_limits_on_a_busy_host():
    times = shard.load_times()
    loads = _loads(times)
    assert len(loads) > 1
    assert FLOOR_S < min(loads) and max(loads) * SLOW_HOST < LIMIT_S, loads
    # and one shard fewer would not
    assert max(shard.assign(list(times), len(loads) - 1, times)[1]) > TARGET_S


@pytest.mark.parametrize("minutes,count", [(1, 1), (36, 1), (37, 2), (72, 2), (73, 3), (180, 5), (181, 6)])
def test_a_suite_that_grows_gets_another_shard(minutes, count):
    assert sim_pack.shard_count(_table(*[10.0] * (6 * minutes))) == count


def test_a_test_longer_than_the_target_does_not_split_the_rest_ever_finer():
    # nothing makes the longest job shorter than its one test: the others share as few jobs as fit beside it
    loads = _loads(_table(50 * 60.0, *[60.0] * 40))
    assert sorted(loads) == [40 * 60.0, 50 * 60.0]


def test_what_is_left_beside_a_long_test_joins_it_when_it_is_too_little_for_a_job():
    assert _loads(_table(50 * 60.0, 30.0, 30.0)) == [51 * 60.0]
    assert sorted(_loads(_table(50 * 60.0, *[30.0] * 6))) == [3 * 60.0, 50 * 60.0]


def test_the_count_ends_when_the_split_spreads_nothing(monkeypatch):
    # a broken assign() once kept the loop running until the job's deadline (run 1405)
    times = shard.load_times()

    def all_in_one(ids, count, times):
        assert count <= len(ids), "more shards than tests: the loop has no end"
        return [list(ids)] + [[]] * (count - 1), [sum(times.values())] + [0.0] * (count - 1)
    monkeypatch.setattr(shard, "assign", all_in_one)
    assert sim_pack.shard_count(times) == min(len(times), math.ceil(sum(times.values()) / FLOOR_S))
    assert sim_pack.shard_count(_table(50 * 60.0, 50 * 60.0)) == 2


def test_the_bound_on_the_count_never_leaves_a_shard_over_the_target():
    rng = random.Random(249)
    for _ in range(300):
        longest = rng.choice([1.0, 60.0, 600.0, 3600.0])
        times = _table(*[rng.uniform(0.1, longest) for _ in range(rng.randint(1, 60))])
        for target in (1.0, 300.0, TARGET_S):
            n = sim_pack.shard_count(times, target)
            assert max(shard.assign(list(times), n, times)[1]) <= max(target, max(times.values()) + FLOOR_S)


def test_no_measured_test_is_one_shard():
    assert sim_pack.shard_count({}) == 1


def test_a_small_selection_is_one_job_that_builds_for_itself():
    got = sim_pack.pack("files sim/tests/test_a.py sim/tests/test_b.py", shard.load_times())
    assert (got["mode"], got["files"], got["build"], got["count"]) == ("files", "sim/tests/test_a.py sim/tests/test_b.py", "none", 1)
    assert json.loads(got["shards"]) == [{"id": 0, "of": 1, "nightly": False, "list": True}]
    # with the longest list such a job takes and the slowest build seen
    assert 13.4 * 60 + OWN_BUILD_S * SLOW_HOST < LIMIT_S


@pytest.mark.parametrize("minutes,build,count", [(OWN_BUILD_S // 60, "none", 1), (OWN_BUILD_S // 60 + 1, "shared", 1), (37, "shared", 2), (73, "shared", 3)])
def test_a_list_takes_the_jobs_its_own_tests_need(minutes, build, count):
    times = {"test_slow.py::t%d" % i: 10.0 for i in range(6 * minutes)}
    got = sim_pack.pack("files sim/tests/test_slow.py", {**times, **_table(*[60.0] * 100)})   # the others are not in it
    assert (got["build"], got["count"]) == (build, count)
    assert json.loads(got["shards"]) == [{"id": i, "of": count, "nightly": False, "list": True} for i in range(count)]


def test_a_full_run_shares_one_build_and_carries_its_lane():
    got = sim_pack.pack("full", _table(*[60.0] * 100), nightly=True)
    assert (got["mode"], got["build"], got["count"]) == ("full", "shared", 3)
    assert json.loads(got["shards"]) == [{"id": i, "of": 3, "nightly": True} for i in range(3)]


def test_no_work_still_names_one_shard():
    got = sim_pack.pack("none", shard.load_times())
    assert (got["mode"], got["build"], got["count"]) == ("none", "none", 1)
    assert json.loads(got["shards"]) == [{"id": 0, "of": 1, "nightly": False}]


@pytest.mark.parametrize("plan", ["", "files", "files ", "full sim/tests/test_a.py", "half"])
def test_an_unknown_plan_is_refused(plan):
    with pytest.raises(ValueError):
        sim_pack.pack(plan, {})
    done = subprocess.run([sys.executable, os.path.join(ROOT, "ci", "sim_pack.py"), plan], capture_output=True, text=True)
    assert done.returncode != 0 and done.stdout == ""   # and the plan job with it


# -- sim-tests.yml --

def _jobs():
    with open(os.path.join(ROOT, ".github", "workflows", "sim-tests.yml")) as f:
        return yaml.safe_load(f)["jobs"]


def test_every_output_of_the_packing_leaves_the_plan_job():
    outputs = _jobs()["plan"]["outputs"]
    for name in sim_pack.pack("full", _table(1.0)):
        assert outputs[name] == "${{ steps.plan.outputs.%s }}" % name


def test_the_programs_are_built_once_either_in_the_build_job_or_in_the_one_shard():
    jobs = _jobs()
    shared = "needs.plan.outputs.build != 'none'"
    own, *work = jobs["build"]["steps"]
    assert own["if"] == "needs.plan.outputs.build == 'none'" and own["run"].startswith("echo ")
    assert len(work) == 3 and [s["if"] for s in work] == [shared] * 3
    steps = [s for s in jobs["sim"]["steps"] if "sim-programs" in str(s) or "build_all" in str(s)]
    assert [s["if"] for s in steps] == ["needs.plan.outputs.build == 'none'"] + ["needs.plan.outputs.build != 'none'"] * 2
    assert steps[0]["run"] == "sim/build_all.sh" and "sim/build_all.sh" in work[1]["run"]


def test_no_job_the_shards_need_is_skipped_when_there_is_work():
    # the forge skips a job with a matrix from `needs` when a needed job was skipped, whatever its `if` says (run 1293)
    jobs = _jobs()
    assert jobs["sim"]["needs"] == ["plan", "build"] and "if" not in jobs["plan"]
    assert jobs["build"]["if"] == "needs.plan.outputs.mode != 'none'"
    assert jobs["sim"]["if"] == ("${{ !cancelled() && needs.plan.result == 'success' && needs.plan.outputs.mode != 'none'"
                                 " && needs.build.result == 'success' }}")


@pytest.mark.parametrize("plan,build,sim,code", [
    ("success", "success", "success", 0),
    ("success", "success", "skipped", 1),
    ("success", "skipped", "skipped", 1),
    ("success", "success", "", 1),
    # red already, by the job that failed
    ("success", "success", "failure", 0),
    ("success", "failure", "skipped", 0),
    ("success", "success", "cancelled", 0),
])
def test_a_planned_run_that_ran_no_test_fails(plan, build, sim, code):
    job = _jobs()["tests-ran"]
    assert job["needs"] == ["plan", "build", "sim"]
    assert job["if"] == "${{ !cancelled() && needs.plan.outputs.mode != 'none' }}"
    step, = job["steps"]
    assert step["env"] == {n.upper(): "${{ needs.%s.result }}" % n for n in job["needs"]}
    done = subprocess.run(["bash", "-e", "-c", step["run"]], capture_output=True, text=True,
                          env={"PATH": os.environ["PATH"], "PLAN": plan, "BUILD": build, "SIM": sim})
    assert done.returncode == code, done.stdout


def test_the_build_script_builds_every_sim_environment_and_fails_with_the_build(tmp_path):
    pio = tmp_path / "pio"
    pio.write_text('#!/bin/sh\nif [ "$1" = project ]; then echo \'[["env:sim_a", []], ["env:board", []], ["env:sim_b", []]]\'; exit; fi\n'
                   'echo "pio $*"; exit $PIO_EXIT\n')
    pio.chmod(0o755)
    for code in (0, 3):
        done = subprocess.run([os.path.join(ROOT, "sim", "build_all.sh")], capture_output=True, text=True,
                              env=dict(os.environ, PATH="%s:%s" % (tmp_path, os.environ["PATH"]), PIO_JOBS="2", PIO_EXIT=str(code)))
        assert done.returncode == code and "pio run -j 2 -e sim_a -e sim_b\n" in done.stdout
