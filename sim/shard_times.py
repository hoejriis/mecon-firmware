#!/usr/bin/env python3
"""The measured time of each simulated-board test, for sim/shard.py, from the logs of one CI run.

    sim/shard_times.py <shard log> [<shard log> ...] > sim/shard_times.json

Each shard's job log has a time stamp on every line, and pytest -v prints one line per test as it ends. A test's time
is the gap since the line before it, so set-up and fixtures count with the test they belong to. A test that is not in
the logs (new, or failed in that run) gets the median when the suite is split. Refresh the file when a shard's time
drifts far from the others: download the four sim jobs' logs of a green run (gh api
repos/<owner>/<repo>/actions/jobs/<id>/logs) and run this on them."""
import datetime
import json
import re
import sys

LINE = re.compile(r"^(\S+Z) sim/tests/(test_\w+\.py::\S+) (PASSED|FAILED|SKIPPED|XFAIL|XPASS|ERROR)")
START = re.compile(r"^(\S+Z) collected ")


def stamp(s):
    return datetime.datetime.strptime(s[:26].rstrip("Z"), "%Y-%m-%dT%H:%M:%S.%f")


def times(paths):
    out = {}
    for path in paths:
        prev = None
        with open(path, errors="replace") as f:
            for line in f:
                m = LINE.match(line)
                if m:
                    t = stamp(m.group(1))
                    if prev is not None and m.group(3) in ("PASSED", "XFAIL", "XPASS"):
                        out[m.group(2)] = round((t - prev).total_seconds(), 1)
                    prev = t
                    continue
                m = START.match(line)
                if m:
                    prev = stamp(m.group(1))
    return out


if __name__ == "__main__":
    t = times(sys.argv[1:])
    if not t:
        sys.exit("no test lines found: are these the sim jobs' logs?")
    json.dump(dict(sorted(t.items())), sys.stdout, indent=0)
    sys.stdout.write("\n")
