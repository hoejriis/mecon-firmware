#!/usr/bin/env python3
"""Which simulated-board tests a pull request runs (the Simulated boards workflow; #30: the runners are shared and limited).

    sim_plan.py <file listing the changed paths, one per line>

Prints one line: `full`, `none`, or `files <test file> ...`.

- full: a change to anything the simulated boards are built from or run on (FULL below). The suite is integration
  tests: a change in one helper breaks tests named for another area, so a firmware change runs every test. main, a
  dispatch and a full-ci pull request run full without asking this script.
- full also for a changed module every test runs through: one the harness or conftest.py imports, directly or through
  another module, by whole module name (the harness imports tools/bench/meshcore_companion.py, which imports tools/mecon_iface.py).
- files: a change to nothing in FULL runs the test files that name a changed file, by its name or, for a Python file,
  its module name (some tests read workflows, ci/ files and tools/ modules, and a test file can import another's
  fixtures), or, for a file that is not Python, its directory (a test that reads every workflow by a pattern), and
  every changed test file itself. They run in one job, so a set estimated (sim/shard_times.json) above one shard's
  time runs full instead, on the six shards.
- none: no test names a changed file or its directory. Name matching sees literal names only: a test that builds a
  path at run time from parts is not seen, which is why main runs every test on each merge.
"""
import json
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
TESTS = "sim/tests/"
FULL = ("src/", "examples/", "variants/", "lib/", "boards/", "arch/", "bin/", "platformio.ini", "docs/",
        ".github/workflows/sim-tests.yml", "ci/sim_plan.py")


def word(name, text):
    return re.search(r"(?<![\w.])" + re.escape(name) + r"(?![\w])", text) is not None


def shared_closure(shared, modules):
    """shared: the text of the harness and conftest.py. modules: {module name: its text} for every Python module a test
    could import (tools/, sim/). Returns shared with the text of every module it imports, directly or not, appended."""
    added, grew = set(), True
    while grew:
        grew = False
        for name, text in sorted(modules.items()):
            if name not in added and word(name, shared):
                added.add(name)
                shared += "\n" + text
                grew = True
    return shared


def plan(changed, tests, shared=""):
    """changed: repository paths. tests: {test file path: its text}. shared: the text of what every test runs through (the
    harness and conftest.py). Returns "full", "none" or a sorted list of test files."""
    picked = set()
    for c in changed:
        if c.startswith(FULL) or (c.startswith("sim/") and not c.startswith(TESTS)):
            return "full"
        base = os.path.basename(c)
        if c.startswith(TESTS) and not (base.startswith("test_") and base.endswith(".py")):
            return "full"   # conftest.py and helpers are shared by every test file
        names = {base} | ({base[:-3]} if base.endswith(".py") else set())
        if base.endswith(".py") and word(base[:-3], shared):
            return "full"   # a module the harness imports: every test runs through it
        if c in tests:
            picked.add(c)   # a changed test file itself (a deleted one has nothing to run)
        # and every test file that names it: one that reads it, or imports it (a test file can import another's fixtures)
        picked |= {t for t, text in tests.items() if any(n in text for n in names)}
        # a data file: also every test that names its directory (one that reads all the workflows by a pattern)
        d = os.path.dirname(c)
        if d and not base.endswith(".py"):
            picked |= {t for t, text in tests.items() if word(d, text)}
    return sorted(picked) if picked else "none"


def estimate(files, times, unknown=60.0):
    """Seconds the test files take, from sim/shard_times.json ({"<test file>::<test>": seconds}); a file with no measured
    test counts as `unknown` seconds."""
    total = 0.0
    for f in files:
        key = os.path.basename(f) + "::"
        measured = [v for k, v in times.items() if k.startswith(key)]
        total += sum(measured) if measured else unknown
    return total


# files mode runs its files in one job: above one full shard's measured time (about 25 min) the six shards finish sooner
FILES_LIMIT_S = 25 * 60


def capped(p, times, limit=FILES_LIMIT_S):
    """The plan, or "full" for a list of files estimated to take longer than `limit` seconds in one job."""
    return "full" if not isinstance(p, str) and estimate(p, times) > limit else p


def main(argv):
    if len(argv) != 2:
        sys.exit(__doc__)
    changed = [l.strip() for l in open(argv[1]) if l.strip()]
    d = os.path.join(ROOT, TESTS)
    tests = {TESTS + f: open(os.path.join(d, f), encoding="utf-8").read()
             for f in sorted(os.listdir(d)) if f.startswith("test_") and f.endswith(".py")}
    shared = "".join(open(os.path.join(ROOT, "sim", f), encoding="utf-8").read()
                     for f in sorted(os.listdir(os.path.join(ROOT, "sim"))) if f.endswith(".py"))
    shared += open(os.path.join(d, "conftest.py"), encoding="utf-8").read()
    modules = {}
    for top in ("tools", "sim"):
        for dirpath, _, files in os.walk(os.path.join(ROOT, top)):
            if "/tests" in dirpath.replace(os.sep, "/")[len(ROOT):]:
                continue
            for f in files:
                if f.endswith(".py") and f != "__init__.py":
                    modules[f[:-3]] = open(os.path.join(dirpath, f), encoding="utf-8", errors="replace").read()
    shared = shared_closure(shared, modules)
    p = plan(changed, tests, shared) if changed else "full"
    if not isinstance(p, str):
        p = capped(p, json.load(open(os.path.join(ROOT, "sim", "shard_times.json"), encoding="utf-8")))
    print(p if isinstance(p, str) else "files " + " ".join(p))


if __name__ == "__main__":
    main(sys.argv)
