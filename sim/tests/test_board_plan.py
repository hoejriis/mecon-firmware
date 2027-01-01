"""ci/board_plan.py: which boards a pull request builds (.github/workflows/target-boards.yml, job plan; #56)."""
import glob
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "ci"))
import board_plan as bp  # noqa: E402

ALL = ["a_usb", "a_repeater", "b_usb", "b_repeater", "c_loader", "stack1"]
PR = ["stack1", "c_loader", "a_repeater"]
VARIANTS = {"a": {"a_usb", "a_repeater", "not_in_all"}, "b": {"b_usb", "b_repeater"}, "sim": {"sim_x"}}


def run(changed, full=False, extra=frozenset()):
    return bp.plan(changed, full, ALL, PR, VARIANTS, extra)


def in_order(envs):
    return [e for e in ALL if e in envs]


def test_nothing_that_is_firmware_builds_nothing():
    for path in ["docs/UI.md", "README.md", "ci/sim_plan.py", "tools/foo.py", "sim/tests/x.py",
                 ".github/workflows/sim-tests.yml", "ci/forge_alarm.py"]:
        assert run([path]) == ([], False), path


def test_no_changed_files_builds_nothing():
    assert run([]) == ([], False)


def test_source_change_builds_the_pr_set():
    assert run(["src/x.cpp"]) == (in_order(PR), False)
    assert run(["bin/foo.sh"]) == (in_order(PR), False)
    assert run(["arch/stm32/x.cpp"]) == (in_order(PR), False)


def test_variant_only_builds_that_variant_only():
    assert run(["variants/a/target.cpp"]) == (["a_usb", "a_repeater"], False)
    assert run(["variants/a/x.h", "variants/b/y.h"]) == (in_order(VARIANTS["a"] | VARIANTS["b"]), False)


def test_variant_with_no_envs_builds_nothing():
    assert run(["variants/sim/x.cpp"]) == ([], False)


def test_variant_plus_source_is_pr_set_and_variant():
    envs, full = run(["variants/b/x.cpp", "src/y.cpp"])
    assert (envs, full) == (in_order(set(PR) | {"b_usb", "b_repeater"}), False)


def test_shared_inputs_build_everything():
    for path in ["platformio.ini", "ci/lib-lock.json", "ci/release-variants.json",
                 "ci/known-upstream-failures.txt", "ci/board_plan.py", "ci/size_check.py", "boards/x.json",
                 ".github/workflows/target-boards.yml"]:
        assert run([path]) == (ALL, True), path


BASE_BUDGET = """# budgets
a_usb      1000  100
b_repeater 2000  200
c_loader   300   30
"""


def test_a_budget_row_change_builds_the_pr_set_and_that_env():
    head = BASE_BUDGET.replace("b_repeater 2000", "b_repeater 2048")
    got = bp.plan(["ci/size-budget.txt"], False, ALL, PR, VARIANTS, budget_envs=bp.budget_changed_envs(BASE_BUDGET, head))
    assert got == (in_order(set(PR) | {"b_repeater"}), False)


def test_a_budget_comment_or_spacing_change_builds_the_pr_set_only():
    head = BASE_BUDGET.replace("# budgets", "# budgets, raised for a reason") .replace("a_usb      1000", "a_usb 1000")
    assert bp.budget_changed_envs(BASE_BUDGET, head) == set()
    got = bp.plan(["ci/size-budget.txt"], False, ALL, PR, VARIANTS, budget_envs=set())
    assert got == (in_order(set(PR)), False)


def test_an_added_or_removed_budget_row_builds_that_env():
    head = BASE_BUDGET.replace("a_usb      1000  100\n", "") + "b_usb 500 50\n"
    assert bp.budget_changed_envs(BASE_BUDGET, head) == {"a_usb", "b_usb"}


def test_a_budget_row_for_an_env_outside_the_list_builds_nothing_extra():
    got = bp.plan(["ci/size-budget.txt"], False, ALL, PR, VARIANTS, budget_envs={"parked_env"})
    assert got == (in_order(set(PR)), False)


def test_a_budget_change_with_no_base_copy_builds_everything():
    assert bp.budget_changed_envs(None, BASE_BUDGET) is None
    assert bp.plan(["ci/size-budget.txt"], False, ALL, PR, VARIANTS, budget_envs=None) == (ALL, True)
    assert run(["ci/size-budget.txt"]) == (ALL, True)   # the default: unknown rows


def test_a_budget_change_with_a_shared_input_still_builds_everything():
    got = bp.plan(["ci/size-budget.txt", "platformio.ini"], False, ALL, PR, VARIANTS, budget_envs={"b_repeater"})
    assert got == (ALL, True)


def test_full_flag_builds_everything():
    assert run([], full=True) == (ALL, True)
    assert run(["docs/UI.md"], full=True) == (ALL, True)


def test_extra_scripts_parse():
    ini = """[base]
extra_scripts =
  pre:bin/one.py
  two.py   ; trailing comment
  ${other.extra_scripts}
  post:arch/x/three.py
build_flags = -D X
[env:y]
extra_scripts = ${base.extra_scripts}
  post:variants/y/four.py
extra_scripts_not = nope.py
"""
    assert bp.extra_scripts_of(ini) == {"bin/one.py", "two.py", "arch/x/three.py", "variants/y/four.py"}


def test_extra_scripts_file_is_a_firmware_input():
    extra = bp.extra_scripts_of("[b]\nextra_scripts =\n  pre:two.py\n")
    assert run(["two.py"]) == ([], False)
    assert run(["two.py"], extra=extra) == (in_order(PR), False)


def test_the_rows_of_two_budget_bases_are_united(tmp_path, monkeypatch):
    """A scoped push to main (ci/main_inherit.py) compares with main before the merge and with the pull request's head."""
    monkeypatch.chdir(tmp_path)
    (tmp_path / "ci").mkdir()
    head = "t1000e_repeater 2\nheltec_v4_room_server 2\nHeltec_v3_room_server 1\n"
    (tmp_path / "ci" / "size-budget.txt").write_text(head)
    (tmp_path / "budget-base.txt").write_text(head.replace("t1000e_repeater 2", "t1000e_repeater 1"))
    (tmp_path / "budget-base-2.txt").write_text(head.replace("heltec_v4_room_server 2", "heltec_v4_room_server 1"))
    (tmp_path / "changed.txt").write_text("ci/size-budget.txt\n")
    (tmp_path / "out").write_text("")
    monkeypatch.setenv("STACK_ENVS", "[]")
    monkeypatch.setenv("FULL", "false")
    monkeypatch.setenv("GITHUB_OUTPUT", str(tmp_path / "out"))
    bp.main()
    got = dict(l.split("=", 1) for l in (tmp_path / "out").read_text().split("\n") if l)
    assert set(json.loads(got["envs"])) == set(bp.PR_EXTRA) | {"t1000e_repeater", "heltec_v4_room_server"}


def test_real_repo_lists_are_consistent(tmp_path, monkeypatch):
    stack = json.loads(re.search(r"^  STACK_ENVS: '([^']*)'", open(os.path.join(ROOT, ".github/workflows/target-boards.yml")).read(), re.M).group(1))
    assert set(stack + bp.PR_EXTRA) <= set(bp.ALL)
    assert len(set(bp.ALL)) == len(bp.ALL)
    # the real variants directories define every env in ALL that a variant-only change could name
    defined = set()
    for ini in glob.glob(os.path.join(ROOT, "variants/*/platformio.ini")) + [os.path.join(ROOT, "platformio.ini")]:
        defined |= set(re.findall(r"^\[env:([^\]]+)\]", open(ini).read(), re.M))
    assert set(bp.ALL) <= defined
    # main() against the real repository, for a source change and a docs change
    monkeypatch.chdir(ROOT)
    monkeypatch.setenv("STACK_ENVS", json.dumps(stack))
    monkeypatch.setenv("FULL", "false")
    for changed, want in (("src/x.cpp\n", set(stack + bp.PR_EXTRA)), ("docs/x.md\n", set())):
        out = tmp_path / "out"
        out.write_text("")
        ch = tmp_path / "changed.txt"
        ch.write_text(changed)
        monkeypatch.setenv("GITHUB_OUTPUT", str(out))
        # main() reads changed.txt from the working directory: run it from tmp_path with the repo's variants linked in
        monkeypatch.chdir(tmp_path)
        for name in ("variants", "platformio.ini"):
            if not os.path.lexists(tmp_path / name):
                os.symlink(os.path.join(ROOT, name), tmp_path / name)
        bp.main()
        got = dict(l.split("=", 1) for l in out.read_text().split("\n") if l)
        assert set(json.loads(got["envs"])) == want and got["full"] == "false"
        # the groups hold exactly the envs, each once
        assert sorted(e for g in json.loads(got["groups"]) for e in g["envs"]) == sorted(json.loads(got["envs"]))


def test_group_puts_the_nrf52_envs_in_one_entry_and_the_rest_alone():
    envs = ["heltec_v3_x", "t1000e_repeater", "WioTrackerL1_loader", "heltec_v4_y", "WioTrackerL1_repeater"]
    assert bp.group(envs) == [
        {"name": "heltec_v3_x", "envs": ["heltec_v3_x"]},
        {"name": "nrf52", "envs": ["t1000e_repeater", "WioTrackerL1_loader", "WioTrackerL1_repeater"]},
        {"name": "heltec_v4_y", "envs": ["heltec_v4_y"]}]


def test_group_of_nothing_is_nothing_and_without_nrf52_has_no_group():
    assert bp.group([]) == []
    assert [g["name"] for g in bp.group(["a_usb", "b_usb"])] == ["a_usb", "b_usb"]


def test_the_pr_set_is_the_stack_envs_in_one_group_and_each_heltec_board_in_one_pair():
    stack = json.loads(re.search(r"^  STACK_ENVS: '([^']*)'", open(os.path.join(ROOT, ".github/workflows/target-boards.yml")).read(), re.M).group(1))
    g = bp.group(stack + bp.PR_EXTRA)
    nrf = [x for x in g if x["name"] == "nrf52"]
    assert len(nrf) == 1 and set(nrf[0]["envs"]) == set(e for e in stack + bp.PR_EXTRA if e.startswith(bp.GROUP_PREFIXES))
    # the released Companion and Repeater of each Heltec board build in one job: three build jobs on a pull request
    assert [x for x in g if x["name"] != "nrf52"] == [
        {"name": "Heltec_v3-1", "envs": ["Heltec_v3_companion_radio_standalone", "Heltec_v3_repeater"]},
        {"name": "heltec_v4-1", "envs": ["heltec_v4_companion_radio_standalone", "heltec_v4_repeater"]}]


def test_heltec_envs_pair_by_board_in_order_and_a_left_over_env_keeps_its_name():
    envs = ["Heltec_v3_a", "heltec_v4_a", "Heltec_v3_b", "LilyGo_x", "Heltec_v3_c", "heltec_v4_b"]
    assert bp.group(envs) == [
        {"name": "Heltec_v3-1", "envs": ["Heltec_v3_a", "Heltec_v3_b"]},
        {"name": "heltec_v4-1", "envs": ["heltec_v4_a", "heltec_v4_b"]},
        {"name": "LilyGo_x", "envs": ["LilyGo_x"]},
        {"name": "Heltec_v3_c", "envs": ["Heltec_v3_c"]}]


def test_the_full_set_has_every_env_once_no_entry_over_the_pair_size_and_no_v3_beside_a_v4():
    g = bp.group(bp.ALL)
    assert sorted(e for x in g for e in x["envs"]) == sorted(bp.ALL)
    assert len({x["name"] for x in g}) == len(g)
    for x in g:
        if x["name"] == bp.GROUP_NAME:
            continue
        assert len(x["envs"]) <= bp.PAIR_SIZE
        assert len({next((p for p in bp.PAIR_PREFIXES if e.startswith(p)), e) for e in x["envs"]}) == 1
    # 6 V3 and 6 V4 envs in pairs, the nRF52 group and the LilyGo env: 8 build jobs where there were 14
    assert len(g) == 8


def test_every_repo_path_the_workflow_runs_is_a_build_input():
    import re
    root = os.path.join(os.path.dirname(__file__), "..", "..")
    wf = open(os.path.join(root, ".github", "workflows", "target-boards.yml")).read()
    paths = {p.rstrip(".") for p in re.findall(r"\b(?:tools|bin|ci|scripts)/[A-Za-z0-9_./-]+", wf)}
    assert paths, "no repo paths found in the workflow"
    for p in sorted(paths):
        assert os.path.exists(os.path.join(root, p)), p
        if p == "ci/forge_alarm.py":
            continue   # only reports the nightly's verdict: no build depends on it
        is_input = p.startswith(bp.FIRMWARE_DIRS) or p in bp.FIRMWARE_FILES
        assert is_input, "%s is used by the workflow but is not a firmware input" % p
        if p.startswith("tools/"):
            assert p in bp.SHARED_FILES, "%s builds every env, so it must be shared" % p


def test_only_a_finished_scheduled_boards_run_of_this_commit_counts_as_tested():
    run = {"workflow_id": "target-boards.yml", "trigger_event": "schedule", "commit_sha": "abc", "status": "success"}
    assert bp.tested([run], "abc") and bp.tested([dict(run, status="failure")], "abc")
    for other in ({"status": "cancelled"}, {"status": "running"}, {"commit_sha": "def"}, {"workflow_id": "ci.yml"},
                  {"trigger_event": "workflow_dispatch"}):
        assert not bp.tested([dict(run, **other)], "abc"), other
    assert not bp.tested([], "abc")


def test_a_build_tool_change_builds_every_env():
    for tool in bp.BUILD_TOOLS:
        envs, full = bp.plan([tool], False, ["a", "b"], ["a"], {})
        assert full and envs == ["a", "b"], tool
