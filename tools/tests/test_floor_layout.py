"""ci/floor_layout.py: every nRF52 build with a floor page ends its image below it, and a build in the apply loader's
layout ends its image below the loader's record page, which lies below the floor page."""
import importlib.util
import os

HERE = os.path.dirname(__file__)
ROOT = os.path.join(HERE, "..", "..")
spec = importlib.util.spec_from_file_location("floor_layout", os.path.join(ROOT, "ci", "floor_layout.py"))
fl = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fl)


def test_the_check_finds_each_fault_it_must():
    assert fl.self_test() == 0


def test_the_tree_has_no_fault_and_checks_the_loader_layout():
    checked, faults = fl.check(ROOT)
    assert faults == []
    assert checked >= 1
    cp = fl.load(ROOT)
    flags = fl.expand(cp, cp.get("env:WioTrackerL1_repeater_loader", "build_flags"))
    assert fl.define(flags, "MECON_LOADER_RECORD_PAGE") == 0xEA000
    assert fl.define(flags, "MECON_FLOOR_PAGE") == 0xEB000, "the floor page, through the parent env's build_flags"
