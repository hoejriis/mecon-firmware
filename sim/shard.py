#!/usr/bin/env python3
"""The simulated-board suite in shards, split by test, so the shards take about the same time.

    python3 -m pytest sim/tests --shard <index>/<count>    runs one shard (the option is sim/tests/conftest.py's)
    sim/shard.py <count>                                   prints each shard's expected seconds, from sim/shard_times.json

Every shard collects the whole suite and keeps its own part, so a test is never dropped: each one lands in exactly one
shard. Tests go to the shard with the least time so far, slowest first, ties broken by test id, so the split is the same
on every runner. sim/shard_times.json holds what one run measured (sim/shard_times.py); a test not in it counts as the
median. A split by file let one file of 36 minutes set the whole run's pace."""
import json
import os
import statistics
import sys

TIMES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "shard_times.json")


def load_times(path=TIMES):
    with open(path) as f:
        return json.load(f)


def assign(ids, count, times):
    """Returns ([ids of each shard], [expected seconds of each shard]). ids are pytest node ids relative to sim/tests
    ("test_x.py::test_y[param]")."""
    default = statistics.median(times.values()) if times else 1.0
    out = [[] for _ in range(count)]
    load = [0.0] * count
    for t in sorted(ids, key=lambda t: (-times.get(t, default), t)):
        i = load.index(min(load))
        out[i].append(t)
        load[i] += times.get(t, default)
    return out, load


def parse(spec):
    """"<index>/<count>" -> (index, count), refused unless 0 <= index < count."""
    index, count = (int(x) for x in spec.split("/"))
    if count < 1 or not 0 <= index < count:
        raise ValueError("shard %s: want <index>/<count> with 0 <= index < count" % spec)
    return index, count


if __name__ == "__main__":
    t = load_times()
    count = int(sys.argv[1]) if len(sys.argv) > 1 else 4
    for i, s in enumerate(assign(list(t), count, t)[1]):
        print("shard %d: %5.0f s (%.0f min)" % (i, s, s / 60))
