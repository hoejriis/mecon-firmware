"""The request-id cache and the signed replay protection across a broker switch (Issue #686). Both live outside the MQTT
session: the cache is the interface's, the job marks are the Deployment's. So a request run on one broker and sent again
after the session has moved is answered from the record, or refused as a replay, and never runs a second time. Two brokers,
the better one first; the session moves by failover (the better broker stops) and by the return to it (it comes back and
the hold-down passes). A reboot is out of scope.
"""
import os
import sys
import time

import pytest

sys.path.insert(0, os.path.dirname(__file__))
from sim.harness import MqttEnv, WifiEnv  # noqa: E402
from test_deployment_authority import RTC, TLS_PORT, Dev, broker, wrap  # noqa: E402,F401  (broker: a fixture)
from test_device_ops import next_job  # noqa: E402

pytestmark = pytest.mark.timescale(10)   # the 60 s hold-down and rescan take 6 s

A_IP, B_IP = "127.0.0.2", "127.0.0.3"


def two_brokers(nodes, tmp_path, name, a, b):
    """A Companion with profile 0 = broker a (priority 90) and profile 1 = broker b (priority 50), both TLS with a
    fingerprint anchor, rebooted into Wi-Fi mode and connected to a."""
    wenv = WifiEnv(str(tmp_path / (name + ".wifi")))
    wenv.set("sim")
    menv = MqttEnv(str(tmp_path / (name + ".mqtt")))
    n = nodes("companion_standalone", name, seed=19, rtc=RTC, wifi=wenv, mqtt=menv).start()
    d = Dev(n)
    device_id = d.i.request("hello")["result"]["device_id"]
    cmds = ["set wifi.profile 0 ssid sim"]
    for i, br, prio in ((0, a, 90), (1, b, 50)):
        cmds += ["set mqtt.profile %d type static" % i, "set mqtt.profile %d host %s" % (i, br.ip),
                 "set mqtt.profile %d port %d" % (i, br.port), "set mqtt.profile %d tls on" % i,
                 "set mqtt.profile %d anchor %s" % (i, br.fingerprint), "set mqtt.profile %d priority %d" % (i, prio)]
    for cmd in cmds:
        assert d.c.cli(cmd).startswith(">"), cmd
    assert d.c.cli("set connectivity.mode wifi").startswith("OK")
    assert n.wait_exit(10) == 75
    n.start()
    d.attach()
    on(d, 0)
    return d, device_id


def on(d, profile, timeout=40.0):
    """Waits until the session runs on that profile, and a moment for its subscriptions."""
    want = "> connected profile=%d" % profile
    end = time.time() + timeout
    s = ""
    while time.time() < end:
        s = d.c.cli("get mqtt.status")
        if s.startswith(want):
            time.sleep(2.0)
            return s
        time.sleep(0.2)
    raise AssertionError("never saw %r, last: %r" % (want, s))


def failover(d, a):
    a.stop()
    return on(d, 1)


def return_to(d, a):
    a.start()   # the better broker is back: taken once the session on the backup is a hold-down old
    return on(d, 0)


def name(d):
    return d.c.cli("get name")


def same(r, stored):
    """The same answer: id, status and result. The provenance signature is made per send, so it is not compared."""
    keys = ("id", "status", "error", "result")
    return r is not None and {k: r.get(k) for k in keys} == {k: stored.get(k) for k in keys}


def test_the_request_id_cache_answers_a_resend_after_a_failover_and_after_the_return(nodes, tmp_path, broker):
    a, b = broker("a", A_IP), broker("b", B_IP)
    d, dev = two_brokers(nodes, tmp_path, "bsr", a, b)

    def apply(br, rid, value):
        return br.iface_request(dev, {"v": 1, "id": rid, "op": "config.apply", "args": {"set": {"name": value}}}, timeout=10)

    first = apply(a, "r-switch-1", "BeforeFailover")
    assert first and first["status"] == "ok", first
    assert name(d) == "> BeforeFailover"
    assert d.c.cli("set name ChangedByCable").startswith("OK")   # what a second run would overwrite

    failover(d, a)
    again = apply(b, "r-switch-1", "BeforeFailover")
    assert same(again, first), "the stored answer, from the new broker: %s" % again
    assert name(d) == "> ChangedByCable", "not run a second time"

    second = apply(b, "r-switch-2", "OnTheBackup")
    assert second and second["status"] == "ok", second
    assert d.c.cli("set name ChangedAgain").startswith("OK")

    return_to(d, a)
    for rid, answer, value in (("r-switch-2", second, "OnTheBackup"), ("r-switch-1", first, "BeforeFailover")):
        again = apply(a, rid, value)
        assert same(again, answer), "%s after the return: %s" % (rid, again)
    assert name(d) == "> ChangedAgain", "neither ran again"


def test_signed_replay_protection_holds_after_a_failover_and_after_the_return(nodes, tmp_path, broker):
    a, b = broker("a", A_IP), broker("b", B_IP)
    d, dev = two_brokers(nodes, tmp_path, "bss", a, b)
    assert d.provision()["status"] == "ok"
    signed = lambda br, w: br.iface_request(dev, w, timeout=10)  # noqa: E731
    lines_run = lambda: len(d.i.request("audit.list", {"kind": "cli.run"})["result"]["lines"])  # noqa: E731

    j = next_job(d)
    w1 = wrap(d.node_key, "cli.run", {"line": "set name SignedOne"}, job=j)
    w2 = wrap(d.node_key, "cli.run", {"line": "set name SignedTwo"}, job=j + 1)
    r1 = signed(a, w1)
    assert r1 and r1["status"] == "ok" and r1["result"]["status"] == "ran", r1
    r2 = signed(a, w2)
    assert r2 and r2["status"] == "ok" and r2["result"]["status"] == "ran", r2
    assert name(d) == "> SignedTwo"
    ran = lines_run()

    def replays_refused(br):
        # The older request, sent again as the same bytes: below the mark, so refused as a replay, with the mark.
        r = signed(br, w1)
        assert r and r["status"] == "refused" and r["error"] == "replay" and r["result"]["mark"] == j + 1, r
        # The newest, sent again: at the mark, so answered from the record, not run.
        r = signed(br, w2)
        assert same(r, r2), "the stored answer: %s" % r
        assert name(d) == "> SignedTwo", "SignedOne was not run again"
        assert lines_run() == ran, "no line reached the handler again"

    failover(d, a)
    replays_refused(b)
    return_to(d, a)
    replays_refused(a)
    # The protection is the marks, not a refusal of everything: a new job still runs on the broker it returned to.
    r3 = signed(a, wrap(d.node_key, "cli.run", {"line": "set name SignedThree"}, job=j + 2))
    assert r3 and r3["status"] == "ok" and r3["result"]["status"] == "ran", r3
    assert name(d) == "> SignedThree"
