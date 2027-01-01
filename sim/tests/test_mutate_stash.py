"""sim/mutate.sh (#46): a mutant rebuilds only the sim envs that compile its file, and the clean programs come back from a
stash of a clean build instead of a second build. Runs the real script in a throwaway repository whose sim/build.sh is a
stub: each env's program is a copy of the one source file it compiles, so a test can see whether it holds a mutant."""
import os
import shutil
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.join(HERE, "..", "..")

STUB_BUILD = r"""#!/bin/sh
# stub: sim_a compiles src/a.cpp, sim_b compiles src/b.cpp; a program is a copy of its source
cd "$(dirname "$0")/.." || exit 1
DEFAULT_ENVS="sim_a sim_b"
if [ "${1:-}" = "--envs" ]; then echo "$DEFAULT_ENVS"; exit 0; fi
ENVS=${*:-$DEFAULT_ENVS}
mkdir -p .sim-logs; echo "$ENVS" >> .sim-logs/build_calls
for e in $ENVS; do
  src=src/${e#sim_}.cpp
  # PlatformIO's layout: <build>/<dir>/<stem>.o, no source extension
  mkdir -p ".pio/build/$e/src"; : > ".pio/build/$e/src/${e#sim_}.o"
  # SCons judges a target by the signatures of its inputs at its last build, not by the program file: a program that
  # is there, built from the same source, is up to date even when something else replaced the file since
  if [ -f ".pio/build/$e/program" ] && cmp -s "$src" ".pio/build/$e/sig"; then continue; fi
  cp "$src" ".pio/build/$e/program"; cp "$src" ".pio/build/$e/sig"
done
# WIPE: the build removes the envs it was not asked for, as some PlatformIO states do
if [ -n "${WIPE:-}" ]; then
  for e in $DEFAULT_ENVS; do case " $ENVS " in *" $e "*) ;; *) rm -rf ".pio/build/$e" ;; esac; done
fi
echo "exit=0"
"""

PROBE = """import os
def test_no_mutant_in_any_program():
    for e in ("sim_a", "sim_b"):
        assert "bad" not in open(os.path.join(".pio", "build", e, "program")).read(), e
"""

MUTANTS = """mutate m_a src/a.cpp 'int a = 1; // good' 'int a = 2; // bad' sim/tests/test_probe.py
mutate m_t tools/t.py 'x = 1' 'x = 2' sim/tests/test_probe.py
mutate m_w .github/workflows/w.yml 'x: 1' 'x: 2' sim/tests/test_probe.py
mutate m_h src/common.h '#define K 1' '#define K 2' sim/tests/test_probe.py
mutate m_a_twin src/a.cpp 'int a = 1; // good' 'int a = 2; // bad' sim/tests/test_probe.py
"""


def git(cwd, *args):
    subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True)


@pytest.fixture
def repo(tmp_path):
    r = tmp_path / "r"
    (r / "sim" / "mutants").mkdir(parents=True)
    (r / "sim" / "tests").mkdir()
    (r / "src").mkdir()
    (r / "tools").mkdir()
    shutil.copy(os.path.join(REPO, "sim", "mutate.sh"), r / "sim" / "mutate.sh")
    shutil.copy(os.path.join(REPO, "sim", "run.sh"), r / "sim" / "run.sh")
    (r / "sim" / "build.sh").write_text(STUB_BUILD)
    os.chmod(r / "sim" / "build.sh", 0o755)
    (r / "sim" / "mutants" / "010_t.sh").write_text(MUTANTS)
    (r / "sim" / "tests" / "test_probe.py").write_text(PROBE)
    (r / "src" / "a.cpp").write_text("int a = 1; // good\n")
    (r / "src" / "b.cpp").write_text("int b = 1; // good\n")
    (r / "tools" / "t.py").write_text("x = 1\n")
    (r / ".github" / "workflows").mkdir(parents=True)
    (r / ".github" / "workflows" / "w.yml").write_text("x: 1\n")
    (r / "src" / "common.h").write_text("#define K 1\n")
    (r / ".gitignore").write_text(".pio\n.sim-logs/\n")
    git(r, "init", "-q")
    git(r, "-c", "user.name=t", "-c", "user.email=t@example.invalid", "add", "-A")
    git(r, "-c", "user.name=t", "-c", "user.email=t@example.invalid", "commit", "-q", "-m", "t")
    return r


def mutate(repo, name, **env):
    # the script runs `python3 -m pytest`: the interpreter running this test, which has pytest
    path = os.path.dirname(sys.executable) + os.pathsep + os.environ.get("PATH", "")
    e = dict(os.environ, SIM_NO_DOCKER="1", PATH=path, **env)
    return subprocess.run(["sh", "sim/mutate.sh", name], cwd=repo, env=e, capture_output=True, text=True)


def builds(repo):
    return (repo / ".sim-logs" / "build_calls").read_text().split("\n")[:-1]


def program(repo, env):
    return (repo / ".pio" / "build" / env / "program").read_text()


def test_a_cpp_mutant_builds_only_its_env_and_the_clean_programs_come_back(repo):
    r = mutate(repo, "m_a")
    assert r.returncode == 0, r.stdout + r.stderr   # caught
    assert builds(repo) == ["sim_a sim_b", "sim_a"]   # the clean stash build, then only the env that compiles a.cpp
    assert "bad" not in program(repo, "sim_a") and "bad" not in program(repo, "sim_b")
    assert (repo / "src" / "a.cpp").read_text() == "int a = 1; // good\n"


def test_the_stash_is_built_once_per_head(repo):
    mutate(repo, "m_a")
    mutate(repo, "m_a")
    assert builds(repo) == ["sim_a sim_b", "sim_a", "sim_a"]


@pytest.mark.parametrize("name", ["m_t", "m_w"])
def test_a_tool_or_workflow_mutant_builds_no_sim_env(repo, name):
    r = mutate(repo, name)
    assert "no sim env" in r.stdout
    assert builds(repo) == ["sim_a sim_b"]   # the stash only


def test_a_program_a_partial_build_removed_comes_back_from_the_stash(repo):
    r = mutate(repo, "m_a", WIPE="1")
    assert r.returncode == 0, r.stdout + r.stderr
    assert "bad" not in program(repo, "sim_b")   # wiped by the partial build, restored clean
    assert "bad" not in program(repo, "sim_a")


def test_a_new_head_makes_a_new_stash(repo):
    mutate(repo, "m_a")
    (repo / "src" / "b.cpp").write_text("int b = 3; // good\n")
    git(repo, "-c", "user.name=t", "-c", "user.email=t@example.invalid", "commit", "-qam", "b")
    mutate(repo, "m_a")
    assert builds(repo) == ["sim_a sim_b", "sim_a", "sim_a sim_b", "sim_a"]
    assert program(repo, "sim_b") == "int b = 3; // good\n"


def test_a_header_mutant_builds_every_env(repo):
    mutate(repo, "m_h")
    assert builds(repo) == ["sim_a sim_b", "sim_a sim_b"]


def test_a_mutant_program_a_killed_run_left_behind_is_replaced_from_the_stash(repo):
    mutate(repo, "m_a")
    # a run killed mid-mutant: sim_b holds a mutant's program, the source is clean and the stash is still valid
    (repo / ".pio" / "build" / "sim_b" / "program").write_text("int b = 2; // bad\n")
    r = mutate(repo, "m_a")
    assert r.returncode == 0, r.stdout + r.stderr   # caught for its own mutant, not for the leftover
    assert builds(repo) == ["sim_a sim_b", "sim_a", "sim_a"]   # the stash is reused, not rebuilt
    assert "bad" not in program(repo, "sim_b")


def test_a_mutant_identical_to_the_one_before_it_runs_its_own_program(repo):
    # The weekly run of 2026-12-20: 59 of 60 survivors repeated the mutant before them (same file, same change). The
    # source then matches the objects the first one built, so the build left the stashed clean program in place and
    # the twin's tests ran the clean code. Each env a mutant builds must link again.
    assert mutate(repo, "m_a").returncode == 0
    r = mutate(repo, "m_a_twin")
    assert r.returncode == 0 and "SURVIVED" not in r.stdout, r.stdout + r.stderr   # caught
    assert "bad" not in program(repo, "sim_a")   # and the clean program is back afterwards


def test_a_python_mutant_leaves_no_bytecode_for_the_next_one(repo, monkeypatch):
    # Python takes a .pyc for current when the source has the same size and the same whole second: two mutants of one
    # file, run within a second, shared one, and the second was judged on the first one's code
    monkeypatch.delenv("PYTHONDONTWRITEBYTECODE", raising=False)
    (repo / "sim" / "mutants" / "020_py.sh").write_text("mutate m_py tools/t.py 'x = 1' 'x = 2' sim/tests/test_t.py\n")
    (repo / "sim" / "tests" / "test_t.py").write_text(
        "import sys\nsys.path.insert(0, 'tools')\nimport t\ndef test_x():\n    assert t.x == 1\n")
    git(repo, "add", "-A")
    git(repo, "-c", "user.name=t", "-c", "user.email=t@example.invalid", "commit", "-qm", "py")
    r = mutate(repo, "m_py")
    assert r.returncode == 0 and "MUTATION m_py -> exit 1" in r.stdout, r.stdout + r.stderr   # caught, so t was imported
    assert not (repo / "tools" / "__pycache__").exists()
