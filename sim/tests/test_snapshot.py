"""tools/mecon_snapshot.py (Issue #202) against a simulated standalone Companion over its frames and a simulated Repeater
over its console: every section is there, and what names a network or a place does not reach the document."""
import json
import os
import sys

from sim.harness import CliClient, CompanionClient

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_iface  # noqa: E402
import mecon_snapshot  # noqa: E402

RTC = 1792800000
SECTIONS = {"hello", "status", "config", "deployment", "identity", "clock", "update", "channels", "ble_bonds", "debug",
            "audit"}
NETWORK = {"wifi.profile.1.ssid": "seeded-network-name", "wifi.profile.1.pwd": "seeded-network-phrase",
           "mqtt.profile.1.host": "seeded.broker.invalid"}
PROFILE = {"mqtt.profile.1.type": "static"}   # without a type the profile has no host to read


def check(i, role, seeded):
    r = i.request("config.apply", {"set": dict(PROFILE, **seeded)}, timeout=10)
    assert r["status"] == "ok", r
    d = mecon_snapshot.snapshot(i)
    s = d["sections"]
    assert d["failed"] == [], {n: s[n] for n in d["failed"]}
    assert set(d["unsupported"]) <= {"channels", "ble_bonds"}, d["unsupported"]
    assert SECTIONS <= set(s), sorted(s)
    assert s["hello"]["role"] == role
    streams = {c for c in s["hello"]["capabilities"] if c.startswith("stream.")}
    assert streams and streams <= set(s), sorted(s)
    assert s["stream.health"]["data"]["uptime_s"] >= 0
    values = s["config"]["values"]
    assert values["name"] and "errors" not in s["config"], s["config"]
    assert values["wifi.profile.1.ssid"] == "***" and values["mqtt.profile.1.host"] == "***", values
    assert values["wifi.profile.1.pwd"] == "set", values
    text = json.dumps(d)
    assert not [v for v in seeded.values() if v in text]
    return d


def test_a_companions_snapshot(nodes):
    n = nodes("companion_standalone", "snapc", rtc=RTC).start()
    c = CompanionClient(n)
    c.app_start()
    d = check(mecon_iface.IfaceClient(c._send, c._read_frame), "companion", NETWORK)
    assert d["unsupported"] == [] and d["sections"]["channels"]["channels"], d["sections"]["channels"]


def test_a_repeaters_snapshot(nodes):
    n = nodes("repeater_wifi", "snapr", rtc=RTC).start()
    cli = CliClient(n)
    i = mecon_iface.ConsoleClient(cli.sock.sendall, mecon_iface.socket_lines(cli.sock))
    d = check(i, "repeater", dict(NETWORK, **{"owner.info": "seeded-owner-line"}))
    assert d["sections"]["config"]["values"]["owner.info"] == "***"
