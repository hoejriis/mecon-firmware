#!/usr/bin/env python3
"""How many jobs a simulator run takes (the plan job of sim-tests.yml, Issue #249).

    sim_pack.py <plan> [--nightly true|false]

<plan> is what ci/sim_plan.py printed (`full`, `none` or `files <entry> ...`), or `args` for a run by hand with pytest
arguments. Prints the plan job's outputs, one name=value per line:

- mode: the plan's first word. files: the entries of a list.
- build: `shared` when the `build` job builds the simulator programs and every shard takes them from there; `none` when the
  `build` job has nothing to do: a list short enough to leave its one job the time (OWN_BUILD_S) builds them there. A job of its
  own for a test or two ran 12 seconds after a build of 6 to 13 minutes.
- count, shards: the matrix of the `sim` job ([{"id": 0, "of": 5, "nightly": false}, ...]). A list's shards also say "list": true: its run has no
  matrix job for the gate to ask for (ci/shard_rerun.py).

A full run, and a list too long for one job with the build, takes the fewest shards at which none is expected to run over
TARGET_S, from the measured times of its tests in sim/shard_times.json. The number is not written down anywhere else: it follows the table, so a suite that grows gets another
shard when the table is refreshed. sim/shard.py then splits the tests over that number of shards."""
import argparse
import json
import math
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sim"))
import shard  # noqa: E402
import sim_plan  # noqa: E402

LIMIT_S = 45 * 60    # no job over this
FLOOR_S = 2 * 60     # and none under this
# What a job is packed to. On a busy host a shard ran up to 1.2 times its measured time (runs 1077-1283, December 2026).
TARGET_S = 36 * 60
BUILD_S = 12 * 60    # every sim_* program: 6 to 13 minutes in those runs
OWN_BUILD_S = TARGET_S - BUILD_S   # the most test time for a job that builds the programs itself


def shard_count(times, target=TARGET_S):
    """The fewest shards with no shard over target. A test longer than target gets a shard as long as it is, and what is left
    when that is less than FLOOR_S joins it: more shards would not make the run's longest job shorter."""
    if not times:
        return 1
    most = max(target, max(times.values()) + FLOOR_S)
    # With this many, a shard's even share is under FLOOR_S and its longest test fits beside it: `most` is always met by then.
    # The bound is for an assign() that is broken and spreads nothing: the loop then still ends.
    enough = min(len(times), math.ceil(sum(times.values()) / FLOOR_S))
    n = 1
    while n < enough and max(shard.assign(list(times), n, times)[1]) > most:
        n += 1
    return n


def pack(plan, times, nightly=False):
    """{output name: value} of a plan. Never an empty matrix: the `sim` job's `if` skips it, and an empty one can fail
    instead of skipping."""
    mode, _, files = plan.partition(" ")
    if mode not in ("full", "none", "files", "args") or bool(files.strip()) != (mode == "files"):
        raise ValueError("unexpected plan: %s" % plan)
    own_build = mode != "full"
    if mode == "files":
        times = sim_plan.planned(files.split(), times)
        own_build = sum(times.values()) <= OWN_BUILD_S
    count = 1 if own_build else shard_count(times)
    return {"mode": mode, "files": files, "build": "none" if own_build else "shared", "count": count,
            # The number of shards is in each job's name, where the gate reads it (ci/shard_rerun.py, Issue #177). The lane is
            # here because the forge evaluates runs-on itself, where a scheduled run's event reads as push (Issue #102).
            "shards": json.dumps([{"id": i, "of": count, "nightly": nightly, **({"list": True} if mode == "files" else {})}
                                  for i in range(count)])}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("plan")
    ap.add_argument("--nightly", choices=("true", "false"), default="false")
    args = ap.parse_args(argv)
    for name, value in pack(args.plan, shard.load_times(), args.nightly == "true").items():
        print("%s=%s" % (name, value))


if __name__ == "__main__":
    main()
