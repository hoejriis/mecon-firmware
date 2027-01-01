"""Which simulator tests and mutants a head that only merged main need not run again (Issue #221).

Pull requests merge one at a time, so each approved one merges main again before its turn, and every such merge is a new
head. The new head reuses the results of an earlier head of the same pull request where the two sides cannot interact.

- `decide`, in the changes job of ci.yml: finds the earlier head, prints reuse=<sha> (or nothing) and writes the answer on
  the head as the commit status `ci/reuse`. The called workflows cannot see the caller's outputs and read it back, so one
  run decides once.
- `sim`, in the plan job of sim-tests.yml: prints the plan (as ci/sim_plan.py does), less what the earlier head covers.
- `mutants`, in the list job of mutation.yml: prints the mutants of a list that still have to run.

An earlier head counts when
- the head is it plus merges (the first parents); what a merge brings in besides main is part of the change, below;
- the pull request's change is the same: the same added and removed lines, file by file, each against its own base;
- its newest `CI / gate` is success, so its simulator tests and mutants passed (or were themselves reused under this rule);
- neither the change nor main's commits since touch what decides here (MACHINERY).

The simulator then runs the tests that both sides select: main's commits since the earlier head's base, and the pull request.
A plan names test files and roles (ci/sim_plan.py); sim/boots.py says which tests a role and a file have in common.
A pull request whose plan is `full` selects every test, so there it runs those main's commits select. When main's commits
plan `full`, nothing is reused. A mutant is reused when main's commits change neither its file nor a test it runs, nor
anything a test it runs is planned for.
Board builds always run: two changes that each fit the size budget can overrun it together.

Any error, a missing record, or a doubt runs everything the change plans on its own.

Usage: reuse_head.py decide <base sha>
       reuse_head.py sim <base sha> <head sha> <file listing the changed paths>
       reuse_head.py mutants <base sha> <head sha> <file listing the mutants>
(environment: SERVER_URL, REPO, FORGE_TOKEN, GITHUB_RUN_ID; for decide also HEAD_SHA, EVENT, HEAVY and LABELLED)
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "sim")]
import boots  # noqa: E402
import heavy_gate  # noqa: E402
import main_inherit  # noqa: E402
import mutate_select  # noqa: E402
import sim_plan  # noqa: E402

RECORD = "ci/reuse"
SHA = r"[0-9a-f]{40}"
MACHINERY = ("ci/reuse_head.py", "ci/sim_plan.py", "ci/sim_areas.py", "sim/boots.py", "sim/mutate_select.py",
             "ci/heavy_gate.py", "ci/main_inherit.py",   # what a green gate means
             ".github/workflows/sim-tests.yml", ".github/workflows/mutation.yml")


def git(*args):
    return subprocess.check_output(("git",) + args, stderr=subprocess.DEVNULL).decode("utf-8", "surrogateescape")


def base_of(main, head):
    """The commit of main that head last took in. Raises when there is more than one."""
    bases = git("merge-base", "--all", main, head).split()
    if len(bases) != 1:
        raise ValueError("%d merge bases" % len(bases))
    return bases[0]


def files(a, b):
    return [l for l in git("diff", "--name-only", "--no-renames", a, b).splitlines() if l]


def change(base, head):
    """The diff without what moves when main moves: the blob ids and the line numbers. File names, modes and binary
    content stay in it."""
    out = git("diff", "-U0", "--binary", "--no-renames", "--no-color", "--no-ext-diff", "--no-textconv", base, head)
    return [l for l in out.split("\n") if not re.match(r"@@ -\d|index [0-9a-f]+\.\.[0-9a-f]+", l)]


def earlier_heads(head):
    """The heads that differ from this one by merges only, newest first."""
    while True:
        parents = git("rev-list", "--parents", "-n", "1", head).split()[1:]
        if len(parents) != 2:
            return
        head = parents[0]
        yield head


def find(main, head, gate):
    """(earlier head or "", why). gate(sha): the newest gate state of a commit."""
    base = base_of(main, head)
    ours, why = change(base, head), "it is not a merge into an earlier head"
    own = [f for f in files(base, head) if f in MACHINERY]
    if own:
        return "", "the pull request changes %s" % own[0]
    for earlier in earlier_heads(head):
        if change(base_of(main, earlier), earlier) != ours:
            return "", "the change is not the one of %s" % earlier[:8]
        state = gate(earlier)
        if state == "success":
            return earlier, "the same change passed there"
        why = "the gate of %s is %s" % (earlier[:8], state or "not set")
    return "", why


def recorded(statuses, run_id):
    """The earlier head this run's changes job wrote down, or nothing."""
    rows = [s for s in statuses if s.get("context") == RECORD and
            (s.get("description") or "").startswith("run %s: " % (run_id or "-"))]
    m = rows and re.fullmatch(r"run \S+: reuses (%s)" % SHA, max(rows, key=lambda s: s.get("id") or 0)["description"])
    return m.group(1) if m else ""


def has_role(plan):
    return not isinstance(plan, str) and any(e.startswith("role=") for e in plan)


def sim_files(ours, theirs, times, known=None):
    """What the simulator runs, from the two sides' plans: a list of plan entries, or None for the pull request's own plan.
    known: sim/boots.py's reading of the tests, needed where a side plans a role."""
    if theirs == "full":
        return None
    theirs = [] if theirs == "none" else theirs
    if ours == "none" or not theirs:
        return []
    if ours == "full":
        return theirs
    if known is None and (has_role(ours) or has_role(theirs)):
        known = boots.load()
    run = boots.both(ours, theirs, known) if known else [f for f in ours if f in theirs]
    # a file that both sides reach by a role runs whole: that can come to more than the pull request's own plan
    return None if sim_plan.estimate(run, times, known) > sim_plan.estimate(ours, times, known) else run


def mutants_left(names, rows, moved, theirs, known=None):
    """The mutants of names that main's commits can have changed the answer of. rows: (name, topic, mutated path, targets).
    moved: the paths main's commits change. theirs: their simulator plan. known: as in sim_files."""
    if theirs == "full":
        return list(names)
    planned = set(moved) | (set() if theirs == "none" else set(theirs))
    outside = any(f.startswith("tools/") for f in moved)   # the plan knows sim/tests only; the tools' tests import from tools/
    if known is None and has_role(theirs):
        known = boots.load()
    by_name, left = {r[0]: r for r in rows}, []
    for n in names:
        _, _, path, targets = by_name[n]
        tests = [t.split("::")[0] for t in targets]
        if mutate_select.touched(moved, path) or not tests or any(
                t in planned or (outside and not t.startswith(sim_plan.TESTS)) for t in tests) or (
                has_role(theirs) and any(t.startswith(sim_plan.TESTS) and boots.selects(theirs, t, known) for t in targets)):
            left.append(n)
    return left


def run_decide(main, env):
    if env.get("EVENT") not in ("pull_request", "pull_request_review") or env.get("HEAVY") != "true":
        return "", "this run plans no heavy job to save"
    if env.get("LABELLED") == "true":
        return "", "the full-ci label asks for everything"
    forge = heavy_gate.Forge(env)
    earlier, why = find(main, forge.head, lambda sha: main_inherit.gate_state(forge.server, forge.repo, sha, forge.token))
    if earlier:
        forge.post(RECORD, "success", "run %s: reuses %s" % (forge.run_id, earlier))
    return earlier, why


def theirs(main, head, env):
    """(earlier head, the paths main's commits change since its base) of this run, or ("", [])."""
    rows = main_inherit.all_statuses(env["SERVER_URL"], env["REPO"], head, env.get("FORGE_TOKEN", ""))
    earlier = recorded(rows, env.get("GITHUB_RUN_ID", ""))
    moved = files(base_of(main, earlier), base_of(main, "HEAD")) if earlier else []
    return ("", []) if set(moved) & set(MACHINERY) else (earlier, moved)


def run_sim(main, head, changed, env):
    """The files to run, or None for the pull request's own plan."""
    earlier, moved = theirs(main, head, env)
    if not earlier:
        return None, "no earlier head to reuse"
    loaded = sim_plan.load()
    other = sim_plan.plan(moved, *loaded)
    run = sim_files(sim_plan.plan(changed, *loaded), other, sim_plan.shard_times())
    if run is None:
        return None, "main's %d changed files since %s reach too much: nothing is reused" % (len(moved), earlier[:8])
    return run, "%s passed the simulator with this change; %d plan entries that main's %d changed files reach run again" % (
        earlier[:8], len(run), len(moved))


def run_mutants(main, head, names, env):
    earlier, moved = theirs(main, head, env)
    if not earlier:
        return names, "no earlier head to reuse"
    left = mutants_left(names, mutate_select.mutants(), moved, sim_plan.plan(moved, *sim_plan.load()))
    return left, "%s killed %d of these %d mutants with this change; %d run again" % (
        earlier[:8], len(names) - len(left), len(names), len(left))


def lines(path):
    with open(path, encoding="utf-8") as f:
        return [l.strip() for l in f if l.strip()]


def main(argv):
    what = argv[1] if len(argv) > 1 else ""
    if (what, len(argv)) not in (("decide", 3), ("sim", 5), ("mutants", 5)):
        sys.exit(__doc__)
    names = lines(argv[4]) if what == "mutants" else []
    try:
        if what == "decide":
            result, why = run_decide(argv[2], os.environ)
        elif what == "sim":
            result, why = run_sim(argv[2], argv[3], lines(argv[4]), os.environ)
        else:
            result, why = run_mutants(argv[2], argv[3], names, os.environ)
    except Exception as e:  # noqa: BLE001 - an unknown answer reuses nothing
        result, why = {"decide": "", "sim": None, "mutants": names}[what], "cannot tell (%s): nothing is reused" % type(e).__name__
    print("reuse: %s" % why, file=sys.stderr)
    if what == "decide":
        print("reuse=%s" % result)
    elif what == "sim":
        print("own plan" if result is None else sim_plan.line(result, sim_plan.shard_times()))
    elif result:
        print("\n".join(result))


if __name__ == "__main__":
    main(sys.argv)
