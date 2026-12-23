"""ci/drift_envs.py: the nightly's drift set, one env per platform family (Issue #102)."""
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import drift_envs as de  # noqa: E402

A = "https://example.invalid/platform-a.zip"
B = "platformio/espressif32@6.11.0"
C = "nordicnrf52"


def config(**envs):
    return [["platformio", [["default_envs", ""]]]] + [["env:" + e, [["board", "b"], ["platform", p]]] for e, p in envs.items()]


def test_one_env_per_platform_the_first_in_order():
    cfg = config(a1=A, a2=A, b1=B, c1=C, b2=B)
    assert de.drift_envs(cfg, ["a1", "a2", "b1", "b2", "c1"]) == ["a1", "b1", "c1"]


def test_the_choice_follows_the_order_given_not_the_config_order():
    cfg = config(z=A, a=A)
    assert de.drift_envs(cfg, ["a", "z"]) == ["a"]


def test_an_env_with_no_platform_is_one_family_of_its_own():
    cfg = [["env:p", [["board", "b"]]], ["env:q", [["board", "b"]]], ["env:r", [["platform", A]]]]
    assert de.drift_envs(cfg, ["p", "q", "r"]) == ["p", "r"]


def test_no_envs_no_set():
    assert de.drift_envs(config(a=A), []) == []


def test_whitespace_around_a_platform_does_not_split_a_family():
    cfg = config(a=A, b=A + " ")
    assert de.drift_envs(cfg, ["a", "b"]) == ["a"]
