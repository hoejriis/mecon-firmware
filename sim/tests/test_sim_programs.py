"""A plan's build builds only the programs the planned tests start (ci/sim_plan.py --programs, sim/boots.py, Issue #257).
A program left out is a test that cannot run, so anything the reading cannot tell builds every one."""
import os
import re
import subprocess
import sys

import conftest
import pytest

from sim import boots

sys.path.insert(0, os.path.join(os.path.dirname(boots.SIM), "ci"))
import sim_plan  # noqa: E402

A = """
def start(nodes, kind): return nodes(kind, 'x')
def test_one(nodes): nodes('repeater_asan', 'r')
@pytest.mark.parametrize('kind', ['room_server', 'room_server_eth'])
def test_two(nodes, kind): start(nodes, kind)
"""
B = "def test_other(nodes): nodes('sensor', 's'); nodes('companion_wifi', 'c')\ndef test_pure(): pass\n"


def programs(entries, **texts):
    return boots.programs(entries, boots.load(texts or {"test_a.py": A, "test_b.py": B}), boots.envs())


def test_a_one_file_selection_builds_only_its_programs():
    assert programs(["sim/tests/test_a.py"]) == ["sim_repeater_asan", "sim_room_server", "sim_room_server_eth"]
    assert programs(["sim/tests/test_b.py"]) == ["sim_companion_wifi", "sim_sensor"]
    assert programs(["sim/tests/test_a.py", "sim/tests/test_b.py"]) == [
        "sim_companion_wifi", "sim_repeater_asan", "sim_room_server", "sim_room_server_eth", "sim_sensor"]


def test_a_role_entry_builds_what_the_tests_that_boot_the_role_start():
    assert programs(["role=sensor"]) == ["sim_companion_wifi", "sim_sensor"]


def test_a_helper_of_another_file_counts_and_an_imported_test_builds_all():
    c = "from test_a import start\ndef test_x(nodes): start(nodes, 'repeater_ui')\n"
    d = "from test_b import test_other\n"
    texts = {"test_a.py": A, "test_b.py": B, "test_c.py": c, "test_d.py": d}
    assert programs(["sim/tests/test_c.py"], **texts) == ["sim_repeater_ui"]
    assert programs(["sim/tests/test_d.py"], **texts) is None   # pytest runs it here, the reading knows it only in test_b


def test_a_program_started_from_harness_bin_counts():
    head = "from sim.harness import BIN\n"
    one = head + "def run(): return subprocess.check_output([BIN['repeater_eth']])\ndef test_x(): run()\n"
    assert programs(["sim/tests/test_a.py"], **{"test_a.py": one}) == ["sim_repeater_eth"]
    every = sorted(boots.envs().values())
    for use in ("def test_x():\n    for p in BIN.values(): run(p)\n",
                "def run(k): return BIN[k]\ndef test_x(): run('sensor')\n",
                "def test_x(kind='sensor'): run(harness.BIN[kind])\n"):
        assert programs(["sim/tests/test_a.py"], **{"test_a.py": head + use}) == every, use


def test_an_unmapped_test_builds_all():
    cls = "class TestX:\n    def test_x(self, nodes): nodes('sensor', 's')\n"
    block = "if True:\n    def test_x(nodes): nodes('sensor', 's')\n"
    assigned = "test_x = make_a_test()\n"
    for text in (cls, block, assigned):
        assert programs(["sim/tests/test_a.py"], **{"test_a.py": text}) is None, text
    assert programs(["sim/tests/test_gone.py"]) is None
    assert programs(["role=kiss_modem"]) is None


def test_the_plans_line_decides_what_is_built():
    known = boots.load({"test_a.py": A, "test_b.py": B})

    def built(line):
        return sim_plan.programs(line, known)
    assert built("full") == "all"
    assert built("files 1 sim/tests/test_b.py") == "sim_companion_wifi sim_sensor"
    assert built("none") == "none"
    assert built("files 1 sim/tests/test_gone.py") == built("something else") == built("") == "all"
    assert sim_plan.programs("files 1 sim/tests/test_a.py", known, {}) == "all"   # an error: a kind without an environment
    assert sim_plan.programs("files 1 sim/tests/test_b.py", boots.load({"test_b.py": "def test_pure(): pass\n"})) == "none"


def test_the_command_reads_the_repositorys_own_tests():
    def built(line):
        return subprocess.check_output([sys.executable, os.path.join(sim_plan.ROOT, "ci", "sim_plan.py"), "--programs", line],
                                       text=True).strip()
    assert built("files 1 sim/tests/test_toa.py") == "sim_repeater"
    assert built("full") == "all"


def test_every_node_kind_has_its_environment():
    assert boots.envs() == {k: "sim_" + k for k in boots.kinds()}
    with pytest.raises(ValueError):
        boots.envs("BIN = {'sensor': '/usr/bin/sensor'}")


def test_a_boot_of_a_kind_the_reading_missed_fails():
    b = boots.load({"test_a.py": "def test_x(nodes): nodes('repeater', 'x'); nodes('repeater_' + 'eth', 'y')\n"})
    b.check("test_a.py::test_x", "repeater")
    with pytest.raises(AssertionError, match="would not build its program"):
        b.check("test_a.py::test_x", "repeater_eth")


def test_a_planned_run_asks_only_for_the_programs_it_built():
    programs_of = {"sensor": "/s", "repeater": "/r"}
    assert conftest._wanted(programs_of, None) == conftest._wanted(programs_of, "all") == programs_of
    assert conftest._wanted(programs_of, "sim_sensor") == {"sensor": "/s"}
    assert conftest._wanted(programs_of, "none") == {}


def test_the_build_step_builds_the_planned_environments(tmp_path):
    workflow = open(os.path.join(sim_plan.ROOT, ".github", "workflows", "sim-tests.yml"), encoding="utf-8").read()
    step = re.search(r"- name: Build the sim_\* environments the plan needs\n.*?\n        run: \|\n(.*?)\n      - uses:",
                     workflow, re.S).group(1)
    pio = tmp_path / "bin" / "pio"
    pio.parent.mkdir()
    pio.write_text("""#!/bin/sh
if [ "$1" = project ]; then echo '[["env:sim_a", []], ["env:sim_b", []], ["env:board", []]]'; exit; fi
echo "$@" >> ran
for a in "$@"; do case $a in sim_*) mkdir -p .pio/build/$a; : > .pio/build/$a/program ;; esac; done
""")
    pio.chmod(0o755)
    for envs, ran in (("sim_b", "run -e sim_b\n"), ("all", "run -e sim_a -e sim_b\n"), ("", "run -e sim_a -e sim_b\n"),
                      ("none", "")):
        d = tmp_path / ("run-" + (envs or "unset"))
        d.mkdir()
        env = dict(os.environ, PATH=str(pio.parent) + os.pathsep + os.environ["PATH"], ENVS=envs, PIO_JOBS="")
        subprocess.run(["bash", "-eo", "pipefail", "-c", step], cwd=d, env=env, check=True, capture_output=True)
        assert ((d / "ran").read_text() if ran else "") == ran and (d / "ran").exists() == bool(ran), envs
        packed = subprocess.check_output(["tar", "-tf", "sim-programs.tar"], cwd=d, text=True).split()
        assert packed == [".pio/build/%s/program" % e for e in ran.split() if e.startswith("sim_")], envs
