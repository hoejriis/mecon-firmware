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


def test_defines_taken_from_the_parent_env_are_checked(tmp_path):
    # An env in the loader layout takes the Repeater's build_flags (and so its floor page) through ${env:...}: its own
    # linker script must still be held to the floor and record pages the parent defines.
    (tmp_path / "boards").mkdir()
    (tmp_path / "variants" / "x").mkdir(parents=True)
    (tmp_path / "boards" / "a.ld").write_text("MEMORY\n{\n  FLASH (rx)     : ORIGIN = 0x27000, LENGTH = 0xEA000 - 0x27000\n}\n")
    (tmp_path / "boards" / "b.ld").write_text("MEMORY\n{\n  FLASH (rx)     : ORIGIN = 0x29000, LENGTH = 0xEB000 - 0x29000\n}\n")
    (tmp_path / "platformio.ini").write_text("[base]\nbuild_flags = -D X=1\n")
    (tmp_path / "variants" / "x" / "platformio.ini").write_text(
        "[env:x_role]\nextends = base\nboard_build.ldscript = boards/a.ld\n"
        "build_flags = ${base.build_flags}\n  -D MECON_MARKER_PAGE=0xEC000\n  -D MECON_FLOOR_PAGE=0xEB000\n"
        "[env:x_role_loader]\nextends = env:x_role\nboard_build.ldscript = boards/b.ld\n"
        "build_flags = ${env:x_role.build_flags}\n  -D MECON_LOADER_RECORD_PAGE=0xEA000\n")
    checked, faults = fl.check(str(tmp_path))
    assert checked == 2
    assert len(faults) == 1 and "x_role_loader" in faults[0] and "record page" in faults[0]
