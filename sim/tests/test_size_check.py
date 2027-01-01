"""ci/size_check.py: the size budget step and its nRF52 flash headroom floor (target-boards workflow, Size budget)."""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "ci"))
import size_check as sc  # noqa: E402

PART = 708608
NRF = "Nordic nRF52"
ESP = "Espressif 32"


def mem(env, flash, platform, part=PART, ram=1000):
    return {"env": env, "flash": [flash, part], "ram": [ram, 100000], "platform": platform}


def run(budget_flash, d, full=False):
    env = d["env"]
    return sc.check({env: (budget_flash, 2000)}, {env: d}, full)


def test_within_row_and_floor_is_clean():
    assert run(701440, mem("w", 690000, NRF)) == ([], [])


def test_growth_within_the_family_margin_passes_and_a_byte_more_fails():
    for platform, room in ((ESP, 8192), (NRF, 6144)):
        assert run(600000, mem("w", 600000 + room, platform)) == ([], []), platform
        bad, _ = run(600000, mem("w", 600001 + room, platform))
        assert len(bad) == 1, platform
        # the build, its growth, its margin and what is left of the part
        for part in ("w: flash", "%s B over its row of 600,000 B" % format(room + 1, ","), "margin is %s B" % format(room, ","),
                     "%s B of the 708,608 B flash part is free" % format(PART - 600001 - room, ",")):
            assert part in bad[0], (part, bad[0])


def test_static_ram_has_a_margin_of_its_own():
    assert run(600000, mem("w", 600000, ESP, ram=2000 + 1024)) == ([], [])
    bad, _ = run(600000, mem("w", 600000, ESP, ram=2001 + 1024))
    assert len(bad) == 1 and "ram 3,025 B is 1,025 B over its row" in bad[0] and "RAM is free" in bad[0]


def test_under_4k_headroom_fails_even_under_its_row():
    bad, _ = run(PART, mem("w", PART - 4095, NRF))
    assert len(bad) == 1 and "4,095 B" in bad[0] and "floor" in bad[0]


def test_exactly_4k_headroom_is_a_warning_not_a_failure():
    bad, warn = run(PART, mem("w", PART - 4096, NRF))
    assert bad == [] and len(warn) == 1 and "4,096 B" in warn[0]


def test_between_4k_and_8k_warns_and_passes():
    bad, warn = run(PART, mem("w", PART - 7000, NRF))
    assert bad == [] and len(warn) == 1 and "7,000 B" in warn[0]


def test_8k_headroom_is_silent():
    assert run(PART, mem("w", PART - 8192, NRF)) == ([], [])


def test_esp32_gets_no_floor():
    # 1 KB free of its part: an ESP32 env is held to its row only
    assert run(PART, mem("h", PART - 1024, ESP)) == ([], [])


def test_nrf52_without_part_size_fails():
    d = mem("w", 600000, NRF)
    d["flash"] = [600000, None]
    bad, _ = run(PART, d)
    assert len(bad) == 1 and "part size not reported" in bad[0]


def test_unrecorded_platform_fails_rather_than_skipping_the_floor():
    bad, _ = run(PART, mem("w", PART - 100, None))
    assert len(bad) == 1 and "platform not recorded" in bad[0]


def test_unbudgeted_env_and_missing_flash_fail():
    assert sc.check({}, {"x": mem("x", 1, NRF)})[0] == ["x: no budget in ci/size-budget.txt"]
    d = mem("w", 1, NRF)
    d["flash"] = None
    assert any("flash not reported" in b for b in run(PART, d)[0])


def test_full_run_requires_every_budgeted_env():
    bad, _ = sc.check({"a": (1, 1), "b": (1, 1)}, {"a": {"env": "a", "flash": [1, 9], "ram": [1, 9], "platform": ESP}}, True)
    assert bad == ["b: in ci/size-budget.txt but not built by this workflow"]
    assert sc.check({"a": (1, 1), "b": (1, 1)}, {"a": {"env": "a", "flash": [1, 9], "ram": [1, 9], "platform": ESP}}, False)[0] == []


def test_read_budget_skips_comments(tmp_path):
    assert sc.read_budget("# c\n\nenv_a 10 20  # note\n") == {"env_a": (10, 20)}


def test_main_exit_codes_and_warning_line(tmp_path, capsys):
    b = tmp_path / "budget.txt"
    b.write_text("w %d 2000\n" % PART)
    d = tmp_path / "now" / "w"
    d.mkdir(parents=True)
    (d / "memory.json").write_text(json.dumps(mem("w", PART - 7000, NRF)))
    assert sc.main(["x", str(b), str(tmp_path / "now"), "false"]) == 0
    assert "WARNING: w:" in capsys.readouterr().out
    (d / "memory.json").write_text(json.dumps(mem("w", PART - 100, NRF)))
    assert sc.main(["x", str(b), str(tmp_path / "now"), "false"]) == 1


def test_real_budget_file_parses():
    with open(os.path.join(ROOT, "ci", "size-budget.txt")) as f:
        assert "WioTrackerL1_companion_radio_ble" in sc.read_budget(f.read())
