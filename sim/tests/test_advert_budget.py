"""A node's own timed adverts leave room in the duty window (helpers/AdvertBudget.h).

A Repeater on a fresh install adverts locally every 2 minutes. On SF10/125 in a 1 % band each advert costs over a second of
airtime, so at that rate its own adverts alone would fill the hour, and nothing it carries or answers would get out on time.
The interval is stretched until the adverts take at most a quarter of the limit; on a faster preset it is left as set.

The instrument is the ether broker, which stamps every transmission (lock-step virtual time, docs/SIMULATION.md).
`tempradio` is used to change the preset because it saves nothing: `set radio` saves the prefs, and a save turns a 2-minute
interval off (CommonCLI::savePrefs), which would hide the case.
"""
import re

import pytest

from sim.harness import CliClient

RTC = 1760000000
TAIL = re.compile(r", adverts (\d+) ms, local (?:every (\d+) s|off)$")
LIMIT_1PCT_MS = 36000
CHANGE_US = 5e6   # broker time at which the slow preset is asked for


def own_adverts(ether, name, since_us):
    return [t for t in ether.tx_of(name) if t.start_us >= since_us]


def tail(cli):
    r = cli.command("get dutycycle")
    m = TAIL.search(r)
    assert m, r
    return int(m.group(1)), (int(m.group(2)) if m.group(2) else None), r


@pytest.mark.lockstep(quantum_us=10000)
def test_a_slow_preset_stretches_the_two_minute_advert_and_keeps_duty_headroom(ether, nodes):
    e = ether
    # The preset must change before the boot advert (17 s): the hour is seeded as used at boot, in full for the band the node
    # then has, and once the 10 % band's seed stands, the 1 % band sends nothing for longer than this test lasts. So broker
    # time is held at 5 s until the command is in, however late a busy host sends it.
    e.hold_at(CHANGE_US, wait=False)
    rep = nodes("repeater", "rp", ether_path=e.path, seed=3, rtc=RTC).start()
    cli = CliClient(rep)
    try:
        assert e.hold_at(CHANGE_US), "the node did not reach %.0f s" % (CHANGE_US / 1e6)
        # SF10/125 at 868.1 MHz: the 1 % band, 36 s an hour. Live, nothing saved.
        cli.sock.sendall(b"tempradio 868.1,125,10,5,120\r")
    finally:
        e.release()
    assert "OK" in cli.command_all("get advert.interval"), "tempradio was refused"
    assert cli.command("get advert.interval") == "> 2", "a fresh install adverts every 2 minutes"
    start = CHANGE_US + 3e6   # the change is due 2 s after the command

    # 20 minutes: at 2 minutes that would be 10 adverts; the stretched schedule allows a few.
    assert e.wait_until_us(start + 20 * 60e6, timeout=600)
    sent = own_adverts(e, "rp", start)
    air_ms, every_s, r = tail(cli)
    assert sent, "the advert is stretched, not stopped"
    each_ms = max(t.toa_us for t in sent) / 1000.0
    assert each_ms > 900, "an advert on SF10/125 costs about a second: %.0f ms" % each_ms
    assert every_s is not None and every_s * 1000 >= each_ms * 3600 * 100 / (LIMIT_1PCT_MS * 25) - 1, r
    assert every_s > 120, "stretched beyond the configured 2 minutes: %s" % r
    assert len(sent) <= 20 * 60 / every_s + 2, "the channel saw %d adverts in 20 min at one per %d s" % (len(sent), every_s)
    assert air_ms > 0, r
    # Their share of any hour on the channel stays within a quarter of the limit, plus the one sent at the start.
    own_ms = sum(t.toa_us for t in sent) / 1000.0
    assert own_ms <= LIMIT_1PCT_MS * 0.25 + each_ms, "own adverts took %.0f ms of 20 minutes" % own_ms
    # The node's own count agrees with the channel: its adverts' airtime is within the quarter share too. (The window's
    # `used` is not a check here: it starts seeded full at boot and is still ageing out 20 minutes in.)
    assert air_ms <= LIMIT_1PCT_MS * 0.25 + each_ms, r
    cli.close()


@pytest.mark.lockstep(quantum_us=10000)
def test_a_fast_preset_keeps_the_configured_interval(ether, nodes):
    e = ether
    rep = nodes("repeater", "rq", ether_path=e.path, seed=4, rtc=RTC).start()
    cli = CliClient(rep)
    assert cli.command("get advert.interval") == "> 2"
    start = e.now_us()
    # The build's preset (869.618 MHz, 62.5 kHz, SF8): a 10 % band, where a 2-minute advert is a small share.
    assert e.wait_until_us(start + 11 * 60e6, timeout=600)
    sent = own_adverts(e, "rq", start)
    _, every_s, r = tail(cli)
    assert every_s == 120, r
    assert len(sent) >= 4, "about one every 2 minutes: %d in 11 minutes" % len(sent)
    cli.close()


@pytest.mark.lockstep(quantum_us=10000)
def test_an_advert_turned_off_reports_off(ether, nodes):
    rep = nodes("repeater", "ro", ether_path=ether.path, seed=5, rtc=RTC).start()
    cli = CliClient(rep)
    assert cli.command("set advert.interval 0").startswith("OK")
    air_ms, every_s, r = tail(cli)
    assert every_s is None and r.endswith("local off"), r
    cli.close()
