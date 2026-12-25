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
              "examples/x.cpp", "arch/a.c", "docs/contract/OPERATIONS.md", ".github/workflows/sim-tests.yml", "ci/sim_plan.py"]:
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


def test_a_module_the_harness_imports_through_another_runs_everything():
    # the real chain: the harness imports meshcore_companion, which imports mecon_iface; mecon_iface is never named in
    # the harness itself
    modules = {"meshcore_companion": "import mecon_iface\n", "mecon_iface": "import struct\n", "unrelated": "x = 1\n"}
    shared = sim_plan.shared_closure("import meshcore_companion\n", modules)
    assert sim_plan.plan(["tools/mecon_iface.py"], TESTS, shared) == "full"
    assert sim_plan.plan(["tools/bench/meshcore_companion.py"], TESTS, shared) == "full"
    assert "x = 1" not in shared   # a module nothing imports stays out


def test_the_closure_matches_whole_names_only():
    assert sim_plan.shared_closure("import mecon_iface_v2\n", {"mecon_iface": "secret\n"}) == "import mecon_iface_v2\n"


def test_the_real_tree_runs_everything_for_a_module_the_harness_reaches():
    # the repository's own harness, conftest.py and tools/: a change to mecon_iface.py must plan full
    import tempfile
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
        f.write("tools/mecon_iface.py\n")
    try:
        out = subprocess.run([sys.executable, os.path.join(HERE, "..", "..", "ci", "sim_plan.py"), f.name],
                             capture_output=True, text=True, check=True).stdout.strip()
    finally:
        os.unlink(f.name)
    assert out == "full"


def test_a_data_file_runs_the_tests_that_read_its_directory():
    tests = {"sim/tests/test_w.py": "glob.glob('.github/workflows/*.yml')", "sim/tests/test_x.py": "nothing"}
    assert sim_plan.plan([".github/workflows/other.yml"], tests, "") == ["sim/tests/test_w.py"]


def test_a_data_file_the_harness_text_mentions_is_not_a_module():
    # a comment in a harness module names README.md; only a Python module is imported, by its whole name
    shared = "see README.md\nimport mecon_iface\n"
    assert sim_plan.plan(["README.md"], TESTS, shared) == "none"
    assert sim_plan.plan(["tools/mecon_iface_hw.py"], {}, shared) == "none"
    assert sim_plan.plan(["tools/mecon_iface.py"], {}, shared) == "full"


def test_the_estimate_sums_each_files_measured_tests():
    times = {"test_a.py::t1": 30.0, "test_a.py::t2": 45.0, "test_ab.py::t": 999.0}
    assert sim_plan.estimate(["sim/tests/test_a.py"], times) == 75.0
    assert sim_plan.estimate(["sim/tests/test_new.py"], times, unknown=60.0) == 60.0


def test_a_files_set_longer_than_one_shard_runs_full_on_the_shards():
    # a set above one shard's time would run serially in one job, past the six shards and the job's limit
    times = {"test_slow.py::t": 1000.0, "test_fast.py::t": 10.0}
    assert sim_plan.capped(["sim/tests/test_slow.py", "sim/tests/test_fast.py"], times, limit=1000.0) == "full"
    assert sim_plan.capped(["sim/tests/test_slow.py"], times, limit=1000.0) == ["sim/tests/test_slow.py"]
    assert sim_plan.capped("none", times) == "none" and sim_plan.capped("full", times) == "full"


def test_a_firmware_change_runs_its_areas_tests_not_everything():
    # the map itself is checked in test_sim_areas.py; here, that plan() uses it: a mapped source adds its areas' tests
    # (and the source scan), a shared or unplaced one runs everything
    got = sim_plan.plan(["src/helpers/mqtt/MqttCore.cpp"], TESTS, SHARED)
    assert "sim/tests/test_companion_mqtt.py" in got and "sim/tests/test_mqtt_ws.py" in got
    assert sim_plan.plan(["src/helpers/mqtt/MqttCore.cpp", "src/Mesh.cpp"], TESTS, SHARED) == "full"
