#!/usr/bin/env python3
"""The measured time of each simulated-board test, for sim/shard.py and ci/sim_pack.py, from one full CI run.

    sim/shard_times.py <shard log or JUnit file> [...] > sim/shard_times.json

The nightly keeps each shard's JUnit file for three days (the artifacts night-<shard>, sim-tests.yml); a .xml argument is
read as one, and holds each test's time with its set-up and teardown. Any other argument is a job log: each shard's job log has a time stamp on every line, and pytest -v prints one line per test as it ends. A test's time
is the gap since the line before it, so set-up and fixtures count with the test they belong to. A test that is not in
the logs (new, or failed in that run) gets the median when the suite is split. Refresh the file when a shard's time
drifts far from the others or from its plan: give this every shard of one green run."""
import datetime
import json
import re
import sys
import xml.etree.ElementTree as ET

LINE = re.compile(r"^(\S+Z) sim/tests/(test_\w+\.py::\S+) (PASSED|FAILED|SKIPPED|XFAIL|XPASS|ERROR)")
START = re.compile(r"^(\S+Z) collected ")


def stamp(s):
    return datetime.datetime.strptime(s[:26].rstrip("Z"), "%Y-%m-%dT%H:%M:%S.%f")


def junit_times(path):
    """{test id: seconds} of the tests that passed, from a JUnit file (classname "sim.tests.test_x")."""
    return {"%s.py::%s" % (c.get("classname").rpartition(".")[2], c.get("name")): round(float(c.get("time")), 1)
            for c in ET.parse(path).getroot().iter("testcase")
            if not any(c.find(k) is not None for k in ("failure", "error", "skipped"))}


def times(paths):
    out = {}
    for path in paths:
        if path.endswith(".xml"):
            out.update(junit_times(path))
            continue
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
        sys.exit("no test times found: are these the sim jobs' logs or JUnit files?")
    json.dump(dict(sorted(t.items())), sys.stdout, indent=0)
    sys.stdout.write("\n")
