"""Every file of upstream MeshCore that this repository changes has a row in docs/UPSTREAM_DELTA.md (Issue #175).

Compares the working commit with the upstream commit that docs/UPSTREAM_DELTA.md pins (it is an ancestor, so a full clone
has it) and with the paths in the first column of the register's table. It fails when
  - a file that exists upstream is changed or removed here and no row names it;
  - a row names an upstream file that is the same here (the row outlived its change), or a path that exists on neither side;
  - a row is cut off from its table.
It prints how many upstream files are changed and removed and how many files are this project's own, and on a pull request
how the pull request moves those counts, on stdout and in the run's summary. It cannot tell whether a row describes the
change: that is for review.

How a path is written in a row: in backticks, in full or short for the path before it. `MyMesh.cpp` and `companion-orig/UITask.cpp`
are looked for in the directory of the path before it and in the directories above that; `.cpp` is the path before it with
that ending; `dir/` is everything below it; `*` matches within one name. Text in parentheses is not read.

Usage: upstream_check.py [--base <commit>]   (the pull request's base, for the change in the counts)
"""
import argparse
import fnmatch
import os
import re
import subprocess
import sys

REGISTER = "docs/UPSTREAM_DELTA.md"
# what the counts are about: the code, not the documentation and CI
CODE = ("src/", "examples/", "lib/", "variants/", "boards/", "platformio.ini")


def git(*args):
    return subprocess.run(("git",) + args, capture_output=True, text=True, check=True).stdout


def pinned(text):
    m = re.search(r"upstream commit `([0-9a-f]{40})`", text)
    if not m:
        raise SystemExit("%s: no pinned upstream commit (\"upstream commit `<40 hex digits>`\")" % REGISTER)
    return m.group(1)


def delta(upstream, head="HEAD"):
    """{path: 'M', 'D' or 'A'} from the upstream commit to head; a change of type (a file made a link) is a change."""
    out = {}
    fields = git("diff", "--no-renames", "--name-status", "-z", upstream, head).split("\0")
    for status, path in zip(fields[::2], fields[1::2]):
        out[path] = status if status in "MDA" else "M"
    return out


def rows(text):
    """([first cells of the register's table], [first cells of table rows that belong to no table]). A block of rows is a
    table when its second line is the dashes; one that is not was cut off from its table, and no reader sees it as a row."""
    table, stray, block = [], [], []
    for line in text.splitlines() + [""]:
        if line.startswith("|"):
            block.append(line)
            continue
        cells = [re.split(r"(?<!\\)\|", l)[1].strip() for l in block]
        if len(block) > 1 and re.match(r"\|[\s\-:|]+$", block[1]):
            if block[0].startswith("| Path | Change |"):
                table += cells[2:]
        else:
            stray += cells
        block = []
    return table, stray


def strip_parens(cell):
    while True:
        new = re.sub(r"\([^()]*\)", "", re.sub(r"`[^`]*\(\)[^`]*`", "", cell))
        if new == cell:
            return cell
        cell = new


def resolve(cell, known):
    """[(token, [paths it names])] for one first cell. known: every path upstream or here."""
    out, before = [], None
    for token in re.findall(r"`([^`]+)`", strip_parens(cell)):
        found = []
        if re.fullmatch(r"\.\w+", token) and before and before + token not in known:
            tries = [os.path.splitext(before)[0] + token]
        else:
            tries, d = [token], os.path.dirname(before or "")
            while d:
                tries.append(d + "/" + token)
                d = os.path.dirname(d)
        for t in tries:
            if t.endswith("/"):
                found = [p for p in known if p.startswith(t)]
            elif "*" in t:
                found = [p for p in known if p.count("/") == t.count("/") and fnmatch.fnmatchcase(p, t)]
            else:
                found = [t] if t in known else []
            if found:
                before = t.rstrip("/") + "/x" if t.endswith("/") else t
                break
        out.append((token, sorted(found)))
    return out


def check(text, changes, known):
    """The problems, as text. changes: delta(); known: every path upstream or here."""
    bad, named = [], set()
    table, stray = rows(text)
    for cell in stray:
        bad.append("a row is cut off from its table: %s" % cell)
    for cell in table:
        for token, paths in resolve(cell, known):
            if not paths:
                bad.append("`%s` names no file upstream or here (row: %s)" % (token, cell[:100]))
            elif len(paths) == 1 and paths[0] not in changes:
                bad.append("%s is registered, but is the same as upstream (row: %s)" % (paths[0], cell[:100]))
            named.update(paths)
    for path in sorted(p for p, s in changes.items() if s != "A" and p not in named):
        bad.append("%s is %s here and has no row in %s" % (path, {"M": "changed", "D": "removed"}[changes[path]], REGISTER))
    return bad


def counts(changes):
    code = [s for p, s in changes.items() if p.startswith(CODE)]
    return {"M": code.count("M"), "D": code.count("D"), "A": code.count("A")}


def summary(now, base=None):
    def cell(k):
        return "%d" % now[k] + (" (%+d)" % (now[k] - base[k]) if base and now[k] != base[k] else "")
    return ("| Code against the pinned upstream | Files |\n|---|---|\n| Upstream files changed | %s |\n"
            "| Upstream files removed | %s |\n| This project's own files | %s |\n" % (cell("M"), cell("D"), cell("A")))


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--base")
    args = ap.parse_args(argv)
    with open(REGISTER, encoding="utf-8") as f:
        text = f.read()
    upstream = pinned(text)
    if subprocess.run(("git", "merge-base", "--is-ancestor", upstream, "HEAD"), capture_output=True).returncode:
        raise SystemExit("the pinned upstream commit %s is not an ancestor of this commit (or the clone is shallow)" % upstream)
    changes = delta(upstream)
    known = set(git("ls-tree", "-r", "-z", "--name-only", upstream).split("\0")) | \
        set(git("ls-tree", "-r", "-z", "--name-only", "HEAD").split("\0"))
    known.discard("")
    base = None
    if args.base:
        base = counts(delta(upstream, git("merge-base", args.base, "HEAD").strip()))
    table = summary(counts(changes), base)
    bad = check(text, changes, known)
    print(table)
    for b in bad:
        print("::error::" + b)
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as f:
            f.write(table + "".join("- %s\n" % b for b in bad))
    print("upstream delta: %d problem(s)" % len(bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
