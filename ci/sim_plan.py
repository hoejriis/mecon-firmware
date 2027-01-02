#!/usr/bin/env python3
"""Which simulated-board tests a pull request runs (the Simulated boards workflow; #30: the runners are shared and limited).

    sim_plan.py <file listing the changed paths, one per line>

Prints one line: `full`, `none`, or `files <test file> ...`.

- full: a change to anything the simulated boards are built from or run on (FULL below), to a firmware source the map
  places in SHARED or does not place at all, or to docs/contract/ (the schemas and fixtures the tests load). The suite is
  integration tests: a change in a shared helper breaks tests named for another area. A dispatch, a full-ci pull request
  and a push to main that needs the full set (ci/main_inherit.py) run full without asking this script.
- full also for a changed module every test runs through: one the harness or conftest.py imports, directly or through
  another module, by whole module name (the harness imports tools/bench/meshcore_companion.py, which imports tools/mecon_iface.py).
- files, for a firmware source (src/, examples/, variants/; Issue #44): ci/sim_areas.py places every tracked source in
  SHARED (full, above), in an area (the area's test files, and every test that names the file: by its base name, by its
  whole path for a name too common to tell apart), or in the set the simulator never builds. A source of that last set
  adds no test of its own: the other boards' variants are covered by the board builds, a hardware-only class has no
  simulated build. Two exceptions are kept because tests read them: every src/ and examples/ file runs the CLI reference
  check (it walks the sources), and a board's platformio.ini runs the board-plan and bench-offset checks (they read every
  variants/*/platformio.ini). A file in two areas runs both. sim/tests/test_sim_areas.py fails, naming the file, for a
  tracked source in none of the three places.
- files, for docs/: the tests read docs/contract/ (full), docs/ui/ and docs/UI.md (the capture check) and
  docs/CLI_REFERENCE.md (the reference check) by a path they build at run time, so those are mapped in sim_areas.DOCS. No
  test or tool reads any other file under docs/ (checked over sim/, tools/ and ci/, and test_sim_areas.py keeps it so), and a
  test whose text only mentions one in a docstring is no reason to run it: such a file adds no test.
- files, for anything else not in FULL: the test files that name a changed file, by its name or, for a Python file, its
  module name (some tests read workflows, ci/ files and tools/ modules, and a test file can import another's fixtures), or,
  for a file that is not Python, its directory (a test that reads every workflow by a pattern; not for the files in
  sim_areas.NO_DIRECTORY_MATCH, which no test opens), and every changed test file itself. All files run in one job, which
  builds the programs too, so a set estimated (sim/shard_times.json) above what that job has time for (ci/sim_pack.py) runs
  full instead, on the shards: an area that shares tests with the LoRa suite is such a set.
- none: no test names a changed file or its directory. Name matching sees literal names only: a test that builds a
  path at run time from parts is not seen, which is why the nightly run runs every test on main.
"""
import json
import os
import re
import sys

import sim_areas
import sim_pack

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
TESTS = "sim/tests/"
QUARANTINE = "sim/quarantine.txt"   # a line in or out changes no test: only the list's own check runs
FULL = ("lib/", "boards/", "arch/", "bin/", "platformio.ini", "docs/contract/",
        ".github/workflows/sim-tests.yml", "ci/sim_plan.py", "ci/sim_areas.py", "ci/sim_pack.py")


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
        if c.startswith(sim_areas.FIRMWARE):
            kind, areas = sim_areas.place(c)
            if kind in (None, "shared"):
                return "full"   # a shared source, or one the map does not place
            base = os.path.basename(c)
            if c.startswith(("src/", "examples/")):
                picked |= set(sim_areas.SOURCE_SCANNERS)
            if kind == "areas":
                for a in areas:
                    picked |= set(sim_areas.AREAS[a]["tests"])
                # and a test that names the file: one that reads its text (a stricter name for a generic one)
                needle = c if base in sim_areas.GENERIC else base
                picked |= {t for t, text in tests.items() if needle in text}
            elif base == "platformio.ini":
                picked |= set(sim_areas.INI_TESTS)   # a board's own file: no simulated build, but tests read the ini files
            continue
        if c.startswith(FULL) or (c.startswith("sim/") and not c.startswith(TESTS) and c != QUARANTINE):
            return "full"
        if c.startswith("docs/"):
            # docs/contract/ is in FULL. The three documents the tests read are in sim_areas.DOCS (they build the path at run
            # time, so a name match cannot see them). No other file under docs/ is read by any test; a test's text that
            # merely mentions one (a docstring, a comment) is no reason to run it.
            for prefix, want in sim_areas.DOCS.items():
                if c == prefix or (prefix.endswith("/") and c.startswith(prefix)):
                    picked |= set(want)
            continue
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
        if d and not base.endswith(".py") and c not in sim_areas.NO_DIRECTORY_MATCH:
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


def capped(p, times, limit=sim_pack.OWN_BUILD_S):
    """The plan, or "full" for a list of files estimated to take longer than `limit` seconds in one job."""
    return "full" if not isinstance(p, str) and estimate(p, times) > limit else p


def load():
    """(tests, shared) for plan(), from the checkout."""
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
    return tests, shared_closure(shared, modules)


def shard_times():
    return json.load(open(os.path.join(ROOT, "sim", "shard_times.json"), encoding="utf-8"))


def main(argv):
    if len(argv) != 2:
        sys.exit(__doc__)
    changed = [l.strip() for l in open(argv[1]) if l.strip()]
    p = plan(changed, *load()) if changed else "full"
    if not isinstance(p, str):
        p = capped(p, shard_times())
    print(p if isinstance(p, str) else "files " + " ".join(p))


if __name__ == "__main__":
    main(sys.argv)
