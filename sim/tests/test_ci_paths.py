"""ci/ci_paths.py: which workflows the CI workflow calls for a change (Issue #50)."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "ci"))
import ci_paths  # noqa: E402

NONE = {"code": False, "floor": False, "mutation": False}
ALL = {"code": True, "floor": True, "mutation": True}


def test_docs_only_runs_nothing():
    assert ci_paths.plan(["docs/MQTT.md", "README.md", "examples/companion_radio/NOTES.md"], False) == NONE


def test_docs_the_tests_read_are_code():
    for p in ["docs/CLI_REFERENCE.md", "docs/UI.md", "docs/ui/main.txt", "docs/contract/schema/x.json"]:
        assert ci_paths.plan([p], False)["code"], p


def test_a_tool_is_code_but_not_floor_or_mutation():
    assert ci_paths.plan(["tools/mecon_release_set.py"], False) == {"code": True, "floor": False, "mutation": False}


def test_firmware_source_runs_code_and_mutation():
    assert ci_paths.plan(["src/helpers/x.cpp"], False) == {"code": True, "floor": False, "mutation": True}


def test_a_variant_runs_floor_and_only_the_sim_variant_runs_mutation():
    assert ci_paths.plan(["variants/heltec_v3/target.cpp"], False) == {"code": True, "floor": True, "mutation": False}
    assert ci_paths.plan(["variants/sim/target.cpp"], False) == ALL


def test_the_ini_runs_everything():
    assert ci_paths.plan(["platformio.ini"], False) == ALL


def test_a_prefix_is_not_a_directory_match():
    # a directory rule ("src/") does not match a sibling such as "srcx/"
    assert ci_paths.plan(["srcx/a.py"], False) == {"code": True, "floor": False, "mutation": False}
    # a file rule matches that file only, not a longer name that starts with it
    assert ci_paths.plan(["platformio.ini.orig"], False) == {"code": True, "floor": False, "mutation": False}


def test_the_ci_workflow_and_this_file_run_everything():
    assert ci_paths.plan([".github/workflows/ci.yml"], False) == ALL
    assert ci_paths.plan(["ci/ci_paths.py"], False) == ALL


def test_run_all():
    assert ci_paths.plan([], True) == ALL


def test_main_prints_github_output_lines(tmp_path, capsys):
    f = tmp_path / "changed.txt"
    f.write_text("docs/MQTT.md\n\nsrc/a.cpp\n")
    ci_paths.main(["ci_paths.py", str(f), "false"])
    assert capsys.readouterr().out.splitlines() == ["code=true", "floor=false", "mutation=true"]
