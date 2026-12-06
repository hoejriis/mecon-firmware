"""The bench radio guard (tools/bench/radio_guard.py): a device's float read-back of a public preset is refused."""
import os
import re
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "bench"))
import radio_guard as g  # noqa: E402


def test_the_float_read_back_of_the_eu_narrow_preset_is_refused():
    # what a board on the EU/UK narrow preset answers to `get radio`: a text match on "869.618" misses it
    with pytest.raises(g.RadioGuardError):
        g.require_private("869.6179809,62.5,8,5")
    with pytest.raises(g.RadioGuardError):
        g.require_private("869.618,62.5,8,8")


@pytest.mark.parametrize("value", ["869.525,250,11,5", "869.5249939,250,10,5", "910.525,62.5,7,5", "915.8,250,10,5",
                                   "917.375,250,11,5", "869.65,62.5,8,5", "869.47,125,9,5"])
def test_every_public_preset_and_its_neighbourhood_is_refused(value):
    with pytest.raises(g.RadioGuardError):
        g.require_private(value)


def test_the_companion_self_info_frequency_in_khz_is_refused():
    with pytest.raises(g.RadioGuardError):
        g.require_private_khz(869618)
    with pytest.raises(g.RadioGuardError):
        g.require_private_khz(869617)


@pytest.mark.parametrize("value", ["868.3,125,10,5", "868.2999877,125,10,5", "433.175,125,9,5", "869.2,125,9,5"])
def test_a_private_band_passes(value):
    g.require_private(value)


def test_the_test_radio_is_private():
    g.require_private(g.TEST_RADIO)


@pytest.mark.parametrize("value", ["", "869.618", "not,a,radio,x", None])
def test_an_unreadable_setting_is_refused(value):
    with pytest.raises(g.RadioGuardError):
        g.require_private(value)


def test_same_radio_takes_the_float_read_back():
    assert g.same_radio("868.2999877,125,10,5", "868.3,125,10,5")
    assert g.same_radio("869.6179809,62.5,8,5", "869.618,62.5,8,5")
    assert not g.same_radio("868.3,125,10,5", "868.3,125,9,5")
    assert not g.same_radio("868.3,125,10,5", "868.4,125,10,5")
    assert not g.same_radio("868.3,125,10,5", "")


def test_a_companion_self_info_with_no_radio_or_on_a_preset_is_refused():
    for info in [None, {}, {"pub_key": b"x"}, {"freq_khz": None}, {"freq_khz": 869618}]:
        with pytest.raises(g.RadioGuardError):
            g.require_private_self_info(info)
    g.require_private_self_info({"freq_khz": 868300})


# Library modules that only encode frames or packets: they send nothing by themselves, and the scripts that use them guard.
LIBRARIES = {"meshcore_grp.py", "meshcore_companion.py", "radio_guard.py"}
TRANSMITS = re.compile(r"CMD_SEND_|report\.now|rf\.send|packet\.transmit|message\.send\",\s*\{\s*\"to|check_dm_ack|check_ping")


def test_every_bench_script_that_transmits_calls_the_guard():
    tools = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
    scripts = [os.path.join(tools, f) for f in os.listdir(tools) if f.endswith(".py")]
    scripts += [os.path.join(tools, "bench", f) for f in os.listdir(os.path.join(tools, "bench")) if f.endswith(".py")]
    transmitting = [p for p in scripts if os.path.basename(p) not in LIBRARIES and TRANSMITS.search(open(p).read())]
    assert len(transmitting) >= 3, transmitting   # the report.now check, the scoped flood, the Companion checks
    unguarded = [os.path.basename(p) for p in transmitting if "radio_guard.require_private" not in open(p).read()]
    assert not unguarded, "these bench scripts transmit with no radio guard: %s" % unguarded
