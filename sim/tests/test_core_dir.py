"""ci/core_dir.py: the nightly's PlatformIO core directory per env (Issue #91)."""
import json
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import core_dir as cd  # noqa: E402

PIOARDUINO = "https://github.com/pioarduino/platform-espressif32/releases/download/53.03.13-1/platform-espressif32.zip"
STOCK = "platformio/espressif32@6.11.0"
HOME = "/home/x"


def config(**envs):
    return [["platformio", [["default_envs", ""]]]] + [["env:" + e, [["board", "b"], ["platform", p]]] for e, p in envs.items()]


def test_a_stock_esp32_env_gets_its_own_directory():
    assert cd.core_dir("Ebyte_EoRa-S3_Repeater", STOCK, HOME) == HOME + "/.platformio-esp32-stock"
    assert cd.core_dir("x", "espressif32@6.10.0", HOME) == HOME + "/.platformio-esp32-stock"
    assert cd.core_dir("x", "espressif32", HOME) == HOME + "/.platformio-esp32-stock"
    assert cd.core_dir("x", "platformio/espressif32", HOME) == HOME + "/.platformio-esp32-stock"
    # another platform whose name only begins the same
    assert cd.core_dir("x", "platformio/espressif32-foo", HOME) == ""


def test_the_hybrid_envs_keep_the_default_directory():
    for env in ("Heltec_v3_repeater", "Heltec_WSL3_sensor", "Heltec_v3_terminal_chat"):
        assert cd.core_dir(env, PIOARDUINO, HOME) == ""


def test_the_v4_envs_keep_their_directory_unless_on_the_stock_platform():
    assert cd.core_dir("heltec_v4_tft_repeater", PIOARDUINO, HOME) == HOME + "/.platformio-v4"
    assert cd.core_dir("heltec_v4_repeater", PIOARDUINO, HOME) == HOME + "/.platformio-v4"
    assert cd.core_dir("heltec_v4_x", STOCK, HOME) == HOME + "/.platformio-esp32-stock"


def test_the_c6_envs_keep_the_stock_idf_directory():
    assert cd.core_dir("Xiao_C6_repeater", PIOARDUINO, HOME) == HOME + "/.platformio-stock"
    assert cd.core_dir("waveshare_esp32c6_room", STOCK, HOME) == HOME + "/.platformio-stock"


def test_other_platforms_use_the_default_directory():
    for p in ("nordicnrf52", "ststm32@19.7.1", "native", ""):
        assert cd.core_dir("t1000e_repeater", p, HOME) == ""


def test_platform_of_reads_the_resolved_value():
    c = config(a=STOCK, b=PIOARDUINO)
    assert cd.platform_of(c, "a") == STOCK
    assert cd.platform_of(c, "b") == PIOARDUINO
    assert cd.platform_of(c, "missing") == ""
    assert cd.platform_of([["env:n", [["board", "b"]]]], "n") == ""


def test_main_prints_the_directory(tmp_path, capsys, monkeypatch):
    monkeypatch.setenv("HOME", HOME)
    f = tmp_path / "c.json"
    f.write_text(json.dumps(config(Ebyte_EoRa_S3=STOCK, Heltec_v3_repeater=PIOARDUINO)))
    assert cd.main(["x", str(f), "Ebyte_EoRa_S3"]) == 0
    assert capsys.readouterr().out.strip() == HOME + "/.platformio-esp32-stock"
    assert cd.main(["x", str(f), "Heltec_v3_repeater"]) == 0
    assert capsys.readouterr().out == "\n"
    assert cd.main(["x"]) == 2


def test_the_nightly_loop_uses_it_and_reprints_failures():
    wf = open(os.path.join(ROOT, ".github", "workflows", "all-boards.yml")).read()
    assert "python3 ci/core_dir.py pio-config.json \"$env\"" in wf
    assert "pio project config --json-output > pio-config.json" in wf
    # the old name-only routing sent every non-C6, non-V4 env, stock or hybrid, to one directory
    assert "*) unset PLATFORMIO_CORE_DIR ;; esac" not in wf
    assert "set -o pipefail" in wf and "| tee env.log; then" in wf
    assert "tail -n 40 env.log" in wf and "cat fail-tails.txt" in wf
