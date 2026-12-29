"""Which workflows the CI workflow calls for a change (.github/workflows/ci.yml, Issue #50).

The rules are the path filters each workflow had as its own pull_request trigger before the CI workflow called them:
- code (unit tests, simulated boards, target boards): any change but a documentation-only one. The docs files the tests
  read count as code: the CLI reference, the UI captures and everything under docs/contract.
- floor (Floor layout): the board definitions and the floor-layout check itself.
- mutation (the mutation spot check): the firmware and simulator sources the mutants live in.
A change to the CI workflow or to this file (or ci/main_inherit.py) runs everything.

Usage: ci_paths.py <changed-file-list> <all: true|false>; prints code=, floor= and mutation= lines for GITHUB_OUTPUT.
"""
import sys

SELF = (".github/workflows/ci.yml", "ci/ci_paths.py", "ci/main_inherit.py", "ci/called_plan.py")
DOCS_READ_BY_TESTS = ("docs/CLI_REFERENCE.md", "docs/UI.md", "docs/ui/", "docs/contract/")
FLOOR = ("platformio.ini", "variants/", "boards/", "ci/floor_layout.py", ".github/workflows/floor-layout.yml")
MUTATION = ("src/", "examples/", "variants/sim/", "sim/", "test/", "platformio.ini", "tools/pio_fetch.py",
            "ci/all_green_gate.py", "ci/board_plan.py", ".github/workflows/mutation.yml")


def under(path, prefixes):
    return any(path == p or (p.endswith("/") and path.startswith(p)) for p in prefixes)


def is_code(path):
    if under(path, DOCS_READ_BY_TESTS):
        return True
    return not (path.startswith("docs/") or path.endswith(".md"))


def plan(changed, run_all):
    if run_all or any(under(c, SELF) for c in changed):
        return {"code": True, "floor": True, "mutation": True}
    code = [c for c in changed if is_code(c)]   # a documentation file starts nothing, wherever it is
    return {"code": bool(code),
            "floor": any(under(c, FLOOR) for c in code),
            "mutation": any(under(c, MUTATION) for c in code)}


def main(argv):
    changed = [l.strip() for l in open(argv[1]) if l.strip()]
    for k, v in plan(changed, argv[2] == "true").items():
        print("%s=%s" % (k, "true" if v else "false"))


if __name__ == "__main__":
    main(sys.argv)
