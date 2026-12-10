"""The compact report's `connectivity` field (docs/contract/TELEMETRY.md, "Compact reports over LoRa"; Issue #790): the mode and
the Wi-Fi, MQTT and BLE states as codes, so a device whose IP link is down can still say why over LoRa."""
import base64
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from test_lora_management import checked, enrolled, next_report, radio_key, wrap  # noqa: E402


def test_a_standalone_companion_reports_its_mode_and_links(ether, nodes):
    d, m = enrolled(nodes, ether, "companion_standalone", "rcc")
    r = m.send(d.node_key, wrap(d.node_key, "report.now", {"fields": ["health", "connectivity"], "to": radio_key(m)}, job=1))
    assert r and r["status"] == "ok" and r["result"]["fields"] == ["health", "connectivity"], r
    got = next_report(m, after=r)
    assert got and got["from"] == d.node_key, got
    assert len(base64.b64decode(got["report"])) == 15 + 8 + 3 + 64
    c = checked(got, d.node_key)["connectivity"]
    # it boots in BLE mode: the Wi-Fi and MQTT controllers never start, BLE is built in and nobody holds it
    assert c == {"mode": "ble", "wifi": "off", "mqtt": "off", "ble_connected": False}, c


def test_every_field_together_still_fits_one_datagram(ether, nodes):
    d, m = enrolled(nodes, ether, "companion_standalone", "rca")
    want = ["health", "radio", "counters", "connectivity"]
    r = m.send(d.node_key, wrap(d.node_key, "report.now", {"fields": want, "to": radio_key(m)}, job=1))
    assert r and r["status"] == "ok" and r["result"]["fields"] == want, r
    got = next_report(m, after=r)
    assert len(base64.b64decode(got["report"])) == 15 + 8 + 12 + 16 + 3 + 64
    assert checked(got, d.node_key)["connectivity"]["mode"] == "ble"


def test_a_repeater_with_no_network_stack_does_not_make_the_field_up(ether, nodes):
    d, m = enrolled(nodes, ether, "repeater", "rcr")
    r = m.send(d.node_key, wrap(d.node_key, "report.now", {"fields": ["connectivity"], "to": radio_key(m)}, job=1))
    assert r and r["status"] == "failed" and r["error"] == "unsupported-field", r
