"""A Companion against a Repeater as the phone app uses it, through the code the bench checks run (Issue #213).

The simulated Companion's serial link is driven by tools/bench/meshcore_companion.py and the `repeater` check of
tools/bench/companion_checks.py: login, status and `ver` over a DM, and a login with a wrong password.
"""
import pytest

from sim import harness
import test_postures_admin as pa

import companion_checks as cc         # tools/bench, on the path through sim/harness.py
import meshcore_companion as mc

PW = pa.PW


def _setup(ether, nodes):
    rep, cli, client, pub = pa._setup(ether, nodes, "repeater")
    cli.command("password " + PW)
    return cli, mc.Companion(client._send, client._read_frame), pub


@pytest.mark.lockstep()
def test_login_status_and_ver_over_a_dm(ether, nodes):
    cli, c, pub = _setup(ether, nodes)
    r = c.login(pub, PW, timeout=60)
    assert r and r["ok"] and r["is_admin"] and r["prefix"] == pub[:6], r
    assert r["permissions"] & 3 == 3, r                      # PERM_ACL_ADMIN
    assert abs(r["server_time"] - pa.RTC) < 3600, r
    s = c.status(pub, timeout=60)
    assert s and s["prefix"] == pub[:6], s
    assert s["packets_recv"] >= 1 and s["packets_sent"] >= 1 and 0 < s["up_time_s"] < 3600, s
    assert s["recv_errors"] == 0 and s["last_rssi"] < 0, s
    reply = c.run_cli(pub, "ver", timeout=60)
    assert reply == cli.command("ver").lstrip("> ").strip(), reply


@pytest.mark.lockstep()
def test_the_repeater_check_passes(ether, nodes):
    cli, c, pub = _setup(ether, nodes)
    ok, ev = cc.check_repeater(c, "srv", PW, timeout=60, cli_timeout=60)
    assert ok, ev
    assert [ln.split(":")[0] for ln in ev] == ["PASS contact", "PASS login", "PASS status", "PASS ver"], ev
    assert not any(PW in ln for ln in ev), ev


@pytest.mark.lockstep()
def test_a_wrong_password_fails_the_login(ether, nodes):
    cli, c, pub = _setup(ether, nodes)
    ok, ev = cc.check_repeater(c, pub[:6].hex(), "not-the-pw", timeout=20)
    assert not ok and ev[1].startswith("FAIL login: no answer"), ev
    assert not any("not-the-pw" in ln for ln in ev), ev
    # the request did reach the Repeater, and it is the password it refused
    assert ether.wait_until_us(ether.now_us() + 10e6, timeout=60), "virtual time stalled"
    assert any("login-fail remote-admin bad-password" in ln for ln in pa._audit(cli)), pa._audit(cli)
    assert c.wait_push((mc.PUSH_LOGIN_SUCCESS, mc.PUSH_LOGIN_FAIL), timeout=0.5) is None
