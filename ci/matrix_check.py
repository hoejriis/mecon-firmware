"""The conformance matrix against the tests that prove it (docs/CONFORMANCE_MATRIX.md, Issue #201).

    ci/matrix_check.py                                      the page alone: run on every change
    ci/matrix_check.py --results <file.json> ...            the page against a recorded run of the whole simulated-board suite
    ci/matrix_check.py --write [--checked v0.4.23]          rewrites the cells and the header the rules below decide

The page alone. Every row's `Test` column names what proves the row in the simulator (`test_x.py::test_y`, in sim/tests) or on
the bench (`tools/<script>.py`), or says `none: <why>`, or `n/a` when no board has the capability. A named test or script
that does not exist fails, and so does a cell the evidence does not carry:

    ✓ date code   the code is in the page's evidence key
    fam           the other board of the chip family has a ✓ in the row
    sim           no hardware mark, and the row names a simulator test
    —             no hardware mark, and no simulator test either

Against a run (sim/record.py). Each named simulator test must have passed and must have started a node of the row's role. And
every operation a role offers in its own `hello` must have been answered `ok` by that role in a passing test, or stand in the
page's table of operations with no such answer; an operation in that table that is answered after all fails too. That an
operation's name appears in a test's source counts for nothing.
A test in quarantine (sim/quarantine.txt) proves nothing either way. Its rows are listed as not checked, and so is an operation
no other test saw answered when the quarantined test's file names it, or when no test file does (a helper asks for it). So a
line in or out of the list needs no change to the page, and cannot fail the next full run.

Prints one line per problem and exits 1 if there is any."""
import argparse
import ast
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "sim"))
import quarantine  # noqa: E402

PAGE = "docs/CONFORMANCE_MATRIX.md"
TESTS = "sim/tests"
ROLES = {"Companion": "companion", "Repeater": "repeater", "Room server": "room_server"}
FAMILY = (1, 0, 3, 2)   # the column of the same chip family: Heltec V3 and V4, Wio Tracker L1 and T1000-E
HARDWARE = re.compile(r"^✓ \d{4}-\d{2}-\d{2} ([a-z]\d+)\*?$")
KEY = re.compile(r"^- `([a-z]\d+)` ", re.M)
CHECKED = re.compile(r"^Checked against \*\*(v\d+\.\d+\.\d+)\*\* \((\d{4}-\d{2}-\d{2})\)", re.M)
NOT_OPERATIONS = {"update.lora.deflate", "update.stage.apply"}   # names in `hello` that say what a build takes (LORA_UPDATES.md 6, UPDATES.md 3.1)
OPS_HEADING = "## Operations no simulator test sees answered"


class Row:
    def __init__(self, line, role, cells):
        self.line, self.role, self.name = line, role, cells[0]
        self.cells, self.proof = cells[1:5], cells[5] if len(cells) == 6 else ""

    @property
    def named(self):
        return re.findall(r"`([^`]+)`", self.proof) if not self.proof.startswith("none") else []

    @property
    def sim(self):
        return [n for n in self.named if "::" in n]

    def __str__(self):
        return "%s:%d: %s, %s" % (PAGE, self.line, self.role, self.name)


def split(line):
    return [c.strip() for c in line.strip().strip("|").split("|")]


def rows_of(text):
    """The capability rows of the three role tables, in the page's order."""
    out, role = [], None
    for n, line in enumerate(text.splitlines(), 1):
        if line.startswith("## "):
            role = line[3:].strip()
        if role not in ROLES or not line.startswith("|"):
            continue
        cells = split(line)
        if cells[0] == "Capability" or set(cells[0]) <= set("-:") or (cells[0].startswith("**") and not any(cells[1:])):
            continue
        out.append(Row(n, role, cells))
    return out


def tests_in(root):
    """{"test_x.py": {the test functions it defines}}."""
    out, d = {}, os.path.join(root, TESTS)
    for f in sorted(os.listdir(d)):
        if f.startswith("test_") and f.endswith(".py"):
            with open(os.path.join(d, f)) as fh:
                out[f] = {n.name for n in ast.walk(ast.parse(fh.read())) if isinstance(n, ast.FunctionDef)
                          and n.name.startswith("test_")}
    return out


def sources_in(root):
    """{"test_x.py": its text}."""
    out, d = {}, os.path.join(root, TESTS)
    for f in tests_in(root):
        with open(os.path.join(d, f)) as fh:
            out[f] = fh.read()
    return out


def software_cell(row):
    """What a cell with no hardware mark says."""
    return "sim" if row.sim else "—"


def check_page(text, tests, exists):
    """The problems of the page alone. exists(path): whether the tree has the file."""
    bad, codes = [], set(KEY.findall(text))
    if not CHECKED.search(text):
        bad.append('%s: no "Checked against **vX.Y.Z** (date)" line' % PAGE)
    rows = rows_of(text)
    if not rows:
        bad.append("%s: no capability rows found" % PAGE)
    for r in rows:
        if not r.proof:
            bad.append("%s: names no test (a simulator test, a bench script, `none: <why>` or n/a)" % r)
            continue
        absent = all(c == "n/a" for c in r.cells)
        if (r.proof == "n/a") != absent:
            bad.append("%s: `n/a` in the Test column goes with n/a on every board, and only then" % r)
        elif r.proof.startswith("none") and not re.match(r"^none: \S", r.proof):
            bad.append("%s: `none` needs its reason" % r)
        elif r.proof != "n/a" and not r.proof.startswith("none") and not r.named:
            bad.append("%s: the Test column names nothing" % r)
        for name in r.named:
            f, _, test = name.partition("::")
            if test and test not in tests.get(f, ()):
                bad.append("%s: %s/%s does not exist" % (r, TESTS, name))
            elif not test and not (name.startswith("tools/") and exists(name)):
                bad.append("%s: %s is no simulator test and no script under tools/" % (r, name))
        for i, c in enumerate(r.cells):
            hw = HARDWARE.match(c)
            if hw:
                if hw.group(1) not in codes:
                    bad.append("%s: `%s` is not in the evidence key" % (r, hw.group(1)))
            elif c == "fam":
                if not HARDWARE.match(r.cells[FAMILY[i]]):
                    bad.append("%s: a `fam` whose family has no ✓" % r)
            elif c != "n/a" and c != software_cell(r):
                bad.append("%s: a cell reads `%s`; with %s it is `%s`" % (r, c, "a simulator test" if r.sim else "no simulator test", software_cell(r)))
    return bad


def unanswered(text):
    """{operation: (roles, reason)} of the page's table of operations no simulator test sees answered."""
    out = {}
    if OPS_HEADING in text:
        section = text[text.index(OPS_HEADING) + len(OPS_HEADING):].split("\n## ")[0]
        for line in section.splitlines():
            m = re.match(r"^\| `([^`]+)` \|", line)
            if m:
                cells = split(line)
                out[m.group(1)] = ({ROLES[x.strip()] for x in cells[1].split(",")}, cells[2])
    return out


def role_of(kind):
    return next((r for r in ROLES.values() if kind.startswith(r)), kind)


def not_checked(text, quarantined):
    """One line for each row that names a test in quarantine ({test: Issue})."""
    return ["%s: not checked, %s is in quarantine (Issue #%d)" % (r, name, quarantined[name])
            for r in rows_of(text) for name in r.sim if name in quarantined]


def open_operations(run, quarantined, sources):
    """The operations some role offers, no other test saw it answer, and a run with these tests in quarantine cannot judge.
    sources: {test file: its text}."""
    if not quarantined:
        return set()
    offered = {(role, op) for t in run.values() for role, ops in t["offers"].items() for op in ops}
    answered = {(role, op) for tid, t in run.items() if t["outcome"] == "passed" and quarantine.function(tid) not in quarantined
                for role, ops in t["ops"].items() for op in ops}
    files = {test.partition("::")[0] for test in quarantined}

    def named_in(op):
        return {f for f, source in sources.items() if re.search(r"(?<![\w.])%s(?![\w.])" % re.escape(op), source)}
    return {op for _, op in offered - answered if not named_in(op) or named_in(op) & files}


def check_run(text, run, quarantined=(), not_judged=()):
    """The problems of the page against a recorded run: {test id: {"outcome", "kinds", "ops", "offers"}}. not_judged: the
    operations (open_operations) whose missing answer is no problem."""
    run = {tid: t for tid, t in run.items() if quarantine.function(tid) not in quarantined}
    bad, by_name = [], {}
    for tid, t in run.items():
        by_name.setdefault(tid.split("[")[0], []).append(t)
    for r in rows_of(text):
        for name in r.sim:
            if name in quarantined:
                continue
            of_role = [t for t in by_name.get(name, []) if ROLES[r.role] in map(role_of, t["kinds"])]
            if name not in by_name:
                bad.append("%s: %s did not run" % (r, name))
            elif not of_role:
                bad.append("%s: %s starts no %s" % (r, name, r.role))
            elif any(t["outcome"] != "passed" for t in of_role):
                bad.append("%s: %s did not pass" % (r, name))
    offers, ops = {r: set() for r in ROLES.values()}, {r: set() for r in ROLES.values()}
    for t in run.values():
        for role in ROLES.values():
            offers[role] |= set(t["offers"].get(role, ()))
            if t["outcome"] == "passed":
                ops[role] |= set(t["ops"].get(role, ()))
    listed = unanswered(text)
    for role in ROLES.values():
        if not offers[role]:
            bad.append("no %s said what it offers in this run" % role)
        for op in sorted(offers[role] - ops[role] - NOT_OPERATIONS):
            if op not in not_judged and role not in listed.get(op, ((),))[0]:
                bad.append("%s: a %s offers `%s` and no passing test saw it answered ok" % (PAGE, role, op))
    for op, (roles, why) in listed.items():
        for role in sorted(roles):
            if op in ops[role]:
                bad.append("%s: `%s` stands as never answered by a %s, and a test saw it answered" % (PAGE, op, role))
            elif op not in offers[role]:
                bad.append("%s: `%s` stands as never answered by a %s, which does not offer it" % (PAGE, op, role))
        if not why:
            bad.append("%s: `%s` needs its reason" % (PAGE, op))
    return bad


def rewrite(text, checked=None, date=None):
    """The page with every cell that no hardware mark decides set by the rule, and the header's version when given."""
    lines = text.split("\n")
    for r in rows_of(text):
        if r.proof and r.proof != "n/a":
            cells = [software_cell(r) if c in ("sim", "—") else c for c in r.cells]
            lines[r.line - 1] = "| " + " | ".join([r.name] + cells + [r.proof]) + " |"
    text = "\n".join(lines)
    return CHECKED.sub("Checked against **%s** (%s)" % (checked, date), text, count=1) if checked else text


def counts(text):
    rows = rows_of(text)
    cells = [c for r in rows for c in r.cells]
    kinds = [("hardware", sum(bool(HARDWARE.match(c)) for c in cells))] + [(k, cells.count(k)) for k in ("fam", "sim", "—", "n/a")]
    return "%d rows: %d name a simulator test, %d only a bench script, %d none, %d n/a. %d cells: %s." % (
        len(rows), sum(bool(r.sim) for r in rows), sum(bool(r.named) and not r.sim for r in rows),
        sum(r.proof.startswith("none") for r in rows), sum(r.proof == "n/a" for r in rows), len(cells),
        ", ".join("%d %s" % (n, k) for k, n in kinds))


def main(argv):
    p = argparse.ArgumentParser(description="Check docs/CONFORMANCE_MATRIX.md against the tests that prove it.")
    p.add_argument("--results", nargs="+", metavar="FILE", help="records of one whole run (pytest --record), one a shard")
    p.add_argument("--write", action="store_true", help="rewrite the cells the rules decide, then check")
    p.add_argument("--checked", metavar="VERSION", help="with --write: the release the header names, dated by its tag")
    a = p.parse_args(argv)
    path = os.path.join(ROOT, PAGE)
    with open(path) as f:
        text = f.read()
    if a.write:
        date = None
        if a.checked:
            date = subprocess.run(["git", "-C", ROOT, "log", "-1", "--format=%cs", a.checked], capture_output=True, text=True,
                                  check=True).stdout.strip()
        text = rewrite(text, a.checked, date)
        with open(path, "w") as f:
            f.write(text)
    bad = check_page(text, tests_in(ROOT), lambda q: os.path.isfile(os.path.join(ROOT, q)))
    if a.results:
        run = {}
        for name in a.results:
            with open(name) as f:
                run.update(json.load(f)["tests"])
        out = quarantine.load()
        loose = open_operations(run, out, sources_in(ROOT))
        for line in not_checked(text, out):
            print(line)
        if loose:
            print("not checked, perhaps answered only in a test in quarantine: %s" % ", ".join(sorted(loose)))
        bad += check_run(text, run, out, loose)
    print("\n".join(bad))
    print(counts(text))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
