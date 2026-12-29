"""The measured coverage map (ci/sim_coverage_map.py, Issue #190): gcov's JSON to {source: [test files]}, on fixture data.
No build: gcov itself is stood in for."""
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "ci"))
import sim_coverage_map as M  # noqa: E402

REPO = "/repo"


def doc(*files, cwd=REPO):
    return {"current_working_directory": cwd,
            "files": [{"file": f, "lines": [{"line_number": 1, "count": c} for c in counts]} for f, counts in files]}


def test_a_source_counts_only_when_a_line_of_it_ran():
    docs = [doc(("src/helpers/Ran.cpp", [0, 3]), ("src/helpers/Never.cpp", [0, 0]), ("src/helpers/Ran.h", [1]))]
    assert M.covered_sources(docs, REPO) == {"src/helpers/Ran.cpp", "src/helpers/Ran.h"}


def test_files_outside_the_repository_and_its_build_are_dropped():
    docs = [doc(("/usr/include/c++/12/bits/stl_vector.h", [5]),
                ("/home/dev/.platformio/lib/Crypto/SHA256.cpp", [2]),
                (".pio/build/sim_companion/generated.cpp", [1]),
                ("/repo/src/Abs.cpp", [1]),
                ("examples/companion_radio/main.cpp", [1]))]
    assert M.covered_sources(docs, REPO) == {"src/Abs.cpp", "examples/companion_radio/main.cpp"}


def test_a_relative_path_is_read_from_gcovs_working_directory():
    docs = [doc(("../src/Up.cpp", [1]), cwd="/repo/variants")]
    assert M.covered_sources(docs, REPO) == {"src/Up.cpp"}


def test_each_source_lists_the_test_files_that_ran_it_and_no_other():
    per_test = {"sim/tests/test_a.py": {"src/A.cpp", "src/Both.cpp"}, "sim/tests/test_b.py": {"src/Both.cpp"},
                "sim/tests/test_quiet.py": set()}
    m = M.build_map(per_test)
    assert m["map"] == {"src/A.cpp": ["sim/tests/test_a.py"],
                        "src/Both.cpp": ["sim/tests/test_a.py", "sim/tests/test_b.py"]}
    assert m["tests"] == ["sim/tests/test_a.py", "sim/tests/test_b.py", "sim/tests/test_quiet.py"]


def test_a_test_file_whose_nodes_ran_nothing_is_listed_not_dropped():
    m = M.build_map({"sim/tests/test_quiet.py": set(), "sim/tests/test_a.py": {"src/A.cpp"}})
    assert m["without_data"] == ["sim/tests/test_quiet.py"]
    assert "sim/tests/test_quiet.py" in m["tests"]


def test_gcovs_output_of_several_inputs_is_read_whole():
    text = json.dumps(doc(("src/A.cpp", [1]))) + "\n" + json.dumps(doc(("src/B.cpp", [1]))) + "\n"
    assert len(M.json_documents(text)) == 2
    assert M.json_documents("") == []


def test_collect_reads_one_directory_per_test_file_and_pairs_each_count_with_its_notes(tmp_path):
    build = tmp_path / "repo" / ".pio" / "build" / "sim_companion" / "src"
    build.mkdir(parents=True)
    (build / "A.cpp.gcno").write_bytes(b"notes")
    cov = tmp_path / "cov"
    for test in ("test_a.py", "test_b.py"):
        mirror = cov / test / str(build).lstrip("/")
        mirror.mkdir(parents=True)
        (mirror / "A.cpp.gcda").write_bytes(b"counts")
    (cov / "_unknown").mkdir()   # a node started outside a test: not a test file
    seen = []

    def gcov(files):
        seen.append(files)
        assert all(os.path.exists(f[:-len(".gcda")] + ".gcno") for f in files), files
        test = files[0].split(os.sep + "cov" + os.sep)[1].split(os.sep)[0]
        return [doc(("src/A.cpp", [1] if test == "test_a.py" else [0]), cwd=M.ROOT)]

    per_test = M.collect(str(cov), gcov=gcov)
    assert per_test == {"sim/tests/test_a.py": {"src/A.cpp"}, "sim/tests/test_b.py": set()}
    assert len(seen) == 2


def test_counts_without_their_notes_are_skipped_but_none_paired_at_all_stops(tmp_path):
    build = tmp_path / "repo" / "src"
    build.mkdir(parents=True)
    (build / "Here.cpp.gcno").write_bytes(b"notes")
    mirror = tmp_path / "cov" / "test_a.py" / str(build).lstrip("/")
    mirror.mkdir(parents=True)
    (mirror / "Here.cpp.gcda").write_bytes(b"counts")
    (mirror / "Gone.cpp.gcda").write_bytes(b"counts")
    seen = []
    M.collect(str(tmp_path / "cov"), gcov=lambda files: seen.extend(files) or [])
    assert [os.path.basename(f) for f in seen] == ["Here.cpp.gcda"]   # the one without notes is skipped
    lost = tmp_path / "cov2" / "test_b.py" / "elsewhere"
    lost.mkdir(parents=True)
    (lost / "Gone.cpp.gcda").write_bytes(b"counts")
    try:
        M.collect(str(tmp_path / "cov2"), gcov=lambda files: [])
    except RuntimeError as e:
        assert "no notes file" in str(e)
    else:
        raise AssertionError("a test whose counts all lack notes must stop the map, not read as running nothing")


def test_a_node_writes_its_counts_under_its_test_files_directory(tmp_path):
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    import harness
    root = str(tmp_path / "cov")
    assert harness.coverage_prefix({}) is None   # a normal run: gcov's own place, and nothing is written without the build
    env = {"SIM_COVERAGE_DIR": root, "PYTEST_CURRENT_TEST": "sim/tests/test_lora_ota.py::test_x[a::b] (setup)"}
    assert harness.coverage_prefix(env) == os.path.join(root, "test_lora_ota.py")
    assert harness.coverage_prefix({"SIM_COVERAGE_DIR": root}) == os.path.join(root, "_unknown")
