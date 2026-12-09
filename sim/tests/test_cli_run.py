"""cli.run (OPERATIONS.md, "A console line, signed"): one console line, run as a Deployment member over every transport that
carries signed requests. The Companion over its USB frames and over a verified broker, the Repeater over its console and over
a verified broker, the Room server over its console. Only a signed request runs a line; the line is decided by the CLI table
for the signed principal; the secret class, reboots and multi-line modes are refused; the record masks every secret."""
import json
import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_schema  # noqa: E402
from test_deployment_authority import Dev, RTC, broker, provision_args, with_secret, wrap  # noqa: E402,F401  (broker: a fixture)
from test_deployment_authority_server import Srv  # noqa: E402
from test_companion_mqtt import brokers, _tools  # noqa: E402,F401  (fixtures)

AUD_REFUSED = "refused"


def companion(nodes, name, seed):
    return Dev(nodes("companion_standalone", name, seed=seed, rtc=RTC).start())


def server(nodes, kind, name, seed):
    return Srv(nodes(kind, name, seed=seed, rtc=RTC).start())


def run(d, line, job, send=None):
    """A signed cli.run of one line; its result envelope."""
    w = wrap(d.node_key, "cli.run", {"line": line}, job=job)
    return (send or d.send)(w)


def ran(d, line, job, send=None):
    r = run(d, line, job, send)
    assert r["status"] == "ok" and r["result"]["status"] == "ran", (line, r)
    assert not mecon_schema.check(r["result"], mecon_schema.load("cli.run.result.json")), r["result"]
    return r["result"]


def lines(d):
    r = d.i.request("audit.list", {"kind": "cli.run"})
    assert r["status"] == "ok", r
    assert not mecon_schema.check(r["result"], mecon_schema.load("audit.list.result.json")), r["result"]
    return r["result"]["lines"]


def ring(d):
    return d.i.request("audit.list")["result"]["entries"]


def capabilities(d):
    caps, cursor = [], None
    for _ in range(10):
        r = d.i.request("hello", {"cursor": cursor} if cursor is not None else None)["result"]
        caps += r["capabilities"]
        cursor = r.get("next")
        if cursor is None:
            return caps
    raise AssertionError("hello never ended")


# ------------------------------------------------------------------ a setting, and read back

def test_a_signed_line_sets_a_setting_on_a_companion_and_get_reads_it_back(nodes):
    d = companion(nodes, "crc", 71)
    assert "cli.run" in capabilities(d)
    assert d.provision()["status"] == "ok"
    res = ran(d, "set name ViaCliRun", 1)
    assert res["class"] == "write" and res["truncated"] is False, res
    assert ran(d, "get name", 2) == {"class": "read", "status": "ran", "reply": "> ViaCliRun", "truncated": False}
    assert d.name() == "> ViaCliRun", "the console sees the same setting"
    # the duty factor, which has no single operation of its own on every role
    assert ran(d, "set af 9", 3)["reply"].startswith("OK"), "set af"
    assert ran(d, "get af", 4)["reply"] == d.c.cli("get af") == "> 9.0", d.c.cli("get af")
    # an unknown line is said to be one, and changes nothing
    r = run(d, "frobnicate now", 5)
    assert r["status"] == "ok" and r["result"]["status"] == "unknown-command", r


@pytest.mark.parametrize("kind", ["repeater", "room_server"])
def test_a_signed_line_sets_a_setting_on_a_server_console_and_get_reads_it_back(nodes, kind):
    s = server(nodes, kind, "src", 72)
    assert "cli.run" in capabilities(s)
    assert s.provision()["status"] == "ok"
    assert ran(s, "set name SrvCliRun", 1)["class"] == "write"
    assert ran(s, "get name", 2)["reply"] == "> SrvCliRun"
    assert s.name() == "> SrvCliRun"
    assert ran(s, "set af 9", 3)["reply"].startswith("OK")
    assert ran(s, "get af", 4)["reply"] == s.cli.command("get af") == "> 9.0", s.cli.command("get af")
    # what a cable may do unsigned on an enrolled device it may not: the line went through the signed path only
    assert s.cli.command("set name Cable").startswith("ERR: this device belongs to a Deployment")


# ------------------------------------------------------------------ who may

def test_an_unsigned_caller_is_refused_standalone_and_enrolled(nodes):
    d = companion(nodes, "cru", 73)
    r = d.i.request("cli.run", {"line": "set name Unsigned"})
    assert r["status"] == "refused" and r["error"] == "signature-required", r
    assert d.name() != "> Unsigned"
    assert d.provision()["status"] == "ok"
    r = d.i.request("cli.run", {"line": "set name Unsigned"})
    assert r["status"] == "refused" and r["error"] == "unauthenticated", r
    assert d.name() != "> Unsigned"
    s = server(nodes, "repeater", "sru", 74)
    r = s.i.request("cli.run", {"line": "set name Unsigned"})
    assert r["status"] == "refused" and r["error"] == "signature-required", r
    assert s.name() != "> Unsigned"


def test_the_secret_class_destructive_lines_and_reboots_are_refused(nodes):
    d = companion(nodes, "crs", 75)
    assert d.provision()["status"] == "ok"
    before = len([e for e in ring(d) if e["event"] == AUD_REFUSED])
    r = run(d, "get prv.key", 1)
    assert r["status"] == "refused" and r["error"] == "secret-class", r
    assert "result" not in r
    r = run(d, "set prv.key " + "ab" * 64, 2)
    assert r["status"] == "refused" and r["error"] == "secret-class", r
    assert len([e for e in ring(d) if e["event"] == AUD_REFUSED]) > before, "the refusal is audited"
    r = run(d, "poweroff", 3)   # the destructive class: the table refuses it to a signature
    assert r["status"] == "refused" and r["error"] == "not-permitted", r
    r = run(d, "clock back 1790000000", 4)
    assert r["status"] == "refused" and r["error"] == "not-permitted", r
    r = run(d, "reboot", 5)   # would never answer: device.reboot does
    assert r["status"] == "refused" and r["error"] == "reboots", r
    r = run(d, "xx|reboot", 6)   # the app's reply prefix is not a console line
    assert r["status"] == "invalid", r
    assert d.i.request("hello")["status"] == "ok", "still up"
    s = server(nodes, "repeater", "srs", 76)
    assert s.provision()["status"] == "ok"
    for job, (line, err) in enumerate([("get prv.key", "secret-class"), ("erase", "not-permitted"),
                                       ("start ota", "not-permitted"), ("reboot", "reboots"), ("clkreboot", "reboots"),
                                       ("region load", "multi-line")], 1):
        r = run(s, line, job)
        assert r["status"] == "refused" and r["error"] == err, (line, r)
    assert s.i.request("hello")["status"] == "ok", "still up, files still there"
    assert s.i.request("deployment.get")["result"]["state"] == "provisioned"


def test_a_line_longer_than_the_console_takes_is_invalid(nodes):
    d = companion(nodes, "crl", 77)
    assert d.provision()["status"] == "ok"
    r = run(d, "set name " + "x" * 160, 1)
    assert r["status"] == "invalid", r


# ------------------------------------------------------------------ the posture

def test_hardened_rules_apply_to_the_signed_line(nodes):
    d = companion(nodes, "crh", 78)
    # enrolled with no local unlock secret: Hardened would lock the cable out for good, so the table refuses it
    assert d.provision()["status"] == "ok"
    r = run(d, "set posture hardened", 1)
    assert r["status"] == "refused" and r["error"] == "no-unlock-secret", r
    assert d.c.cli("get posture") == "> normal"
    h = companion(nodes, "crk", 79)
    assert h.i.request("deployment.provision", with_secret(provision_args(h.node_key)))["status"] == "ok"
    assert ran(h, "set posture hardened", 1)["class"] == "posture"
    assert ran(h, "get posture", 2)["reply"] == "> hardened"
    # in Hardened a member's signature keeps what the table gives it: writes, and nothing secret or destructive
    assert ran(h, "set name HardSigned", 3)["reply"].startswith("OK")
    r = run(h, "get prv.key", 4)
    assert r["status"] == "refused" and r["error"] == "secret-class", r
    r = run(h, "poweroff", 5)
    assert r["status"] == "refused" and r["error"] == "not-permitted", r
    # lowering is a cable's or a signature's (as posture.set)
    assert ran(h, "set posture normal confirm", 6)["reply"] == "OK - posture normal"
    assert ran(h, "get name", 7)["reply"] == "> HardSigned"


# ------------------------------------------------------------------ replay

def test_a_replayed_line_runs_nothing(nodes):
    d = companion(nodes, "crr", 80)
    assert d.provision()["status"] == "ok"
    w = wrap(d.node_key, "cli.run", {"line": "set name First"}, job=5)
    assert d.send(w)["status"] == "ok"
    assert ran(d, "set name Second", 6)
    again = d.send(w)   # the same signed bytes after a newer job: a replay
    assert again["status"] == "refused" and again["error"] == "replay", again
    old = run(d, "set name Older", 3)
    assert old["status"] == "refused" and old["error"] == "replay", old
    assert d.name() == "> Second", "neither ran"


# ------------------------------------------------------------------ the record

def test_the_record_masks_every_secret_and_the_reply_does_not_echo_it(nodes):
    s = server(nodes, "repeater", "srm", 81)
    assert s.provision()["status"] == "ok"
    secret = "Hunter2Secret"
    res = ran(s, "password " + secret, 1)   # stock echoed the new admin password; this firmware confirms without it
    assert secret not in res["reply"] and res["reply"].startswith("password now set"), res
    ran(s, "set guest.password  " + secret + "g", 2)   # two spaces still mask
    run(s, "get prv.key", 3)                            # refused lines are recorded too
    got = lines(s)
    text = json.dumps(got)
    assert secret not in text, text
    assert got[0]["line"] == "get prv.key" and got[0]["outcome"] == "secret-class", got
    assert got[1]["line"].startswith("set guest.password") and got[1]["line"].endswith("***"), got
    assert got[2]["line"] == "password ***" and got[2]["outcome"] == "ran" and got[2]["class"] == "write", got
    assert all(g["caller"] == "cable" and len(g["issuer"]) == 16 for g in got), got
    assert any(e["event"] == "cli-run" and e["caller"] == "cable" for e in ring(s)), ring(s)
    assert secret not in s.cli.command("get audit"), "the audit ring holds no argument"
    d = companion(nodes, "crm", 82)
    assert d.provision()["status"] == "ok"
    ran(d, "set wifi.profile 1 pwd " + secret, 1)
    ran(d, "set mqtt.profile 2 user someone", 2)
    got = lines(d)
    assert got[0]["line"] == "set mqtt.profile 2 user ***", got
    assert got[1]["line"] == "set wifi.profile 1 pwd ***", got
    assert secret not in json.dumps(got) and "someone" not in json.dumps(got)


# ------------------------------------------------------------------ over a verified broker

@pytest.mark.timescale(10)
def test_the_bench_lines_are_refused_to_a_signed_line(nodes):
    """The bench lines (a bench build's battery test offset, arm and systemoff) are the USB cable's only: a signature
    never runs them, on a Companion or a Repeater (CliRegistry.h, destructive class, cable only)."""
    d = companion(nodes, "crb", 79)
    assert d.provision()["status"] == "ok"
    for job, line in enumerate(["battery test arm 1", "battery test offset 500", "battery test systemoff 1"], 1):
        r = run(d, line, job)
        assert r["status"] == "refused" and r["error"] == "not-permitted", (line, r)
    assert d.c.cli("battery test arm") == "> 0"
    s = server(nodes, "repeater", "srb", 80)
    assert s.provision()["status"] == "ok"
    r = run(s, "battery test arm 1", 1)
    assert r["status"] == "refused" and r["error"] == "not-permitted", r


def test_a_signed_line_over_the_broker_on_a_companion(nodes, tmp_path, broker):
    from test_deployment_authority import mqtt_boot
    b = broker()
    d, dev = mqtt_boot(nodes, tmp_path, "crq", b)
    assert d.provision()["status"] == "ok"
    send = lambda w: b.iface_request(dev, w)   # noqa: E731
    r = b.iface_request(dev, {"v": 1, "id": "u1", "op": "cli.run", "args": {"line": "set name Unsigned"}})
    assert r["status"] == "refused" and r["error"] == "unauthenticated", r
    res = ran(d, "set name OverMqtt", 1, send)
    assert res["class"] == "write"
    assert ran(d, "get name", 2, send)["reply"] == "> OverMqtt"
    assert ran(d, "set af 9", 3, send)["reply"].startswith("OK")
    assert ran(d, "get af", 4, send)["reply"] == "> 9.0"
    assert d.name() == "> OverMqtt"
    r = run(d, "get prv.key", 5, send)
    assert r["status"] == "refused" and r["error"] == "secret-class", r
    r = run(d, "battery test arm 1", 6, send)   # a bench line over the broker: the cable's only
    assert r["status"] == "refused" and r["error"] == "not-permitted", r
    assert lines(d)[0]["caller"] == "mqtt", lines(d)


@pytest.mark.timescale(10)
def test_a_signed_line_over_the_broker_on_a_repeater(nodes, tmp_path, brokers):
    from test_server_mqtt import boot as mqtt_server, dev_of, tls_broker, up, verified
    b = tls_broker(brokers)
    s = mqtt_server(nodes, tmp_path, "repeater_wifi", "srq", verified(b))
    up(s)
    dev = dev_of(s)
    assert s.provision()["status"] == "ok"
    send = lambda w: b.iface_request(dev, w)   # noqa: E731
    r = b.iface_request(dev, {"v": 1, "id": "u1", "op": "cli.run", "args": {"line": "set name Unsigned"}})
    assert r["status"] == "refused" and r["error"] == "unauthenticated", r
    assert ran(s, "set name SrvMqtt", 21, send)["class"] == "write"
    assert ran(s, "get name", 22, send)["reply"] == "> SrvMqtt"
    assert ran(s, "set af 9", 23, send)["reply"].startswith("OK")
    assert ran(s, "get af", 24, send)["reply"] == "> 9.0"
    assert s.name() == "> SrvMqtt"
    assert lines(s)[0]["caller"] == "mqtt", lines(s)
