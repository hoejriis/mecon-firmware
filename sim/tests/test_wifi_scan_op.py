"""diag.wifi.scan (docs/contract/DEBUG.md section 4) on a simulated Companion in Wi-Fi mode.

Who may ask (section 1, the private class): on a device in a Deployment only a request a member signed, the cable
included; on a device in no Deployment the cable, unsigned; over a link that may not carry the class, nobody. What it
answers: the networks the last scan heard, strongest first, 16 to a page at most and 48 kept, each with its BSSID,
channel, signal, security and the configured slot it matches; `fresh` starts a scan and is answered, once the scan has
ended, with one newer than before. What it never carries (section 2): a passphrase."""
import json
import os
import sys
import time

import pytest

from sim.harness import CompanionClient, WifiEnv

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_iface  # noqa: E402
import mecon_schema  # noqa: E402

from test_deployment_authority import Dev, wrap  # noqa: E402
from test_private_streams import ble_default  # noqa: E402

RTC = 1760000000
pytestmark = pytest.mark.timescale(20)

HOME_PW = "home-passphrase-fake"
OFFICE_PW = "office-passphrase-fake"
AP_PW = "neighbour-passphrase-fake"
SECRETS = [HOME_PW, OFFICE_PW, AP_PW]


@pytest.fixture
def env(tmp_path):
    def make(name="n"):
        return WifiEnv(str(tmp_path / (name + ".wifi")))
    return make


def iface(n):
    c = CompanionClient(n)
    c.device_query()
    c.app_start()
    return c, mecon_iface.IfaceClient(c._send, c._read_frame)


def world(e, neighbours=20):
    """Two configured networks and `neighbours` others, each with its own signal, channel and security."""
    e.set("home", HOME_PW, rssi=-30, channel=11, bssid="aa:bb:cc:00:00:01", auth=3)
    e.set("office", OFFICE_PW, rssi=-70, channel=1, bssid="aa:bb:cc:00:00:02", auth=7)
    for k in range(neighbours):
        e.set("ap-%02d" % k, AP_PW if k % 2 else "", rssi=-41 - 2 * k, channel=1 + k % 13)
    e.set("ap-wpa3", AP_PW, rssi=-89, channel=6, auth=6)


def wifi_node(nodes, name, e, seed=7, home_up=True):
    """A Companion in Wi-Fi mode with profile 0 `home` and profile 1 `office` configured (their passwords are the real ones)."""
    world(e)
    n = nodes("companion_standalone", name, wifi=e, seed=seed, rtc=RTC).start()
    c, _ = iface(n)
    for slot, (ssid, pw, prio) in enumerate((("home", HOME_PW, 9), ("office", OFFICE_PW, 5))):
        assert "ssid is now" in c.cli("set wifi.profile %d ssid %s" % (slot, ssid))
        assert "pwd" in c.cli("set wifi.profile %d pwd %s" % (slot, pw))
        assert "priority is now" in c.cli("set wifi.profile %d priority %d" % (slot, prio))
    assert c.cli("set connectivity.mode wifi").startswith("OK")
    assert n.wait_exit(10) == 75
    n.start()
    time.sleep(0.8)   # 16 s of node time: scanned, and joined
    return n


def check(r):
    assert r["status"] == "ok", r
    problems = mecon_schema.check(r["result"], mecon_schema.load("diag.wifi.scan.result.json"))
    assert not problems, (problems, r)
    return r["result"]


def read_all(request, fresh=False):
    """Every page of the answer, from 0 to the page whose next is null; the raw texts are returned beside the networks."""
    nets, raw, frm = [], [], 0
    while True:
        args = {"from": frm}
        if fresh and frm == 0:
            args["fresh"] = True
        r = request(args)
        raw.append(json.dumps(r))
        res = check(r)
        assert len(res["networks"]) <= 16, res
        nets += res["networks"]
        if res["next"] is None:
            return nets, raw, res
        assert res["next"] == frm + len(res["networks"]) and res["networks"], res
        frm = res["next"]


def no_secret(texts):
    for t in texts:
        for s in SECRETS:
            assert s not in t, (s, t)
        for word in ("pwd", "password", "passphrase"):
            assert word not in t, (word, t)


def capabilities(i):
    """hello's list is paged (`cursor` in, `next` out)."""
    caps, cursor = [], None
    while True:
        r = i.request("hello", {"cursor": cursor} if cursor is not None else None)["result"]
        caps += r["capabilities"]
        if r.get("next") is None:
            return caps
        cursor = r["next"]


def ask(i):
    return lambda args: i.request("diag.wifi.scan", args)


# ------------------------------------------------------------------ who may ask

def test_the_unsigned_call_is_answered_on_the_cable_of_a_device_in_no_deployment(nodes, env):
    n = wifi_node(nodes, "dws1", env())
    c, i = iface(n)
    assert "diag.wifi.scan" in capabilities(i)
    res = check(i.request("diag.wifi.scan"))
    assert res["ok"] is True and res["networks"], res
    assert res["age_s"] is not None and res["heard"] >= len(res["networks"]), res
    assert res["networks"][0]["ssid"] == "home" and res["networks"][0]["profile"] == 0, res["networks"][0]


def test_an_enrolled_device_answers_only_a_signed_request_even_on_the_cable(nodes, env):
    n = wifi_node(nodes, "dws2", env(), seed=23)
    d = Dev(n)
    assert d.provision()["status"] == "ok"
    r = d.i.request("diag.wifi.scan")
    assert r["status"] == "refused" and r["error"] == "enrolled-unsigned", r
    r = d.send(wrap(d.node_key, "diag.wifi.scan", {"from": 0}, job=20))
    assert r["status"] == "refused" and r["error"] == "bad_channel_nonce", "sensitive: it needs the link's nonce: %s" % r
    r = d.send(wrap(d.node_key, "diag.wifi.scan", {"from": 0}, job=20, nonce=d.nonce()))
    res = check(r)
    assert res["ok"] and res["networks"][0]["ssid"] == "home", res
    # the refusal was audited, as debug reads are
    r = d.send(wrap(d.node_key, "audit.list", None, job=21))
    assert ("refused", "debug") in [(e["event"], e["what"]) for e in r["result"]["entries"]], r
    # every page, signed, each with a fresh nonce
    seen, frm, job, raw = [], 0, 30, []
    while frm is not None:
        r = d.send(wrap(d.node_key, "diag.wifi.scan", {"from": frm}, job=job, nonce=d.nonce()))
        raw.append(json.dumps(r))
        res = check(r)
        seen += [x["bssid"] for x in res["networks"]]
        frm, job = res["next"], job + 1
    assert len(seen) == len(set(seen)) == 23, seen
    no_secret(raw)


def test_a_default_pin_ble_link_is_refused(nodes, env):
    n = nodes("companion_standalone", "dws3", seed=69, rtc=RTC, wifi=env()).start()
    b, bi = ble_default(n)
    r = bi.request("diag.wifi.scan")
    assert r["status"] == "refused" and r["error"] == "untrusted-transport", r


# ------------------------------------------------------------------ what it answers

def test_paging_returns_every_network_once_strongest_first(nodes, env):
    n = wifi_node(nodes, "dws4", env())
    _, i = iface(n)
    nets, raw, last = read_all(ask(i))
    assert len(nets) == len(set(n_["bssid"] for n_ in nets)) == 23, [x["ssid"] for x in nets]   # home, office, 20 more, ap-wpa3
    assert [x["rssi"] for x in nets] == sorted((x["rssi"] for x in nets), reverse=True), nets
    assert last["heard"] == 23 and last["ok"] is True
    first = check(i.request("diag.wifi.scan", {"from": 0}))
    assert 1 <= len(first["networks"]) <= 16 and first["next"] == len(first["networks"]), first
    by = {x["ssid"]: x for x in nets}
    assert by["home"]["profile"] == 0 and by["home"]["channel"] == 11 and by["home"]["bssid"] == "aa:bb:cc:00:00:01", by["home"]
    assert by["home"]["auth"] == "wpa2" and by["home"]["rssi"] == -30, by["home"]
    assert by["office"]["profile"] == 1 and by["office"]["auth"] == "wpa2-wpa3" and by["office"]["channel"] == 1, by["office"]
    assert by["ap-wpa3"]["auth"] == "wpa3" and by["ap-wpa3"]["profile"] is None, by["ap-wpa3"]
    assert by["ap-00"]["auth"] == "open" and by["ap-01"]["auth"] == "wpa2", (by["ap-00"], by["ap-01"])
    assert all(x["profile"] is None for x in nets if x["ssid"] not in ("home", "office")), nets
    assert by["ap-05"]["channel"] == 6 and len(by["ap-05"]["bssid"]) == 17, by["ap-05"]
    no_secret(raw)
    # a page past the end is empty, with no next
    end = check(i.request("diag.wifi.scan", {"from": 500}))
    assert end["networks"] == [] and end["next"] is None, end
    assert i.request("diag.wifi.scan", {"from": -1})["status"] == "invalid"
    assert i.request("diag.wifi.scan", {"fresh": "yes"})["status"] == "invalid"


def test_at_most_48_networks_are_kept_the_strongest(nodes, env):
    e = env()
    n = nodes("companion_standalone", "dws5", wifi=e, seed=9, rtc=RTC).start()
    e.set("home", HOME_PW, rssi=-30)
    for k in range(60):
        e.set("many-%02d" % k, "", rssi=-31 - k)   # -31 down to -90
    c, i = iface(n)
    assert "ssid is now" in c.cli("set wifi.profile 0 ssid home")
    assert "pwd" in c.cli("set wifi.profile 0 pwd " + HOME_PW)
    assert c.cli("set connectivity.mode wifi").startswith("OK")
    assert n.wait_exit(10) == 75
    n.start()
    time.sleep(0.8)
    _, i = iface(n)
    nets, _, last = read_all(ask(i))
    assert len(nets) == 48 and last["heard"] == 61, (len(nets), last)
    assert nets[0]["ssid"] == "home" and nets[-1]["rssi"] == -31 - 46, nets[-1]   # the 47 strongest others, then the weakest dropped


def test_fresh_answers_with_a_scan_newer_than_before(nodes, env):
    e = env()
    n = wifi_node(nodes, "dws6", e)
    c, i = iface(n)
    before = check(i.request("diag.wifi.scan"))
    time.sleep(0.6)   # 12 s of node time
    aged = check(i.request("diag.wifi.scan"))
    assert aged["age_s"] > before["age_s"], (before["age_s"], aged["age_s"])
    e.set("late-arrival", "", rssi=-20, channel=13)   # appears only in a scan that starts now
    r = i.request("diag.wifi.scan", {"fresh": True})
    assert r["status"] == "busy" and r["error"] == "scanning" and r["result"]["wait_s"] >= 1, r
    deadline, res = time.time() + 10, None
    while time.time() < deadline:
        time.sleep(0.05)
        r = i.request("diag.wifi.scan", {"fresh": True})
        if r["status"] == "ok":
            res = check(r)
            break
        assert r["status"] == "busy", r
    assert res is not None, "the scan never ended"
    assert res["ok"] and res["age_s"] < aged["age_s"], (res["age_s"], aged["age_s"])
    assert res["networks"][0]["ssid"] == "late-arrival" and res["networks"][0]["channel"] == 13, res["networks"][0]
    # the link stayed up: it was the background scan, and `home` is still the joined profile
    status = c.cli("get wifi.status")
    assert "connected" in status and "profile=0" in status, status
    # a plain read afterwards is the same scan, with no waiting
    again = check(i.request("diag.wifi.scan"))
    assert again["networks"][0]["ssid"] == "late-arrival"


def test_fresh_while_backing_off_scans_too(nodes, env):
    e = env()
    n = wifi_node(nodes, "dws7", e)
    e.down("home")
    e.down("office")
    time.sleep(1.5)   # the link is lost, the scans find neither: backoff
    _, i = iface(n)
    old = check(i.request("diag.wifi.scan"))
    e.up("office")
    e.set("fresh-one", "", rssi=-33)
    deadline, res = time.time() + 15, None
    while time.time() < deadline:
        r = i.request("diag.wifi.scan", {"fresh": True})
        if r["status"] == "ok":
            res = check(r)
            break
        assert r["status"] == "busy", r
        time.sleep(0.05)
    assert res is not None and "fresh-one" in [x["ssid"] for x in res["networks"]], res
    assert "fresh-one" not in [x["ssid"] for x in old["networks"]], old
    no_secret([json.dumps(res)])


def test_a_scan_that_failed_has_no_networks(nodes, env):
    e = env()
    n = wifi_node(nodes, "dws8", e)
    _, i = iface(n)
    e.scan("wedge")   # the next scan never ends: the controller's own bound fails it
    deadline, res = time.time() + 20, None
    while time.time() < deadline:
        r = i.request("diag.wifi.scan", {"fresh": True})
        if r["status"] == "ok":
            res = check(r)
            break
        assert r["status"] == "busy", r
        time.sleep(0.05)
    assert res and res["ok"] is False and res["networks"] == [] and res["next"] is None and res["heard"] == 0, res
    assert res["age_s"] is not None, "the failed scan has an age"
