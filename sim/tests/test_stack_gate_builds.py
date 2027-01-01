"""The build and stack gate steps of .github/workflows/target-boards.yml, run with a stand-in PlatformIO (Issue #251).

PlatformIO empties .pio/build when a project option changes, the build flags among them. The stand-in does the same, so a job
whose envs do not all build with the same flags loses its earlier builds here as it does in CI."""
import json
import os
import subprocess

import yaml

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WORKFLOW = yaml.safe_load(open(os.path.join(ROOT, ".github/workflows/target-boards.yml")))
STACK_ENVS = json.loads(WORKFLOW["env"]["STACK_ENVS"])
LOADER = "WioTrackerL1_loader"
FLAGS = "-fstack-usage -fcallgraph-info=su"

PIO = """#!/bin/bash
for env; do :; done                              # the last argument
[ "$env" = "$BREAK" ] && exit 1
[ "$(cat .pio/build/flags 2>/dev/null)" = "$PLATFORMIO_BUILD_FLAGS" ] || rm -rf .pio/build
mkdir -p ".pio/build/$env"; echo "$PLATFORMIO_BUILD_FLAGS" > .pio/build/flags
[ "$env" = "$NO_IMAGE" ] || touch ".pio/build/$env/firmware.elf"
echo "$env|$PLATFORMIO_BUILD_FLAGS" >> built
"""
PYTHON = """#!/bin/bash
echo "${2##*/}" >> checked                       # tools/stack_callgraph.py .pio/build/<env> ...
"""


def step(name):
    return next(s for s in WORKFLOW["jobs"]["build"]["steps"] if s.get("name", "").startswith(name))["run"]


def run(tmp_path, envs, **extra):
    """The two steps for one job's envs: (exit of the build step, of the gate step, envs built with their flags, envs checked)."""
    tools = tmp_path / "bin"
    tools.mkdir()
    for name, text in (("pio", PIO), ("python3", PYTHON)):
        (tools / name).write_text(text)
        (tools / name).chmod(0o755)
    env = dict(os.environ, PATH="%s:%s" % (tools, os.environ["PATH"]), ENVS=" ".join(envs), STACK_ENVS=json.dumps(STACK_ENVS),
               GITHUB_STEP_SUMMARY=str(tmp_path / "summary"), PLATFORMIO_BUILD_FLAGS="", **extra)
    codes = [subprocess.run(["bash", "-e", "-c", step(s)], cwd=tmp_path, env=env, stdout=subprocess.DEVNULL).returncode
             for s in ("Build", "Worst-case stack depth")]

    def lines(name):
        return (tmp_path / name).read_text().split("\n")[:-1] if (tmp_path / name).exists() else []
    return codes[0], codes[1], dict(l.split("|") for l in lines("built")), lines("checked")


def test_every_guarded_env_is_checked_when_the_loader_builds_last(tmp_path):
    build, gate, built, checked = run(tmp_path, STACK_ENVS + [LOADER])
    assert (build, gate) == (0, 0)
    assert checked == STACK_ENVS
    assert set(built.values()) == {FLAGS}


def test_a_guarded_env_with_no_build_fails_the_gate_and_the_rest_are_checked(tmp_path):
    lost = STACK_ENVS[0]
    build, gate, _, checked = run(tmp_path, STACK_ENVS, NO_IMAGE=lost)
    assert build == 0 and gate != 0
    assert checked == [e for e in STACK_ENVS if e != lost]


def test_a_failed_build_leaves_the_others_checked(tmp_path):
    broken = STACK_ENVS[1]
    build, gate, _, checked = run(tmp_path, STACK_ENVS + [LOADER], BREAK=broken)
    assert build != 0 and gate != 0
    assert checked == [e for e in STACK_ENVS if e != broken]


def test_a_job_without_a_guarded_env_builds_as_before_and_has_nothing_to_check(tmp_path):
    build, gate, built, checked = run(tmp_path, ["Heltec_v3_repeater", "Heltec_v3_room_server"])
    assert (build, gate, checked) == (0, 0, [])
    assert set(built.values()) == {""}
