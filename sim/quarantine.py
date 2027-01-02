"""The simulator tests in quarantine (sim/quarantine.txt, Issue #177): which they are, and what a night said of each.

A line names a test function, so all its parameters with it, and the Issue that describes its failure."""
import os
import re

PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "quarantine.txt")
LINE = re.compile(r"(test_\w+\.py::test_\w+) +([1-9]\d*)")
NIGHTS = 7
COUNT = re.compile(r" passed tonight, (\d+) nights? in a row")


def load(path=None):
    """{test: Issue number}. A line that is not a test and its Issue is an error, as is a second line for either: a test
    must not leave the suite by a typing mistake, and each has an Issue of its own."""
    path, out = path or PATH, {}
    with open(path) as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            m = LINE.fullmatch(line)
            if not m:
                raise ValueError("%s:%d: want <file>::<function> <Issue number>: %s" % (path, n, line))
            test, issue = m.group(1), int(m.group(2))
            if test in out or issue in out.values():
                raise ValueError("%s:%d: the test or its Issue has a line already: %s" % (path, n, line))
            out[test] = issue
    return out


def function(test_id):
    """The test function of a test id relative to sim/tests: "test_x.py::test_y[a]" -> "test_x.py::test_y"."""
    return test_id.split("[")[0]


def night(results, missing=False):
    """A test's night from what its cases did ("passed", "failed", "skipped"): one failure is a failed night, and a night
    in which no case ran is "did not run". missing: a shard left no results, and a case of this test may have hung there."""
    if "failed" in results:
        return "failed"
    if missing:
        return "unclear"
    return "passed" if "passed" in results else "did not run"


def comment(test, outcome, sha, earlier):
    """The night's comment on the test's Issue, or None when this commit's night has one (the report job was run again).
    earlier: the texts of the Issue's comments, oldest first; only those this function wrote are read. A failed or unclear
    night starts the count again; a night the test did not run leaves it as it was."""
    start, commit, count = "The quarantined test `%s`" % test, "Commit: %s" % sha, 0
    for text in earlier:
        if not text.startswith(start):
            continue
        if commit in text:
            return None
        m = COUNT.search(text)
        if m:
            count = int(m.group(1))
        elif " did not run tonight" not in text:
            count = 0
    if outcome == "passed":
        count += 1
        says = " passed tonight, %d night%s in a row." % (count, "" if count == 1 else "s")
        if count >= NIGHTS:
            says += " That is enough: take its line out of `sim/quarantine.txt`, and this Issue is done."
    elif outcome == "unclear":
        says = " has no clear result tonight: a shard left no results, and the test may have hung there. The count starts again."
    else:
        says = " %s tonight." % outcome
    return "%s%s\n\n%s" % (start, says, commit)
