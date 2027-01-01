"""ci/board_plan.py: which boards a pull request builds (.github/workflows/target-boards.yml, job plan; #56, #248)."""
import glob
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "ci"))
import board_plan as bp  # noqa: E402

VARIANTS = {"heltec_v4": {e for e in bp.ALL if e.startswith("heltec_v4_")} | {"not_in_all"},
            "t1000-e": {e for e in bp.ALL if e.startswith("t1000e_")}, "sim": {"sim_x"}}
STACK = json.loads(re.search(r"^  STACK_ENVS: '([^']*)'", open(os.path.join(ROOT, ".github/workflows/target-boards.yml")).read(),
                             re.M).group(1))


def run(changed, full=False, extra=frozenset(), budget=None):
    return bp.plan(changed, full, bp.ALL, VARIANTS, extra, budget)


def in_order(envs):
    return [e for e in bp.ALL if e in envs]


SHARED = in_order(bp.SHARED_SET)


def role_of(env):
    return next(r for r in ("companion", "repeater", "room_server") if r in env)


def test_nothing_that_is_firmware_builds_nothing():
    for path in ["docs/UI.md", "README.md", "ci/sim_plan.py", "tools/foo.py", "sim/tests/x.py",
                 ".github/workflows/sim-tests.yml", "ci/forge_alarm.py"]:
        assert run([path]) == ([], False), path


def test_no_changed_files_builds_nothing():
    assert run([]) == ([], False)


def test_a_shared_source_change_builds_the_shared_set():
    for path in ["src/x.cpp", "src/helpers/iface/IfaceOps.cpp", "src/helpers/ui/UITask.h", "bin/foo.sh", "arch/stm32/x.cpp", "lib/x/y.c"]:
        assert run([path]) == (SHARED, False), path


def test_a_shared_source_change_adds_only_the_loader_whatever_roles_come_with_it():
    loader_too = run(["src/x.cpp"] + list(bp.ROLES) + list(bp.LOADER_ONLY + bp.LOADER_SHARED))[0]
    assert loader_too == in_order(SHARED + [bp.LOADER])


def test_a_shared_source_change_builds_every_env_the_stack_gate_checks():
    for path in ["src/x.cpp", "src/helpers/nrf52/x.cpp", "lib/x/y.c", "bin/foo.sh", "ci/board_plan.py"]:
        assert set(STACK) <= set(run([path])[0]), path
    assert sorted(len(g["envs"]) for g in bp.group(SHARED)) == [2, 8]   # two build jobs: the V3 pair and the nRF52 envs


def test_a_role_only_change_builds_that_role_on_the_v3_and_in_every_env_the_stack_gate_checks():
    want = {"examples/companion_radio/MyMesh.cpp": {"companion"}, "src/helpers/ui/companion-new/UITask.cpp": {"companion"},
            "src/helpers/ui/companion-orig/UITask.cpp": {"companion"}, "examples/simple_repeater/MyMesh.cpp": {"repeater"},
            "examples/simple_room_server/MyMesh.cpp": {"room_server"}, "src/helpers/ui/server/UITask.cpp": {"repeater", "room_server"}}
    for path, roles in want.items():
        envs, full = run([path])
        assert not full and {role_of(e) for e in envs} == roles, path
        for role in roles:   # an ESP32-S3 build, and the role's envs of the stack gate
            assert any(e.startswith("Heltec_v3_") for e in envs if role_of(e) == role), path
            assert {e for e in STACK if role_of(e) == role} <= set(envs), path


def test_two_roles_build_both_and_a_role_with_shared_source_builds_the_shared_set():
    both = run(["examples/simple_repeater/a.cpp", "examples/simple_room_server/b.cpp"])
    assert both == (in_order(bp.REPEATER + bp.ROOM_SERVER), False)
    assert run(["examples/simple_room_server/b.cpp", "src/y.cpp"]) == (SHARED, False)


def test_an_example_none_of_the_boards_runs_builds_nothing():
    assert run(["examples/simple_sensor/main.cpp"]) == ([], False)


def test_the_loader_builds_when_the_change_reaches_it():
    for path in bp.LOADER_ONLY:
        assert run([path]) == ([bp.LOADER], False), path
    for path in bp.LOADER_SHARED:
        assert run([path]) == (in_order(SHARED + [bp.LOADER]), False), path


def test_the_loader_lists_name_every_source_it_compiles():
    """Its build_src_filter is loader/nrf52 and DepHmac.cpp; follow their includes."""
    seen, todo = set(), glob.glob(os.path.join(ROOT, "src/loader/nrf52/*.cpp")) + [os.path.join(ROOT, "src/helpers/deployment/DepHmac.cpp")]
    while todo:
        path = os.path.normpath(todo.pop())
        if path in seen or not os.path.isfile(path):
            continue
        seen.add(path)
        for name in re.findall(r'#\s*include\s*[<"]([^>"]+)', open(path, encoding="utf-8").read()):
            todo += [os.path.join(os.path.dirname(path), name), os.path.join(ROOT, "src", name)]
    assert {os.path.relpath(p, ROOT) for p in seen} == set(bp.LOADER_ONLY + bp.LOADER_SHARED)


def test_the_role_sources_are_compiled_by_their_role_alone():
    """No source outside a role's directories includes a file of them, but the variants' own screens (built with their variant)."""
    for d, _, files in os.walk(os.path.join(ROOT, "src")):
        rel = os.path.relpath(d, ROOT) + "/"
        if any(rel.startswith(r) for r in bp.ROLES):
            continue
        for name in files:
            text = open(os.path.join(d, name), encoding="utf-8", errors="replace").read()
            assert not re.search(r'#\s*include\s*[<"][^>"]*(ui/)?(companion-new|companion-orig|server)/', text), rel + name
    for r in bp.ROLES:
        assert os.path.isdir(os.path.join(ROOT, r)), r


def test_variant_only_builds_that_variant_only():
    assert run(["variants/heltec_v4/target.cpp"]) == (in_order(VARIANTS["heltec_v4"]), False)
    assert run(["variants/heltec_v4/x.h", "variants/t1000-e/y.h"]) == (in_order(VARIANTS["heltec_v4"] | VARIANTS["t1000-e"]), False)


def test_variant_with_no_envs_builds_nothing():
    assert run(["variants/sim/x.cpp"]) == ([], False)


def test_variant_plus_source_is_the_shared_set_and_the_variant():
    assert run(["variants/heltec_v4/x.cpp", "src/y.cpp"]) == (in_order(set(SHARED) | VARIANTS["heltec_v4"]), False)


def test_shared_inputs_build_everything():
    for path in ["platformio.ini", "ci/lib-lock.json", "ci/release-variants.json",
                 "ci/known-upstream-failures.txt", "boards/x.json"]:
        assert run([path]) == (bp.ALL, True), path


def test_the_build_job_itself_builds_the_shared_set_and_the_loader():
    for path in bp.BUILD_JOB:
        assert os.path.exists(os.path.join(ROOT, path)), path
        assert run([path]) == (in_order(SHARED + [bp.LOADER]), False), path


def test_the_size_check_is_part_of_the_build_job():
    assert run(["ci/size_check.py"]) == (in_order(SHARED + [bp.LOADER]), False)


INI = """[platformio]
default_envs = none
[base]
build_flags = -D X
[env:native]
build_src_filter =
  +<a.cpp>
[env:native_y]
extends = env:native
"""


def test_native_only_tells_a_test_section_from_what_a_board_builds():
    assert bp.native_only(INI, INI.replace("+<a.cpp>", "+<a.cpp>\n  +<b.cpp>"))
    assert bp.native_only(INI, INI + "[env:native_z]\nextends = env:native\n")
    assert not bp.native_only(INI, INI.replace("-D X", "-D Z"))
    assert not bp.native_only(INI, INI.replace("-D X", "-D Z").replace("+<a.cpp>", "+<b.cpp>"))
    assert not bp.native_only(INI, INI + "[env:board]\n")
    assert not bp.native_only(None, INI)


def test_no_board_takes_anything_from_a_native_section():
    for ini in glob.glob(os.path.join(ROOT, "variants/*/platformio.ini")) + [os.path.join(ROOT, "platformio.ini")]:
        for name, body in re.findall(r"^\[([^\]]+)\]\n(.*?)(?=^\[|\Z)", open(ini).read(), re.M | re.S):
            assert name.startswith(bp.NATIVE) or bp.NATIVE not in re.sub(r"[;#].*", "", body), "%s [%s]" % (ini, name)


def test_main_reads_the_base_platformio_ini(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    monkeypatch.setenv("FULL", "false")
    monkeypatch.setenv("GITHUB_OUTPUT", str(tmp_path / "out"))

    def envs(base):
        (tmp_path / "out").write_text("")
        (tmp_path / "platformio-base.ini").unlink(missing_ok=True)
        if base:
            (tmp_path / "platformio-base.ini").write_text(base)
        bp.main()
        return json.loads((tmp_path / "out").read_text().split("\n")[0].split("=", 1)[1])
    (tmp_path / "changed.txt").write_text("platformio.ini\n")
    (tmp_path / "platformio.ini").write_text(INI)
    assert envs(INI.replace("a.cpp", "c.cpp")) == []
    assert envs(INI.replace("-D X", "")) == bp.ALL
    assert envs(None) == bp.ALL


ROW = "heltec_v4_companion_radio_wifi"
BASE_BUDGET = """# budgets
t1000e_repeater                 1000  100
heltec_v4_companion_radio_wifi  2000  200
WioTrackerL1_loader             300   30
"""


def test_a_budget_row_change_builds_that_env():
    head = BASE_BUDGET.replace("wifi  2000", "wifi  2048")
    rows = bp.budget_changed_envs(BASE_BUDGET, head)
    assert run(["ci/size-budget.txt"], budget=rows) == ([ROW], False)
    assert run(["ci/size-budget.txt", "src/x.cpp"], budget=rows) == (in_order(SHARED + [ROW]), False)


def test_a_budget_comment_or_spacing_change_builds_nothing():
    head = BASE_BUDGET.replace("# budgets", "# budgets, raised for a reason").replace("t1000e_repeater                 1000", "t1000e_repeater 1000")
    assert bp.budget_changed_envs(BASE_BUDGET, head) == set()
    assert run(["ci/size-budget.txt"], budget=set()) == ([], False)


def test_an_added_or_removed_budget_row_counts_as_changed():
    head = BASE_BUDGET.replace("t1000e_repeater                 1000  100\n", "") + "t1000e_room_server 500 50\n"
    assert bp.budget_changed_envs(BASE_BUDGET, head) == {"t1000e_repeater", "t1000e_room_server"}


def test_a_budget_row_for_an_env_outside_the_list_builds_nothing():
    assert run(["ci/size-budget.txt"], budget={"parked_env"}) == ([], False)


def test_a_budget_change_with_no_base_copy_builds_everything():
    assert bp.budget_changed_envs(None, BASE_BUDGET) is None
    assert run(["ci/size-budget.txt"]) == (bp.ALL, True)   # the default: unknown rows


def test_a_budget_change_with_a_shared_input_still_builds_everything():
    assert run(["ci/size-budget.txt", "platformio.ini"], budget={ROW}) == (bp.ALL, True)


def test_full_flag_builds_everything():
    assert run([], full=True) == (bp.ALL, True)
    assert run(["docs/UI.md"], full=True) == (bp.ALL, True)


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
    assert run(["two.py"], extra=extra) == (SHARED, False)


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
    monkeypatch.setenv("FULL", "false")
    monkeypatch.setenv("GITHUB_OUTPUT", str(tmp_path / "out"))
    bp.main()
    got = dict(l.split("=", 1) for l in (tmp_path / "out").read_text().split("\n") if l)
    assert set(json.loads(got["envs"])) == {"t1000e_repeater", "heltec_v4_room_server"}


def test_real_repo_lists_are_consistent(tmp_path, monkeypatch):
    assert set(STACK + bp.SHARED_SET + [bp.LOADER] + [e for r in bp.ROLES.values() for e in r]) <= set(bp.ALL)
    assert len(set(bp.ALL)) == len(bp.ALL)
    # the real variants directories define every env in ALL that a variant-only change could name
    defined = set()
    for ini in glob.glob(os.path.join(ROOT, "variants/*/platformio.ini")) + [os.path.join(ROOT, "platformio.ini")]:
        defined |= set(re.findall(r"^\[env:([^\]]+)\]", open(ini).read(), re.M))
    assert set(bp.ALL) <= defined
    # main() against the real repository, for a source change and a docs change
    monkeypatch.chdir(ROOT)
    monkeypatch.setenv("FULL", "false")
    for changed, want in (("src/x.cpp\n", set(SHARED)), ("docs/x.md\n", set())):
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
            assert p in bp.BUILD_JOB, "%s runs for every build, so it is part of the build job" % p


def test_only_a_finished_scheduled_boards_run_of_this_commit_counts_as_tested():
    run = {"workflow_id": "target-boards.yml", "trigger_event": "schedule", "commit_sha": "abc", "status": "success"}
    assert bp.tested([run], "abc") and bp.tested([dict(run, status="failure")], "abc")
    for other in ({"status": "cancelled"}, {"status": "running"}, {"commit_sha": "def"}, {"workflow_id": "ci.yml"},
                  {"trigger_event": "workflow_dispatch"}):
        assert not bp.tested([dict(run, **other)], "abc"), other
    assert not bp.tested([], "abc")
