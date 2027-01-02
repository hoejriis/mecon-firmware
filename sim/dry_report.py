"""Says why the tests that the mutants name did not collect: dry_report.py <pytest's output> (sim/mutate.sh --dry, Issue #219)."""
import re
import sys

LINES = 20


def report(out):
    """The lines to print: the errors of test files that do not load, then the ids that no file has, each with what it means;
    the end of the output when it holds neither. A file that does not load hides the ids in it, so those come first."""
    lines = out.splitlines()
    broken = [l for l in lines if re.search(r"ERROR collecting |^E  ", l)][:LINES]
    missing = [l for l in lines if re.search(r"^ERROR: not found|no match in any of", l)][:LINES]
    said = []
    if broken:
        said += broken + ["COLLECTION FAILED: a test file that a mutant names does not load (above)"]
    if missing:
        said += missing + ["TEST ID MISSING: a mutant names a test that does not collect (above)"]
    return said or lines[-LINES:] + ["COLLECTION FAILED: pytest did not collect the tests that the mutants name (above)"]


if __name__ == "__main__":
    with open(sys.argv[1], encoding="utf-8", errors="replace") as f:
        print("\n".join(report(f.read())))
