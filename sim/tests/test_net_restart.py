"""net.restart (#800; NetProfileOps.h): restart the Wi-Fi link and the broker session without a reboot, answering first.
A board whose Wi-Fi is up but stuck, as after an access point restart, can be recovered without the reboot's other costs."""
import os
import re
import sys
import time

import pytest

sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import mecon_schema  # noqa: E402
from test_deployment_authority import broker, mqtt_boot  # noqa: E402,F401  (broker is a fixture)


def wait_until(check, what, timeout=40.0):
    end = time.time() + timeout
    while time.time() < end:
        if check():
            return
        time.sleep(0.3)
    raise AssertionError("timed out waiting for " + what)


def shaped(r):
    assert r["status"] == "ok", r
    problems = mecon_schema.check(r["result"], mecon_schema.load("net.restart.result.json"))
    assert not problems, (problems, r)
    return r["result"]


def wifi_up_s(d):
    m = re.search(r"up=(\d+)s", d.c.cli("get wifi.status"))
    return int(m.group(1)) if m else None


@pytest.mark.timescale(10)
def test_the_session_closes_cleanly_and_comes_back_without_a_reboot(nodes, tmp_path, broker):
    b = broker()
    d, _ = mqtt_boot(nodes, tmp_path, "nrm", b)
    before = b.client_connects()
    uptime = d.i.request("status.get")["result"]["uptime_s"]
    assert shaped(d.i.request("net.restart", {"link": "mqtt"})) == {"wifi": False, "mqtt": True}
    wait_until(lambda: b.client_connects() > before, "a new session")
    wait_until(lambda: d.c.cli("get mqtt.status").startswith("> connected"), "the session back")
    log = b.log()
    ids = set(re.findall(r"New client connected from \S+ as (mecon-\S+) ", log))
    assert len(ids) == 1, log   # the device's one client id, in both sessions
    me = ids.pop()
    assert "Client %s disconnected." % me in log, "a clean DISCONNECT, so no last will: %s" % log
    assert "Client %s closed its connection" % me not in log, log
    assert d.i.request("status.get")["result"]["uptime_s"] >= uptime, "no reboot"


@pytest.mark.timescale(10)
def test_all_restarts_the_wifi_link_and_the_session(nodes, tmp_path, broker):
    b = broker()
    d, _ = mqtt_boot(nodes, tmp_path, "nra", b)
    wait_until(lambda: (wifi_up_s(d) or 0) >= 5, "some time on the network")
    before = b.client_connects()
    assert shaped(d.i.request("net.restart")) == {"wifi": True, "mqtt": True}
    wait_until(lambda: not d.c.cli("get wifi.status").startswith("> connected") or (wifi_up_s(d) or 99) < 3,
               "the link restarted")
    wait_until(lambda: d.c.cli("get wifi.status").startswith("> connected"), "the link back")
    wait_until(lambda: b.client_connects() > before and d.c.cli("get mqtt.status").startswith("> connected"),
               "the session back")


def test_a_link_by_name_and_a_bad_link(nodes, tmp_path, broker):
    b = broker()
    d, _ = mqtt_boot(nodes, tmp_path, "nrb", b)
    r = d.i.request("net.restart", {"link": "lora"})
    assert r["status"] == "invalid" and r.get("error") == "bad-link", r
    caps, cursor = [], None
    for _ in range(8):
        h = d.i.request("hello", {} if cursor is None else {"cursor": cursor})["result"]
        caps += h["capabilities"]
        cursor = h.get("next")
        if cursor is None:
            break
    assert "net.restart" in caps, caps
