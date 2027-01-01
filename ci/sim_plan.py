#!/usr/bin/env python3
"""Which simulated-board tests a pull request runs (the Simulated boards workflow; #30: the runners are shared and limited).

    sim_plan.py <file listing the changed paths, one per line>
    sim_plan.py --programs "<a line printed by the first form>"

Prints one line: `full`, `none`, or `files <shards> <entry> ...`, an entry being a test file or `role=<role>`: every test that
boots the role (sim/boots.py). `pytest sim/tests --plan "<entry> ..." --shard <i>/<shards>` runs it. Which rule added what
goes to stderr, one line per changed path.

The second form prints which programs that plan's build needs (Issue #257): `all`, `none` (its tests start no node) or the
sim environments, from the node kinds sim/boots.py reads for the selected tests. `all` for a full run and whenever the
reading cannot tell.

- full: a change to anything the simulated boards are built from or run on (FULL below), to a firmware source the map
  places in SHARED or does not place at all. The suite is integration tests: a change in a shared helper breaks tests
  named for another area. A dispatch, a full-ci pull request and a push to main that needs the full set
  (ci/main_inherit.py) run full without asking this script.
- full also for a changed module every test runs through: one the harness or conftest.py imports, directly or through
  another module, by whole module name (the harness imports tools/bench/meshcore_companion.py, which imports tools/mecon_iface.py).
- files, for a firmware source (src/, examples/, variants/; Issue #44): ci/sim_areas.py places every tracked source in
  SHARED (full, above), in a role (the tests that boot that role, and the shared mesh tests; Issue #171), in an area (the area's test files, and every test that names the file: by its base name, by its
  whole path for a name too common to tell apart), or in the set the simulator never builds. A source of that last set
  adds no test of its own: the other boards' variants are covered by the board builds, a hardware-only class has no
  simulated build. Two exceptions are kept because tests read them: every src/ and examples/ file runs the CLI reference
  check (it walks the sources), and a board's platformio.ini runs the board-plan and bench-offset checks (they read every
  variants/*/platformio.ini). A file in two areas runs both. sim/tests/test_sim_areas.py fails, naming the file, for a
  tracked source in none of the three places.
- files, for docs/contract/: a schema or fixture runs the tests that name it and the tests that load a schema by a name they
  build (the conformance tests: the result schemas, the device interface). OPERATIONS.md runs the operation matrix check.
- files, for sim/mutants/: a topic file runs the tests its mutants name (`sim/mutate.sh --files`) and the checks of the
  mutation scripts: a mutant is only as good as the test it names. The mutation workflow runs the mutants themselves.
- files, for docs/: the tests read docs/ui/ and docs/UI.md (the capture check), docs/CLI_REFERENCE.md (the reference check)
  and the operation matrix by a path they build at run time, so those are mapped in sim_areas.DOCS. No
  test or tool reads any other file under docs/ (checked over sim/, tools/ and ci/, and test_sim_areas.py keeps it so), and a
  test whose text only mentions one in a docstring is no reason to run it: such a file adds no test.
- files, for anything else not in FULL: the test files that name a changed file, by its name or, for a Python file, its
  module name (some tests read workflows, ci/ files and tools/ modules, and a test file can import another's fixtures), or,
  for a file that is not Python, its directory (a test that reads every workflow by a pattern; not for the files in
  sim_areas.NO_DIRECTORY_MATCH, which no test opens), and every changed test file itself. The list is split
  over as many shards as its measured time (sim/shard_times.json) needs, at most the six of a full run.
- none: no test names a changed file or its directory. Name matching sees literal names only: a test that builds a
  path at run time from parts is not seen, which is why the nightly run runs every test on main.
"""
import json
import math
import os
import re
import subprocess
import sys

import sim_areas

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sim"))
import boots  # noqa: E402

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
TESTS = "sim/tests/"
FULL = ("lib/", "boards/", "arch/", "bin/", "platformio.ini",
        ".github/workflows/sim-tests.yml", "ci/sim_plan.py", "ci/sim_areas.py")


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


CONTRACT = "docs/contract/"
MUTANTS = "sim/mutants/"
# a schema loaded by a name built at run time: mecon_schema.load(op + ".result.json")
BUILT_SCHEMA_NAME = re.compile(r"mecon_schema\.load\((?![\"'][^\"']*[\"']\s*\))")


def contract_tests(c, tests):
    """The conformance tests of a file under docs/contract/ (a document is in sim_areas.DOCS, or read by no test)."""
    if c.endswith(".md"):
        return set()
    base = os.path.basename(c)
    return {t for t, text in tests.items() if base in text or BUILT_SCHEMA_NAME.search(text)}


def mutant_targets():
    """{topic file: the test files its mutants name}, as sim/mutate.sh resolves them."""
    out = subprocess.run(["sh", "sim/mutate.sh", "--files"], cwd=ROOT, check=True, capture_output=True, text=True).stdout
    topics = {}
    for line in out.splitlines():
        _, topic, _, targets = line.split("\t")
        topics.setdefault(topic, set()).update(t.split("::")[0] for t in targets.split() if t.startswith(TESTS))
    return topics


def plan(changed, tests, shared="", why=None, targets=mutant_targets):
    """changed: repository paths. tests: {test file path: its text}. shared: the text of what every test runs through (the
    harness and conftest.py). why: a list that gets one line per changed path, the rule that placed it. Returns "full",
    "none" or a sorted list of test files and "role=<role>" entries."""
    picked, topics = set(), None
    why = [] if why is None else why

    def full(c, rule):
        why.append("%s: %s -> every test" % (c, rule))
        return "full"

    def add(c, rule, got):
        picked.update(got)
        why.append("%s: %s -> %s" % (c, rule, " ".join(sorted(got)) or "no test"))

    for c in changed:
        base = os.path.basename(c)
        if c.startswith(sim_areas.FIRMWARE):
            kind, names = sim_areas.place(c)
            if kind == "shared":
                return full(c, "SHARED")
            if kind is None:
                return full(c, "not placed in ci/sim_areas.py")
            got = set(sim_areas.SOURCE_SCANNERS) if c.startswith(("src/", "examples/")) else set()
            if kind == "roles":
                got |= {"role=" + r for r in names} | set(sim_areas.ROLE_SHARED_TESTS)
            for a in names if kind == "areas" else ():
                got |= set(sim_areas.AREAS[a]["tests"])
            if kind != "not_built":
                # and a test that names the file: one that reads its text (a stricter name for a generic one)
                needle = c if base in sim_areas.GENERIC else base
                got |= {t for t, text in tests.items() if needle in text}
            elif base == "platformio.ini":
                got |= set(sim_areas.INI_TESTS)   # a board's own file: no simulated build, but tests read the ini files
            add(c, {"roles": "role ", "areas": "area ", "not_built": "not built by the simulator"}[kind] + ", ".join(names), got)
            continue
        if c.startswith(MUTANTS):
            if topics is None:
                topics = targets()
            add(c, "the tests its mutants name", {t for t in topics.get(c, ()) if t in tests}
                | {t for t, text in tests.items() if "mutate.sh" in text or "mutate_select" in text})
            continue
        if c.startswith(FULL) or (c.startswith("sim/") and not c.startswith(TESTS)):
            return full(c, "the build or the harness")
        if c.startswith("docs/"):
            # The documents the tests read are in sim_areas.DOCS (they build the path at run time, so a name match cannot
            # see them). No other file under docs/ is read by any test; a test's text that merely mentions one (a docstring,
            # a comment) is no reason to run it.
            got = contract_tests(c, tests) if c.startswith(CONTRACT) else set()
            for prefix, want in sim_areas.DOCS.items():
                if c == prefix or (prefix.endswith("/") and c.startswith(prefix)):
                    got |= set(want)
            add(c, "contract conformance" if c.startswith(CONTRACT) else "a document", got)
            continue
        if c.startswith(TESTS) and not (base.startswith("test_") and base.endswith(".py")):
            return full(c, "shared by every test file")   # conftest.py and helpers
        names = {base} | ({base[:-3]} if base.endswith(".py") else set())
        if base.endswith(".py") and word(base[:-3], shared):
            return full(c, "a module the harness imports")
        # a changed test file itself (a deleted one has nothing to run), and every test file that names the changed one: one
        # that reads it, or imports it (a test file can import another's fixtures)
        got = ({c} if c in tests else set()) | {t for t, text in tests.items() if any(n in text for n in names)}
        # a data file: also every test that names its directory (one that reads all the workflows by a pattern)
        d = os.path.dirname(c)
        if d and not base.endswith(".py") and c not in sim_areas.NO_DIRECTORY_MATCH:
            got |= {t for t, text in tests.items() if word(d, text)}
        add(c, "the tests that name it", got)
    return sorted(picked) if picked else "none"


def estimate(entries, times, known=None, unknown=60.0):
    """Seconds the planned tests take, from sim/shard_times.json ({"<test file>::<test>": seconds}); a planned file with no
    measured test counts as `unknown` seconds. known: sim/boots.py's reading of the tests, needed for a role entry."""
    if known is None and any(e.startswith("role=") for e in entries):
        known = boots.load()
    files = {os.path.basename(e) for e in entries if not e.startswith("role=")}
    measured = {k.split("::")[0] for k in times}
    return (sum(v for k, v in times.items() if k.split("::")[0] in files or (known and boots.selects(entries, k, known)))
            + unknown * len(files - measured))


# one shard of a full run takes about this long: a list gets as many shards as it needs, up to a full run's
SHARD_S = 25 * 60
MAX_SHARDS = 6


def shards(entries, times, limit=SHARD_S):
    """How many shards run a list."""
    return max(1, min(MAX_SHARDS, math.ceil(estimate(entries, times) / limit)))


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


def line(p, times):
    """The plan as the workflow reads it: full, none, or files <shards> <entry> ..."""
    return p if isinstance(p, str) else "files %d %s" % (shards(p, times), " ".join(p)) if p else "none"


def programs(planned, known=None, env_of=None):
    """What the build builds for a line of `line`: "all", "none" or "sim_<a> sim_<b> ...". Any doubt or error: "all"."""
    try:
        words = planned.split()
        if words == ["none"]:
            return "none"
        if len(words) < 3 or words[0] != "files":
            return "all"
        got = boots.programs(words[2:], known or boots.load(), boots.envs() if env_of is None else env_of)
        return "all" if got is None else " ".join(got) or "none"
    except Exception as e:  # noqa: BLE001 - an unknown answer builds everything
        print("programs: cannot tell (%s): every one" % type(e).__name__, file=sys.stderr)
        return "all"


def main(argv):
    if len(argv) == 3 and argv[1] == "--programs":
        print(programs(argv[2]))
        return
    if len(argv) != 2:
        sys.exit(__doc__)
    changed = [l.strip() for l in open(argv[1]) if l.strip()]
    why, times = [], shard_times()
    p = plan(changed, *load(), why) if changed else "full"
    for w in why or ["no list of changes: every test"]:
        print(w, file=sys.stderr)
    if not isinstance(p, str):
        print("estimated %.0f of %.0f minutes" % (estimate(p, times) / 60, sum(times.values()) / 60), file=sys.stderr)
    print(line(p, times))


if __name__ == "__main__":
    main(sys.argv)
