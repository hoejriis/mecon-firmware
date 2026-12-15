#!/usr/bin/env python3
"""Which simulated-board tests a pull request runs (the Simulated boards workflow; #30: the runners are shared and limited).

    sim_plan.py <file listing the changed paths, one per line>

Prints one line: `full`, `none`, or `files <test file> ...`.

- full: a change to anything the simulated boards are built from or run on (FULL below), and any change it cannot place.
  The suite is integration tests: a change in one helper breaks tests named for another area, so a firmware change
  runs every test. main, a dispatch and a full-ci pull request run full without asking this script.
- full also for a changed file the harness or conftest.py names (a tools/ module the harness imports): every test runs
  through it.
- files: a change to nothing in FULL runs the test files that name a changed file, by its name or, for a Python file,
  its module name (some tests read workflows, ci/ files and tools/ modules, and a test file can import another's
  fixtures), and every changed test file itself.
- none: no test names a changed file.
"""
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
TESTS = "sim/tests/"
FULL = ("src/", "examples/", "variants/", "lib/", "boards/", "arch/", "bin/", "platformio.ini", "docs/",
        ".github/workflows/sim-tests.yml", "ci/sim_plan.py")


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
        if any(n in shared for n in names):
            return "full"   # a module the harness imports: every test runs through it
        if c in tests:
            picked.add(c)   # a changed test file itself (a deleted one has nothing to run)
        # and every test file that names it: one that reads it, or imports it (a test file can import another's fixtures)
        picked |= {t for t, text in tests.items() if any(n in text for n in names)}
    return sorted(picked) if picked else "none"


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
    p = plan(changed, tests, shared) if changed else "full"
    print(p if isinstance(p, str) else "files " + " ".join(p))


if __name__ == "__main__":
    main(sys.argv)
