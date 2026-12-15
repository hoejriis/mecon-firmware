"""ci/sim_plan.py: which simulated-board tests a pull request runs (#30). A change it cannot place runs every test."""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "ci"))
import sim_plan  # noqa: E402

TESTS = {"sim/tests/test_a.py": "import harness\nopen('tools/mecon_release_set.py')",
         "sim/tests/test_b.py": "from test_a import broker",
         "sim/tests/test_c.py": "'.github/workflows/target-boards.yml'"}
SHARED = "import mecon_iface\n"


def test_firmware_and_build_inputs_run_everything():
    for c in ["src/main.cpp", "variants/sim/x.h", "platformio.ini", "lib/x/y.c", "boards/b.json", "bin/idf5_libs.sh",
              "examples/x.cpp", "arch/a.c", "docs/MQTT.md", ".github/workflows/sim-tests.yml", "ci/sim_plan.py"]:
        assert sim_plan.plan([c], TESTS, SHARED) == "full", c


def test_the_harness_and_shared_test_files_run_everything():
    for c in ["sim/harness.py", "sim/shard_times.json", "sim/tests/conftest.py", "sim/tests/helper.py"]:
        assert sim_plan.plan([c], TESTS, SHARED) == "full", c


def test_a_module_the_harness_imports_runs_everything():
    assert sim_plan.plan(["tools/mecon_iface.py"], TESTS, SHARED) == "full"


def test_a_tool_runs_the_tests_that_name_it():
    assert sim_plan.plan(["tools/mecon_release_set.py"], TESTS, SHARED) == ["sim/tests/test_a.py"]
    assert sim_plan.plan([".github/workflows/target-boards.yml"], TESTS, SHARED) == ["sim/tests/test_c.py"]


def test_a_changed_test_runs_itself_and_its_importers():
    assert sim_plan.plan(["sim/tests/test_a.py"], TESTS, SHARED) == ["sim/tests/test_a.py", "sim/tests/test_b.py"]


def test_a_deleted_test_runs_only_its_importers():
    assert sim_plan.plan(["sim/tests/test_gone.py"], TESTS, SHARED) == "none"


def test_nothing_named_runs_nothing():
    assert sim_plan.plan(["ci/size-budget.txt", "README.md"], TESTS, SHARED) == "none"


def test_one_full_path_wins_over_a_list():
    assert sim_plan.plan(["tools/mecon_release_set.py", "src/x.cpp"], TESTS, SHARED) == "full"


def test_the_script_on_this_repository(tmp_path):
    script = os.path.join(HERE, "..", "..", "ci", "sim_plan.py")

    def run(lines):
        f = tmp_path / "changed.txt"
        f.write_text("".join(l + "\n" for l in lines))
        return subprocess.run([sys.executable, script, str(f)], capture_output=True, text=True, check=True).stdout.strip()
    assert run([]) == "full"   # no list of changes: every test
    assert run(["src/main.cpp"]) == "full"
    assert run(["sim/tests/test_sim_plan.py"]) == "files sim/tests/test_sim_plan.py"
