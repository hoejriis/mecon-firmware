"""sim/shard.py: every test runs in exactly one shard, so splitting the suite cannot quietly drop one, and the split stays
even. Uses only the time table and made-up ids: no simulated board is started."""
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import shard  # noqa: E402
import shard_times  # noqa: E402
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "ci"))
import sim_pack  # noqa: E402

SHARDS = sim_pack.shard_count(shard.load_times())   # as a full run's plan
HERE = os.path.dirname(os.path.abspath(__file__))


def test_every_test_is_in_exactly_one_shard():
    times = shard.load_times()
    ids = sorted(times) + ["test_new.py::test_not_measured_yet", "test_new.py::test_another[x]"]
    got = [t for s in shard.assign(ids, SHARDS, times)[0] for t in s]
    assert sorted(got) == sorted(ids)
    assert len(got) == len(set(got))


def test_the_split_is_the_same_whatever_order_the_tests_were_collected_in():
    times = shard.load_times()
    ids = sorted(times)
    assert shard.assign(ids, SHARDS, times)[0] == shard.assign(list(reversed(ids)), SHARDS, times)[0]


def test_no_shard_carries_much_more_than_its_share():
    times = shard.load_times()
    load = shard.assign(sorted(times), SHARDS, times)[1]
    assert max(load) < 1.1 * sum(load) / SHARDS, load


def test_a_slow_file_is_spread_over_several_shards():
    # one file once held 36 minutes of the suite and set the pace of the whole run when shards were whole files
    times = {"test_big.py::t%d" % i: 100.0 for i in range(12)}
    times.update({"test_small.py::s%d" % i: 1.0 for i in range(12)})
    parts, load = shard.assign(sorted(times), 4, times)
    assert sum(1 for p in parts if any(t.startswith("test_big.py") for t in p)) == 4
    assert max(load) - min(load) <= 1.0, load


def test_an_unmeasured_test_counts_as_the_median():
    times = {"a.py::x": 1.0, "a.py::y": 3.0, "a.py::z": 100.0}
    _, load = shard.assign(["a.py::x", "a.py::y", "a.py::z", "a.py::new"], 1, times)
    assert load == [107.0]


def test_a_shard_spec_is_checked():
    assert shard.parse("0/6") == (0, 6)
    assert shard.parse("5/6") == (5, 6)
    for bad in ("6/6", "-1/6", "0/0"):
        with pytest.raises(ValueError):
            shard.parse(bad)


def test_the_table_names_only_tests_that_exist():
    # a stale table only skews the split (an unknown id counts as the median), but a file named there that is gone
    # means the table needs a refresh
    files = {f for f in os.listdir(HERE) if f.startswith("test_") and f.endswith(".py")}
    named = {t.split("::")[0] for t in shard.load_times()}
    assert named <= files, sorted(named - files)


def test_the_workflow_runs_every_shard():
    wf = open(os.path.join(HERE, "..", "..", ".github", "workflows", "sim-tests.yml")).read()
    # the plan's matrix carries both numbers (ci/sim_pack.py), so a shard cannot split by another count than the plan's
    assert "pytest sim/tests --shard ${{ matrix.shard.id }}/${{ matrix.shard.of }} " in wf


def test_the_times_come_from_a_log_or_a_junit_file_alike(tmp_path):
    log = tmp_path / "shard.log"
    log.write_text("2026-12-31T07:51:11.0000000Z collected 3 items\n"
                   "2026-12-31T07:51:13.5000000Z sim/tests/test_x.py::test_a[repeater] PASSED [ 33%]\n"
                   "2026-12-31T07:51:14.0000000Z sim/tests/test_x.py::test_b FAILED [ 66%]\n"
                   "2026-12-31T07:51:14.0000000Z sim/tests/test_x.py::test_c SKIPPED (no) [100%]\n")
    xml = tmp_path / "night-0.xml"
    xml.write_text('<testsuites><testsuite><testcase classname="sim.tests.test_x" name="test_a[repeater]" time="2.500"/>'
                   '<testcase classname="sim.tests.test_x" name="test_b" time="9"><failure/></testcase>'
                   '<testcase classname="sim.tests.test_x" name="test_c" time="0"><skipped/></testcase></testsuite></testsuites>')
    assert shard_times.times([str(log)]) == shard_times.times([str(xml)]) == {"test_x.py::test_a[repeater]": 2.5}
