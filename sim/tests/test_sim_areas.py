"""ci/sim_areas.py: the source areas of the simulator plan (Issue #44). Every firmware source is placed (in an area, in
SHARED, or in the set the simulator never builds), every test file the map names exists, and a one-area change plans a
list of files while a shared or unplaced source plans every test."""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import sim_areas  # noqa: E402
import sim_plan  # noqa: E402


def tracked(*tops):
    out = subprocess.run(["git", "ls-files", *tops], cwd=ROOT, capture_output=True, text=True, check=True).stdout
    return [f for f in out.split("\n") if f]


def real_tests():
    d = os.path.join(ROOT, "sim", "tests")
    return {"sim/tests/" + f: open(os.path.join(d, f), encoding="utf-8").read()
            for f in sorted(os.listdir(d)) if f.startswith("test_") and f.endswith(".py")}


def plan(changed):
    p = sim_plan.plan(changed, real_tests(), "")
    return sim_plan.capped(p, json.load(open(os.path.join(ROOT, "sim", "shard_times.json"), encoding="utf-8")))


def test_every_firmware_file_is_placed():
    unplaced = [f for f in tracked("src", "examples", "variants") if sim_areas.place(f)[0] is None]
    assert not unplaced, ("not in an area, in SHARED or in NOT_BUILT of ci/sim_areas.py (place it; when unsure, SHARED): "
                          + ", ".join(unplaced))


def test_every_file_has_one_answer():
    # the longest matching path decides; two lists naming the same file with a path of the same length is a conflict
    lists = [("shared", sim_areas.SHARED), ("not_built", sim_areas.NOT_BUILT)] + \
            [("areas", d["paths"]) for d in sim_areas.AREAS.values()]
    for f in tracked("src", "examples", "variants"):
        hits = [(len(e), kind) for kind, entries in lists for e in entries
                if f == e or (e.endswith("/") and f.startswith(e))]
        top = max(n for n, _ in hits)
        assert len({k for n, k in hits if n == top}) == 1, f


def test_every_path_in_the_map_names_a_tracked_file():
    files = tracked("src", "examples", "variants")
    entries = list(sim_areas.SHARED) + list(sim_areas.NOT_BUILT) + [p for d in sim_areas.AREAS.values() for p in d["paths"]]
    stale = [e for e in entries if not any(f == e or (e.endswith("/") and f.startswith(e)) for f in files)]
    assert not stale, "in ci/sim_areas.py but no tracked file: " + ", ".join(stale)


def test_every_test_file_the_map_names_exists():
    named = {t for d in sim_areas.AREAS.values() for t in d["tests"]}
    named |= set(sim_areas.SOURCE_SCANNERS) | set(sim_areas.INI_TESTS) | {t for v in sim_areas.DOCS.values() for t in v}
    missing = sorted(t for t in named if not os.path.isfile(os.path.join(ROOT, t)))
    assert not missing, missing
    for name, d in sim_areas.AREAS.items():
        assert d["tests"], name + " covers no test"


def test_a_one_area_change_plans_files_not_full():
    # the change of PR 104: the MQTT network class, its document and the size budget
    p = plan(["src/helpers/mqtt/MqttNetEsp32.cpp", "docs/MQTT.md", "ci/size-budget.txt"])
    assert not isinstance(p, str), p
    assert set(sim_areas.tests("companion_mqtt mqtt_ws mqtt_nonblocking mqtt_interleave server_mqtt")) <= set(p)
    assert len(p) < len(real_tests()) / 4, len(p)


def test_the_narrow_areas_plan_a_fraction_of_the_suite():
    # an area that shares tests with a hub (the LoRa suite alone is longer than one shard's time cap) plans full by that
    # cap; these are the areas whose tests are their own, so a test added to one that pulls in a hub fails here
    for name in ("mqtt", "wifi", "battery", "diagnostics", "cli", "ble", "ui", "roles", "messages", "reset"):
        first = next(p for p in sim_areas.AREAS[name]["paths"])
        f = first if not first.endswith("/") else next(t for t in tracked("src", "examples") if t.startswith(first))
        p = plan([f])
        assert not isinstance(p, str), name
        assert len(p) < len(real_tests()) / 3, (name, len(p))


def test_a_shared_file_plans_everything():
    for f in ["src/Mesh.cpp", "src/helpers/BaseChatMesh.cpp", "src/helpers/iface/IfaceDispatch.cpp",
              "examples/companion_radio/MyMesh.cpp", "variants/sim/sim_radio.cpp", "variants/sim/platformio.ini"]:
        assert sim_areas.place(f)[0] == "shared", f
        assert plan([f, "src/helpers/mqtt/MqttCore.cpp"]) == "full", f


def test_an_unplaced_file_plans_everything():
    for f in ["src/helpers/NewHelper.h", "src/helpers/mqtt/NewClient.cpp", "examples/new_role/main.cpp", "variants/sim/new.cpp"]:
        assert f not in tracked("src", "examples", "variants")
    # a path under no listed prefix; one under a listed directory is placed with it, so it is not unplaced
    for f in ["src/helpers/NewHelper.h", "examples/new_role/main.cpp", "src/newdir/x.cpp"]:
        assert sim_areas.place(f) == (None, []), f
        assert plan([f, "src/helpers/mqtt/MqttCore.cpp"]) == "full", f


def test_a_variant_the_simulator_never_builds_adds_no_tests():
    for f in ["variants/heltec_v3/target.cpp", "variants/rak4631/variant.h", "variants/heltec_v3/pins_arduino.h"]:
        assert sim_areas.place(f)[0] == "not_built", f
    assert plan(["variants/heltec_v3/target.cpp", "variants/rak4631/variant.h"]) == "none"
    # its platformio.ini is read by the board plan and by the bench-offset check
    assert plan(["variants/heltec_v3/platformio.ini"]) == sorted(sim_areas.INI_TESTS)


def test_a_hardware_class_the_simulator_never_builds_runs_only_the_source_scan():
    assert sim_areas.place("src/helpers/radiolib/CustomSX1262.h")[0] == "not_built"
    assert plan(["src/helpers/radiolib/CustomSX1262.h"]) == sorted(sim_areas.SOURCE_SCANNERS)


def test_a_generic_file_name_matches_by_its_whole_path():
    tests = {"sim/tests/test_x.py": "a stray main.cpp mention", "sim/tests/test_y.py": "examples/kiss_modem/main.cpp"}
    assert sim_areas.place("examples/kiss_modem/main.cpp")[0] == "areas"
    got = sim_plan.plan(["examples/kiss_modem/main.cpp"], tests, "")
    assert "sim/tests/test_y.py" in got and "sim/tests/test_x.py" not in got


def test_a_file_in_two_areas_runs_both():
    # equal-length paths from two areas add together
    saved = sim_areas.AREAS
    try:
        sim_areas.AREAS = {"a": {"paths": ("src/helpers/Both.h",), "tests": ("sim/tests/test_a.py",)},
                           "b": {"paths": ("src/helpers/Both.h",), "tests": ("sim/tests/test_b.py",)}}
        assert sim_areas.place("src/helpers/Both.h") == ("areas", ["a", "b"])
        assert sim_plan.plan(["src/helpers/Both.h"], {}, "") == ["sim/tests/test_a.py", "sim/tests/test_b.py",
                                                                  *sim_areas.SOURCE_SCANNERS]
    finally:
        sim_areas.AREAS = saved


def test_the_documents_the_tests_read():
    assert plan(["docs/contract/OPERATIONS.md"]) == "full"
    assert plan(["docs/contract/schema/x.result.json"]) == "full"
    assert plan(["docs/ui/main.txt"]) == ["sim/tests/test_ui_captures.py"]
    assert plan(["docs/UI.md"]) == ["sim/tests/test_ui_captures.py"]
    assert plan(["docs/CLI_REFERENCE.md"]) == ["sim/tests/test_cli_reference_sync.py"]
    # any other document is read by no test: a test that only mentions it in a docstring does not run
    assert plan(["docs/MQTT.md", "docs/WIFI.md", "docs/_stylesheets/extra.css"]) == "none"


def test_no_test_reads_a_document_this_map_does_not_know():
    # the premise of the line above: every test and tool that builds a path into docs/ reads one of these
    known = ("contract", "ui", "UI.md", "CLI_REFERENCE.md")
    import re
    pat = re.compile(r"""["']docs["']\s*,\s*["']([^"']+)["']""")
    for rel, text in list(real_tests().items()) + [(f, open(os.path.join(ROOT, f), encoding="utf-8").read())
                                                    for f in tracked("tools", "sim", "ci") if f.endswith(".py")
                                                    and not f.startswith("sim/tests/")]:
        for m in pat.finditer(text):
            assert m.group(1) in known, "%s reads docs/%s: map it in ci/sim_areas.py DOCS" % (rel, m.group(1))
