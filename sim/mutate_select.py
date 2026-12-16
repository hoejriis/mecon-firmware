#!/usr/bin/env python3
"""Pick the mutants the mutation workflow runs (maintainer's rule, 2026-12-07: the full set weekly, a spot check otherwise).

    sim/mutate_select.py full
    sim/mutate_select.py spot <file listing the changed paths, one per line> [<diff of sim/mutants>]

Prints mutant names, one per line. `full` is every mutant. `spot` is the mutants in the changed code:
- a mutant whose mutated file changed;
- a mutant this change adds or edits (the optional third argument is the diff of sim/mutants). Without that diff, every
  mutant of a changed topic file counts as edited.
A changed test alone selects nothing: the weekly full run and the `full-ci` label cover a weakened test.

A change to a large shared file touches many mutants, and every open PR then queues for the same hosted runners. So the
mutants the change adds or edits always run, and the rest of the spot set is thinned to SPOT_MAX in all, an even spread.
The weekly full run still runs every one.

When the mutation machinery itself changed (the paths in SMOKE_TRIGGERS), the spot set also takes a smoke set: the first
mutant of SMOKE_MAX topic files spread evenly over them, so a broken driver or harness shows on the PR rather than in the
weekly run. Not of every topic file: that was 134 mutants, 34 jobs and about 8 runner-hours for a pull request that
changed only the workflow (#30); a broken driver breaks any mutant, and the weekly run still runs every one."""
import re
import subprocess
import sys

SPOT_MAX = 40
SMOKE_MAX = 8   # two batches

# Only the mutation machinery itself: a change to the simulator build or harness (platformio.ini, variants/sim/, the
# harness) is run by the Simulated boards workflow on the same pull request, and the weekly full run covers the rest.
SMOKE_TRIGGERS = ("sim/mutate.sh", "sim/mutate_select.py", ".github/workflows/mutation.yml")


def mutants():
    out = subprocess.run(["sh", "sim/mutate.sh", "--files"], check=True, capture_output=True, text=True).stdout
    rows = [line.split("\t") for line in out.splitlines()]
    bad = [r for r in rows if len(r) != 4]
    if bad:   # anything else on stdout would silently drop or invent mutants
        sys.exit("mutate.sh --files printed a line that is not a mutant: %r" % ("\t".join(bad[0]),))
    return [(name, topic, path, targets.split()) for name, topic, path, targets in rows]


def touched(changed, path):
    return any(c == path or (path.endswith("/") and c.startswith(path)) for c in changed)


def smoke_set(rows):
    """The first mutant of SMOKE_MAX topic files, an even spread from the first topic to the last."""
    firsts, seen = [], set()
    for name, topic, _, _ in rows:
        if topic not in seen:
            seen.add(topic)
            firsts.append(name)
    if len(firsts) <= SMOKE_MAX:
        return set(firsts)
    return {firsts[round(i * (len(firsts) - 1) / (SMOKE_MAX - 1))] for i in range(SMOKE_MAX)}


def main():
    mode = sys.argv[1]
    rows = list(mutants())
    if mode == "full":
        names = [r[0] for r in rows]
    else:
        changed = [l.strip() for l in open(sys.argv[2]) if l.strip()]
        new = None
        if len(sys.argv) > 3:
            new = set(re.findall(r"^\+mutate (\S+)", open(sys.argv[3]).read(), re.M))
        always, by_source = [], []
        smoke = smoke_set(rows) if any(c.startswith(SMOKE_TRIGGERS) for c in changed) else set()
        for name, topic, path, targets in rows:
            if (new is not None and name in new) or name in smoke or (new is None and touched(changed, topic)):
                always.append(name)
            elif touched(changed, path):
                by_source.append(name)
        room = max(0, SPOT_MAX - len(always))
        step = len(by_source) / room if room and len(by_source) > room else 1
        kept = {by_source[int(i * step)] for i in range(min(room, len(by_source)))}
        keep = set(always) | kept
        names = [r[0] for r in rows if r[0] in keep]
    print("\n".join(names))


if __name__ == "__main__":
    main()
