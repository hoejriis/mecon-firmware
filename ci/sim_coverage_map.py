#!/usr/bin/env python3
"""Which firmware sources each simulated-board test file executes, measured (Issue #190; the map Issue #192 selects by).

    sim_coverage_map.py <coverage dir> [--sha SHA] [--made-at ISO-TIME]   > sim-coverage-map.json

The coverage dir is $SIM_COVERAGE_DIR of a run of the coverage build (sim/build.sh with SIM_COVERAGE=1): one directory
per test file (sim/harness.py, coverage_prefix), each holding the gcov counts (.gcda) its nodes wrote, under the
object's absolute path. The notes file (.gcno) of each object is taken from the build directory beside it in the
repository, linked next to the counts, and gcov reads the pair as JSON. A source counts for a test file when gcov
reports at least one executed line of it; headers count as themselves (an inline function runs in the header). Only
files in the repository are kept, never the toolchain's or a library's from the PlatformIO packages.

Prints {"sha": ..., "made_at": ..., "tests": [every test file with a directory], "without_data": [those of them where no source ran],
"map": {source: [test files]}}. A test file that started no simulated node has no directory and is in no list: the
plan finds its tests by name, as before.
"""
import json
import os
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
CHUNK = 200   # gcda files per gcov call


def json_documents(text):
    """Every JSON object in gcov's --stdout output (one per input file, one after another)."""
    dec, i, out = json.JSONDecoder(), 0, []
    while True:
        while i < len(text) and text[i].isspace():
            i += 1
        if i >= len(text):
            return out
        doc, i = dec.raw_decode(text, i)
        out.append(doc)


def repo_path(path, cwd, repo):
    """A path gcov reports, as a repository path, or None for a file outside the repository."""
    full = os.path.normpath(path if os.path.isabs(path) else os.path.join(cwd or repo, path))
    rel = os.path.relpath(full, repo)
    return None if rel == ".." or rel.startswith(".." + os.sep) or rel.startswith(".pio" + os.sep) else rel


def covered_sources(docs, repo):
    """The repository sources with at least one executed line, from gcov JSON documents."""
    out = set()
    for doc in docs:
        cwd = doc.get("current_working_directory")
        for f in doc.get("files", []):
            if any(line.get("count", 0) > 0 for line in f.get("lines", [])):
                rel = repo_path(f.get("file", ""), cwd, repo)
                if rel:
                    out.add(rel)
    return out


def build_map(per_test):
    """{test file: set of sources} -> the printed document's lists and map."""
    sources = {}
    for test, srcs in per_test.items():
        for s in srcs:
            sources.setdefault(s, set()).add(test)
    return {"tests": sorted(per_test), "without_data": sorted(t for t, s in per_test.items() if not s),
            "map": {s: sorted(t) for s, t in sorted(sources.items())}}


def counts_of(test_dir):
    """The .gcda files under one test file's directory."""
    found = []
    for base, _, names in os.walk(test_dir):
        found += [os.path.join(base, n) for n in names if n.endswith(".gcda")]
    return sorted(found)


def link_notes(gcda, test_dir):
    """Put the object's .gcno next to its counts. The counts sit at <test dir>/<object's absolute path>."""
    original = "/" + os.path.relpath(gcda, test_dir)
    notes = original[:-len(".gcda")] + ".gcno"
    target = gcda[:-len(".gcda")] + ".gcno"
    if not os.path.exists(target):
        if not os.path.exists(notes):
            return False
        try:
            os.link(notes, target)
        except OSError:
            with open(notes, "rb") as src, open(target, "wb") as dst:
                dst.write(src.read())
    return True


def run_gcov(files):
    r = subprocess.run(["gcov", "--json-format", "--stdout"] + files, capture_output=True, text=True, cwd=ROOT)
    if r.returncode != 0:
        raise RuntimeError("gcov failed (%d): %s" % (r.returncode, r.stderr[-500:]))
    return json_documents(r.stdout)


def collect(cov_dir, gcov=run_gcov):
    """{test file: set of sources} for every test file directory under cov_dir."""
    per_test = {}
    for name in sorted(os.listdir(cov_dir)):
        test_dir = os.path.join(cov_dir, name)
        if not os.path.isdir(test_dir) or not name.endswith(".py"):
            continue
        counts = counts_of(test_dir)
        files = [g for g in counts if link_notes(g, test_dir)]
        if counts and not files:
            # Not one count file found its notes: the build's directory is not where the counts say (another checkout
            # path). Every test would read as running nothing, so stop instead.
            raise RuntimeError("no notes file for any of %d count files of %s: is the build at the path the counts name?"
                               % (len(counts), name))
        srcs = set()
        for i in range(0, len(files), CHUNK):
            srcs |= covered_sources(gcov(files[i:i + CHUNK]), ROOT)
        per_test["sim/tests/" + name] = srcs
    return per_test


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    opt = lambda name: argv[argv.index(name) + 1] if name in argv else ""  # noqa: E731
    doc = {"sha": opt("--sha"), "made_at": opt("--made-at"), **build_map(collect(argv[1]))}
    json.dump(doc, sys.stdout, indent=1, sort_keys=True)
    print()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
