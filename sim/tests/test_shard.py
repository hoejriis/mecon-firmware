"""sim/shard.py: every test runs in exactly one shard, so splitting the suite cannot quietly drop one, and the split stays
even. Uses only the time table and made-up ids: no simulated board is started."""
import os
import re
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import shard  # noqa: E402

SHARDS = 6   # as the matrix in .github/workflows/sim-tests.yml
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
    # a full run's plan (the plan job) lists every shard
    assert "ids='%s'" % " ".join(str(i) for i in range(SHARDS)) in wf
    assert re.search(r"pytest sim/tests --shard \$\{\{ matrix\.shard\.id \}\}/%d\b" % SHARDS, wf)
    assert "shards=%d; if" % SHARDS in wf   # the nightly's report expects every shard
