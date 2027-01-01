"""ci/reuse_head.py: a head that only merged main reuses its earlier head's simulator and mutant results (Issue #221).

The heads are commits of a real repository in a temporary directory; the forge is a list of status rows. The plans are
ci/sim_plan.py's over two invented test files: a real name here would plan this file for every change to it."""
import os
import re
import subprocess
import sys

import pytest
import yaml

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path[:0] = [os.path.join(ROOT, "ci"), os.path.join(ROOT, "sim")]
import boots  # noqa: E402
import heavy_gate  # noqa: E402
import main_inherit  # noqa: E402
import reuse_head  # noqa: E402

PR_FILE, OTHER = "sim/tests/test_one.py", "sim/tests/test_two.py"
SHARED, SOURCE = "src/Dispatcher.cpp", "variants/sim/sim_toa.h"
BODY = "".join("line %d\n" % i for i in range(40))


class Repo:
    def __init__(self, path):
        self.path, self.rows = path, {}
        self.git("init", "-q", "-b", "main")
        self.write({f: BODY for f in (PR_FILE, OTHER, SHARED, SOURCE, "NOTES.txt")}, "start")
        self.git("checkout", "-q", "-b", "pr")

    def git(self, *a):
        return subprocess.check_output(("git", "-c", "user.name=t", "-c", "user.email=t@example.invalid") + a,
                                       cwd=self.path, text=True, stderr=subprocess.STDOUT).strip()

    def write(self, files, message):
        for name, text in files.items():
            f = self.path / name
            f.parent.mkdir(parents=True, exist_ok=True)
            f.write_bytes(text if isinstance(text, bytes) else text.encode())
        self.git("add", "-A")
        self.git("commit", "-q", "-m", message)
        return self.git("rev-parse", "HEAD")

    def on_main(self, files):
        self.git("checkout", "-q", "main")
        self.write(files, "main moves")
        self.git("checkout", "-q", "pr")

    def take_main(self):
        self.git("merge", "-q", "--no-edit", "main")
        return self.git("rev-parse", "HEAD")

    def gate(self, sha, state="success"):
        self.rows.setdefault(sha, []).append({"id": len(self.rows.get(sha, [])) + 1, "context": main_inherit.GATE_CONTEXT, "status": state})


@pytest.fixture
def repo(tmp_path, monkeypatch, capsys):
    r = Repo(tmp_path)
    monkeypatch.chdir(tmp_path)
    monkeypatch.setattr(reuse_head.sim_plan, "load", lambda: ({PR_FILE: "", OTHER: ""}, ""))
    monkeypatch.setattr(main_inherit, "all_statuses", lambda server, name, sha, token: r.rows.get(sha, []))

    def post(self, context, state, description, wait=None):
        rows = r.rows.setdefault(self.head, [])
        rows.append({"id": len(rows) + 1, "context": context, "status": state, "description": description})
    monkeypatch.setattr(heavy_gate.Forge, "post", post)
    for k, v in {"SERVER_URL": "http://x", "REPO": "o/r", "PR": "7", "FORGE_TOKEN": "t", "GITHUB_RUN_ID": "5",
                 "EVENT": "pull_request", "HEAVY": "true", "LABELLED": "false"}.items():
        monkeypatch.setenv(k, v)

    def run(what, names=None):
        """The command's output for the branch's head, its reason in r.why."""
        head = r.git("rev-parse", "HEAD")
        monkeypatch.setenv("HEAD_SHA", head)
        listed = names if names is not None else r.git("diff", "--name-only", "main...HEAD").split()
        (tmp_path / ".git" / "list.txt").write_text("".join(n + "\n" for n in listed))
        args = ["main"] if what == "decide" else ["main", head, ".git/list.txt"]
        capsys.readouterr()
        reuse_head.main(["x", what] + args)
        out, r.why = capsys.readouterr()
        return out.strip()
    r.run = run
    return r


def edited(n=3, text="changed\n"):
    lines = BODY.splitlines(True)
    lines[n] = text
    return "".join(lines)


def passed_head(repo, files=None):
    first = repo.write(files or {PR_FILE: edited()}, "the change")
    repo.gate(first)
    return first


def test_the_same_change_after_main_moved_elsewhere_runs_no_simulator_test(repo):
    first = passed_head(repo)
    repo.on_main({OTHER: edited()})
    repo.take_main()
    assert repo.run("decide") == "reuse=" + first
    assert repo.run("sim") == "none"
    assert first[:8] in repo.why


def test_a_test_file_both_sides_touch_runs_again(repo):
    passed_head(repo)
    repo.on_main({PR_FILE: edited(30, "main's line\n"), OTHER: edited()})
    repo.take_main()
    repo.run("decide")
    assert repo.run("sim") == "files 1 " + PR_FILE


def test_a_shared_source_on_main_runs_everything(repo):
    passed_head(repo)
    repo.on_main({SHARED: edited()})
    repo.take_main()
    assert repo.run("decide") != "reuse="
    assert repo.run("sim") == "own plan"


def test_a_pull_request_that_plans_every_test_runs_those_main_can_have_changed(repo):
    passed_head(repo, {SHARED: edited()})
    repo.on_main({OTHER: edited()})
    repo.take_main()
    repo.run("decide")
    assert repo.run("sim") == "files 1 " + OTHER


def test_one_more_line_runs_everything(repo):
    passed_head(repo)
    repo.on_main({OTHER: edited()})
    repo.take_main()
    repo.write({"NOTES.txt": edited()}, "one more line")
    assert repo.run("decide") == "reuse="
    assert repo.run("sim") == "own plan"


def test_a_line_slipped_into_the_merge_itself_runs_everything(repo):
    passed_head(repo)
    repo.on_main({OTHER: edited()})
    repo.git("merge", "-q", "--no-commit", "--no-ff", "main")
    repo.write({SHARED: edited()}, "a merge that does more")
    assert repo.run("decide") == "reuse="
    assert "is not the one of" in repo.why


@pytest.mark.parametrize("before,after", [(b"\x00one", b"\x00two"), ("#!/bin/sh\n", None)])
def test_a_binary_or_a_mode_changed_in_the_merge_is_another_change(repo, before, after):
    passed_head(repo, {PR_FILE: edited(), "tools/x.bin": before})
    repo.on_main({OTHER: edited()})
    repo.git("merge", "-q", "--no-commit", "--no-ff", "main")
    if after is None:
        repo.git("update-index", "--chmod=+x", "tools/x.bin")
        repo.git("commit", "-q", "-m", "merge")
    else:
        repo.write({"tools/x.bin": after}, "merge")
    assert repo.run("decide") == "reuse="


def test_lines_that_only_moved_are_the_same_change(repo):
    first = passed_head(repo, {PR_FILE: edited(30)})
    repo.on_main({PR_FILE: "new first line\n" + BODY})
    repo.take_main()
    assert repo.run("decide") == "reuse=" + first
    assert repo.run("sim") == "files 1 " + PR_FILE


@pytest.mark.parametrize("state", ["failure", "pending", None])
def test_an_earlier_head_that_did_not_pass_runs_everything(repo, state):
    first = repo.write({PR_FILE: edited()}, "the change")
    if state:
        repo.gate(first)
        repo.gate(first, state)   # the newest counts
    repo.on_main({OTHER: edited()})
    repo.take_main()
    assert repo.run("decide") == "reuse="
    assert repo.run("sim") == "own plan"
    assert repo.run("mutants", ["m1", "m2"]) == "m1\nm2"


def test_a_merge_whose_run_never_finished_is_passed_over_and_all_of_main_counts(repo):
    first = passed_head(repo)
    repo.on_main({PR_FILE: edited(30, "main's line\n")})
    repo.gate(repo.take_main(), "pending")
    repo.on_main({OTHER: edited()})
    repo.take_main()
    assert repo.run("decide") == "reuse=" + first
    assert repo.run("sim") == "files 1 " + PR_FILE   # main's first move, not only its last


def test_a_merge_of_another_branch_is_another_change(repo):
    passed_head(repo)
    repo.git("checkout", "-q", "-b", "side", "main")
    repo.write({OTHER: edited()}, "not on main")
    repo.git("checkout", "-q", "pr")
    repo.git("merge", "-q", "--no-edit", "side")
    assert repo.run("decide") == "reuse="


@pytest.mark.parametrize("env", [{"LABELLED": "true"}, {"HEAVY": "false"}, {"HEAVY": ""}, {"EVENT": "push"}])
def test_a_run_that_wants_everything_or_nothing_reuses_nothing(repo, monkeypatch, env):
    passed_head(repo)
    repo.on_main({OTHER: edited()})
    repo.take_main()
    for k, v in env.items():
        monkeypatch.setenv(k, v)
    assert repo.run("decide") == "reuse="


@pytest.mark.parametrize("path", reuse_head.MACHINERY)
def test_a_change_to_what_decides_reuses_nothing(repo, path):
    passed_head(repo, {path: "x\n"})
    repo.on_main({OTHER: edited()})
    repo.take_main()
    assert repo.run("decide") == "reuse="
    assert os.path.exists(os.path.join(ROOT, path)), path


@pytest.mark.parametrize("path", reuse_head.MACHINERY)
def test_a_change_on_main_to_what_decides_reuses_nothing(repo, path):
    passed_head(repo)
    repo.on_main({path: "x\n"})
    repo.take_main()
    assert repo.run("decide") != "reuse="
    assert repo.run("sim") == "own plan"
    assert repo.run("mutants", ["m1"]) == "m1"


def test_an_error_reuses_nothing(repo, monkeypatch):
    passed_head(repo)
    repo.on_main({OTHER: edited()})
    repo.take_main()
    assert repo.run("decide") != "reuse="

    def broken(*a):
        raise OSError("no forge")
    monkeypatch.setattr(main_inherit, "all_statuses", broken)
    assert repo.run("decide") == "reuse="
    assert repo.run("sim") == "own plan"
    assert repo.run("mutants", ["m1"]) == "m1"
    monkeypatch.setattr(heavy_gate.Forge, "post", broken)   # the called workflows would find no record
    monkeypatch.setattr(main_inherit, "all_statuses", lambda *a: [{"id": 1, "context": main_inherit.GATE_CONTEXT, "status": "success"}])
    assert repo.run("decide") == "reuse="


def test_only_the_record_of_this_run_counts(repo, monkeypatch):
    passed_head(repo)
    repo.on_main({OTHER: edited()})
    repo.take_main()
    repo.run("decide")
    assert repo.run("sim") == "none"
    monkeypatch.setenv("GITHUB_RUN_ID", "55")
    assert repo.run("sim") == "own plan"


ROWS = [("m_source", "t", SOURCE, [PR_FILE + "::test_a"]), ("m_test", "t", "src/a.cpp", [PR_FILE + "::a", OTHER + "::b"]),
        ("m_free", "t", "src/b.cpp", [PR_FILE + "::test_c"]), ("m_tool", "t", "tools/x.py", ["tools/tests/test_x.py::t"])]
NAMES = [r[0] for r in ROWS]


@pytest.mark.parametrize("moved,plan,left", [
    ([SOURCE], [], ["m_source"]),
    ([OTHER], [OTHER], ["m_test"]),
    (["src/c.cpp"], [OTHER], ["m_test"]),   # main changed a source that this mutant's test is planned for
    (["NOTES.txt"], "none", []),
    (["tools/y.py"], "none", ["m_tool"]),
    (["src/c.cpp"], "full", NAMES),
])
def test_a_mutant_runs_again_when_main_changed_its_file_or_its_tests(moved, plan, left):
    assert reuse_head.mutants_left(NAMES, ROWS, moved, plan) == left


def test_the_mutants_command_reads_the_real_list(repo, monkeypatch):
    monkeypatch.setattr(reuse_head.mutate_select, "mutants", lambda: ROWS)
    passed_head(repo)
    repo.on_main({OTHER: edited()})
    repo.take_main()
    repo.run("decide")
    assert repo.run("mutants", NAMES) == "m_test"
    assert "killed 3 of these 4" in repo.why


def test_a_long_list_gets_its_shards():
    files = [PR_FILE, OTHER]
    times = {os.path.basename(f) + "::t": 1000 for f in files}
    assert reuse_head.sim_files("full", files, times) == files
    assert reuse_head.sim_plan.line(files, times) == "files 2 " + " ".join(files)
    assert reuse_head.sim_files(files, [OTHER], times) == [OTHER]
    assert reuse_head.sim_files("none", files, times) == reuse_head.sim_files(files, "none", times) == []


def booted(**roles):
    """sim/boots.py's reading of invented test files: {name: the node kind its one test boots}"""
    return boots.load({"sim/tests/test_%s.py" % n: 'def test_a(nodes):\n    nodes("%s")\n' % k for n, k in roles.items()})


def test_a_test_of_a_role_the_other_side_plans_runs_again():
    known, times = booted(one="repeater", two="companion"), {"test_one.py::test_a": 5, "test_two.py::test_a": 5}
    both = lambda ours, theirs: reuse_head.sim_files(ours, theirs, times, known)   # noqa: E731
    assert both(["role=repeater"], [PR_FILE]) == both([PR_FILE], ["role=repeater"]) == [PR_FILE]
    assert both(["role=repeater"], [OTHER]) == both(["role=repeater"], ["role=companion"]) == []
    assert both(["role=repeater", OTHER], ["role=repeater"]) == ["role=repeater"]
    assert both("full", ["role=repeater"]) == ["role=repeater"]


def test_a_test_that_boots_both_sides_roles_runs_again():
    known = boots.load({PR_FILE: 'def test_a(nodes):\n    nodes("repeater"), nodes("companion")\n'})
    assert reuse_head.sim_files(["role=repeater"], ["role=companion"], {"test_one.py::test_a": 5}, known) == [PR_FILE]


def test_the_rerun_is_never_longer_than_the_pull_requests_own_plan():
    known = boots.load({PR_FILE: 'def test_a(nodes):\n    nodes("repeater"), nodes("companion")\n\n\ndef test_b():\n    pass\n'})
    times = {"test_one.py::test_a": 5, "test_one.py::test_b": 500}
    assert reuse_head.sim_files(["role=repeater"], ["role=companion"], times, known) is None


def test_a_mutant_runs_again_when_main_changed_a_role_its_test_boots():
    rows = [("m_one", "t", "src/a.cpp", [PR_FILE + "::test_a"]), ("m_two", "t", "src/a.cpp", [OTHER + "::test_a"]),
            ("m_unit", "t", "src/a.cpp", ["test/test_a"])]
    known = booted(one="repeater", two="companion")
    assert reuse_head.mutants_left(["m_one", "m_two", "m_unit"], rows, ["src/c.cpp"], ["role=repeater"], known) == ["m_one"]


ROLE_SOURCE = "examples/simple_repeater/MyMesh.cpp"   # ci/sim_areas.py plans role=repeater for it


def test_the_sim_command_reads_the_roles_itself(repo, monkeypatch):
    """As the workflow calls it: nobody hands sim_files the reading of the tests."""
    known = booted(one="repeater", two="companion")
    monkeypatch.setattr(reuse_head.boots, "load", lambda: known)
    passed_head(repo, {ROLE_SOURCE: edited()})
    repo.on_main({PR_FILE: edited(), OTHER: edited()})
    repo.take_main()
    repo.run("decide")
    assert repo.run("sim") == "files 1 " + PR_FILE


def test_the_mutants_command_reads_the_roles_itself(repo, monkeypatch):
    known = booted(one="repeater", two="companion")
    monkeypatch.setattr(reuse_head.boots, "load", lambda: known)
    monkeypatch.setattr(reuse_head.mutate_select, "mutants", lambda: [
        ("m_one", "t", "src/a.cpp", [PR_FILE + "::test_a"]), ("m_two", "t", "src/a.cpp", [OTHER + "::test_a"])])
    passed_head(repo, {"NOTES.txt": edited()})
    repo.on_main({ROLE_SOURCE: edited()})
    repo.take_main()
    repo.run("decide")
    assert repo.run("mutants", ["m_one", "m_two"]) == "m_one"
    assert "killed 1 of these 2" in repo.why


def test_the_plans_of_two_real_roles_share_their_tests():
    """A role's directory on one side and a test of that role on the other, over the repository's own tests."""
    known = boots.load()
    for role in boots.ROLES:
        mine = [f for f in sorted(os.listdir(boots.TESTS)) if f.startswith("test_") and f.endswith(".py")
                and any(n.startswith("test_") and role in known.roles(f + "::" + n) for n in known.defs[f[:-3]])]
        assert mine and all(boots.both(["role=" + role], ["sim/tests/" + f], known) == ["sim/tests/" + f] for f in mine), role


def test_the_workflows_ask_and_the_boards_do_not():
    text = {n: open(os.path.join(ROOT, ".github/workflows", n + ".yml"), encoding="utf-8").read()
            for n in ("ci", "sim-tests", "mutation", "target-boards")}
    ci = yaml.safe_load(text["ci"])["jobs"]
    step = [s for s in ci["changes"]["steps"] if s.get("id") == "reuse"][0]
    assert ci["changes"]["outputs"]["reuse"] == "${{ steps.reuse.outputs.reuse }}"
    assert "reuse_head.py decide" in step["run"] and step["env"]["HEAVY"] == "${{ steps.paths.outputs.heavy }}"
    assert any("$" + "{REUSE:-none}" in s.get("run", "") for s in ci["gate"]["steps"])   # the gate's log names the head
    assert re.search(r'reuse_head\.py sim "\$BASE_SHA"', text["sim-tests"])
    assert re.search(r'reuse_head\.py mutants "\$BASE_SHA"', text["mutation"])
    assert "reuse_head" not in text["target-boards"]
