"""The debug ring, the debug stream and debug.list (docs/contract/DEBUG.md) on the simulated Companion and Repeater.

Who may read it (section 1): over the cable of a device in no Deployment, anyone; on an enrolled device, only a request
a Deployment member signed, the cable included; and over a link that may not carry the class by itself (a default-PIN
BLE link here), nobody, whoever signed. What it holds (section 5): the boot's reset and the Wi-Fi controller's scan,
join, joined, drop and backoff, a drop with the platform's raw reason. What it never holds (section 2): a passphrase.

The boot before (debug.list {"boot":"previous"}) needs RAM that outlives a reset; a simulated node restarts as a new
process, so that half is held by the native test (test/test_debug_ring)."""
import json
import os
import sys
import time

import pytest

from sim.harness import CliClient, CompanionClient, WifiEnv

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_iface  # noqa: E402
import mecon_schema  # noqa: E402

from test_deployment_authority import Dev, wrap  # noqa: E402
from test_private_streams import ble_default  # noqa: E402

RTC = 1760000000
pytestmark = pytest.mark.timescale(20)

RIGHT_PW = "the-right-passphrase-fake"
WRONG_PW = "a-wrong-passphrase-fake"
OTHER_WRONG_PW = "another-wrong-passphrase-fake"
PHONE_PW = "phone-passphrase-fake"
SECRETS = [RIGHT_PW, WRONG_PW, OTHER_WRONG_PW, PHONE_PW]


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


def wifi_node(nodes, name, e, seed=7):
    """A standalone Companion in Wi-Fi mode (its USB interface stays) whose profile 0 has the wrong passphrase."""
    e.set("home", RIGHT_PW)
    n = nodes("companion_standalone", name, wifi=e, seed=seed, rtc=RTC).start()
    c, _ = iface(n)
    assert "ssid is now" in c.cli("set wifi.profile 0 ssid home")
    assert "pwd" in c.cli("set wifi.profile 0 pwd " + WRONG_PW)
    assert c.cli("set connectivity.mode wifi").startswith("OK")
    assert n.wait_exit(10) == 75
    n.start()
    return n


def debug_events(i, seconds, until=None):
    """The debug events within `seconds`, or until one satisfies until(data)."""
    out, end = [], time.time() + seconds
    for e in list(i.events):
        if e.get("ev") == "debug":
            out.append(e)
        i.events.remove(e)
    while time.time() < end:
        if until and any(until(e["data"]) for e in out):
            break
        m = i.read_message(max(0.05, end - time.time()))
        if m and m.get("ev") == "debug":
            out.append(m)
    return out


def check(e):
    assert not mecon_schema.check(e, mecon_schema.load("event.json")), e
    problems = mecon_schema.check(e["data"], mecon_schema.load("event.debug.json"))
    assert not problems, (problems, e)
    return e["data"]


def no_secret(texts):
    for t in texts:
        for s in SECRETS:
            assert s not in t, (s, t)
        assert "pwd" not in t and "password" not in t and "passphrase" not in t, t


def is_auth_drop(d):
    return d["sub"] == "wifi" and d["ev"] == "drop" and d["code"] == 202 and d["name"] == "auth"


# ------------------------------------------------------------------ a device in no Deployment: the cable

def test_the_cable_gets_the_history_then_a_join_failure_with_its_raw_code(nodes, env):
    n = wifi_node(nodes, "dbg", env())
    time.sleep(1.0)   # 20 s of node time: the first join has failed
    c, i = iface(n)
    r = i.request("sub.start", {"stream": "debug", "lifetime_s": 120})
    assert r["status"] == "ok" and r["result"]["stream"] == "debug" and r["result"]["period_s"] is None, r
    evs = debug_events(i, 5.0, until=is_auth_drop)
    data = [check(e) for e in evs]
    hist = [d for d in data if d.get("history")]
    assert hist and hist[0]["sub"] == "boot" and hist[0]["ev"] == "reset" and hist[0]["seq"] == 0, hist[:2]
    assert "code" in hist[0] and "name" in hist[0], hist[0]   # the simulated board gives no reason: both null
    joins = [d for d in hist if d["ev"] == "join"]
    assert joins and joins[0]["profile"] == 0 and joins[0]["ssid"] == "home" and joins[0]["blind"] in (True, False), joins
    assert any(is_auth_drop(d) for d in hist), hist
    seqs = [d["seq"] for d in data]
    assert seqs == list(range(len(seqs))), "every entry from the first, none lost on the way: %s" % seqs
    # A new failure while subscribed arrives live, with its raw reason: the edited profile is tried again at once.
    assert "pwd" in c.cli("set wifi.profile 0 pwd " + OTHER_WRONG_PW)
    live = [check(e) for e in debug_events(i, 6.0, until=lambda d: is_auth_drop(d) and not d.get("history"))]
    assert any(is_auth_drop(d) and not d.get("history") for d in live), live
    assert any(d["ev"] == "join" and not d.get("history") for d in live), live
    no_secret(json.dumps(e) for e in evs)
    no_secret(json.dumps(d) for d in live)


def test_debug_list_pages_the_ring_oldest_first(nodes, env):
    n = wifi_node(nodes, "dbl", env())
    time.sleep(1.0)
    c, i = iface(n)
    seen, frm, pages = [], 0, 0
    while frm is not None and pages < 20:
        r = i.request("debug.list", {"from": frm})
        assert r["status"] == "ok", r
        assert not mecon_schema.check(r["result"], mecon_schema.load("debug.list.result.json")), r
        assert r["result"]["boot"] == "this" and r["result"]["entries"], r
        seen += r["result"]["entries"]
        frm = r["result"]["next"]
        pages += 1
    assert frm is None, "the last page says so"
    assert [e["seq"] for e in seen] == list(range(len(seen))), "every entry once, oldest first"
    assert seen[0]["ev"] == "reset" and any(is_auth_drop(e) for e in seen), seen
    prev = i.request("debug.list", {"boot": "previous"})
    assert prev["status"] == "ok" and prev["result"]["entries"] == [] and prev["result"]["next"] is None, prev
    assert i.request("debug.list", {"boot": "yesterday"})["status"] == "invalid"
    no_secret([json.dumps(seen)])


def test_the_repeater_console_reads_its_ring(nodes):
    n = nodes("repeater", "dbr").start()
    cli = CliClient(n)
    i = mecon_iface.ConsoleClient(cli.sock.sendall, mecon_iface.socket_lines(cli.sock))
    assert "stream.debug" in i.request("hello")["result"]["capabilities"]
    r = i.request("debug.list")
    assert r["status"] == "ok" and r["result"]["entries"][0]["ev"] == "reset", r
    assert i.request("sub.start", {"stream": "debug", "lifetime_s": 60})["status"] == "ok"
    d = check(debug_events(i, 3.0, until=lambda d: d["ev"] == "reset")[0])
    assert d["ev"] == "reset" and d["history"] is True and d["dropped"] == 0, d


def test_a_period_is_refused_on_the_event_stream(nodes):
    n = nodes("companion_standalone", "dbp", rtc=RTC).start()
    _, i = iface(n)
    r = i.request("sub.start", {"stream": "debug", "period_s": 60})
    assert r["status"] == "invalid" and r["error"] == "no-period", r


# ------------------------------------------------------------------ an enrolled device: a key, on a link fit for it

def test_an_enrolled_device_answers_only_a_signed_request_even_on_the_cable(nodes, env):
    n = wifi_node(nodes, "dbe", env(), seed=23)
    d = Dev(n)
    assert d.provision()["status"] == "ok"
    for op, args in (("sub.start", {"stream": "debug", "lifetime_s": 60}), ("debug.list", None)):
        r = d.i.request(op, args)
        assert r["status"] == "refused" and r["error"] == "enrolled-unsigned", (op, r)
    r = d.send(wrap(d.node_key, "sub.start", {"stream": "debug", "lifetime_s": 120}, job=10))
    assert r["status"] == "refused" and r["error"] == "bad_channel_nonce", "it needs the link's nonce, as logs do: %s" % r
    r = d.send(wrap(d.node_key, "sub.start", {"stream": "debug", "lifetime_s": 120}, job=11, nonce=d.nonce()))
    assert r["status"] == "ok", r
    evs = debug_events(d.i, 5.0, until=is_auth_drop)
    assert any(is_auth_drop(check(e)) for e in evs), evs
    seqs = [e["data"]["seq"] for e in evs]
    assert seqs == list(range(len(seqs))), "more than the link's queue holds at once, and none lost: %s" % seqs
    r = d.send(wrap(d.node_key, "debug.list", {"from": 0}, job=12))
    assert r["status"] == "refused" and r["error"] == "bad_channel_nonce", "sensitive: it needs the link's nonce: %s" % r
    r = d.send(wrap(d.node_key, "debug.list", {"from": 0}, job=12, nonce=d.nonce()))
    assert r["status"] == "ok" and r["result"]["entries"][0]["ev"] == "reset", r
    # each refusal was audited, under its own name
    r = d.send(wrap(d.node_key, "audit.list", None, job=13))
    assert r["status"] == "ok", r
    whats = [(e["event"], e["what"]) for e in r["result"]["entries"]]
    assert ("refused", "debug") in whats, whats
    no_secret(json.dumps(e) for e in evs)
    no_secret([json.dumps(r)])


def test_a_signed_request_over_a_default_pin_ble_link_is_refused(nodes):
    n = nodes("companion_standalone", "dbb", seed=69, rtc=RTC).start()
    d = Dev(n)
    assert d.c.cli("set pin 123456").startswith("> pin is now")   # the published default: an untrusted link
    assert d.provision()["status"] == "ok"
    key = d.node_key
    d.c.close()
    n.restart()
    b = CompanionClient(n, sock=n.connect_ble(123456).sock)
    b.device_query()
    b.app_start()
    bi = mecon_iface.IfaceClient(b._send, b._read_frame)

    def signed(op, args, job, nonce=None):
        w = wrap(key, op, args, job=job, nonce=nonce)
        bi.send_raw(json.dumps(w, separators=(",", ":")).encode())
        return bi.wait_result(json.loads(w["body"])["id"], 5.0)

    h = signed("hello", None, None)
    r = signed("sub.start", {"stream": "debug", "lifetime_s": 60}, 3, h["result"]["channel_nonce"])
    assert r["status"] == "refused" and r["error"] == "untrusted-transport", r
    h = signed("hello", None, None)
    r = signed("debug.list", None, 4, h["result"]["channel_nonce"])
    assert r["status"] == "refused" and r["error"] == "untrusted-transport", r


def test_a_default_pin_ble_link_on_a_device_in_no_deployment_is_refused(nodes):
    n = nodes("companion_standalone", "dbn", seed=71, rtc=RTC).start()
    b, bi = ble_default(n)
    r = bi.request("debug.list")
    assert r["status"] == "refused" and r["error"] == "untrusted-transport", r


def test_a_device_in_no_deployment_answers_the_cable_only(nodes):
    """BLE with the device's own PIN may carry the class, but with nobody holding a key the cable alone is answered."""
    n = nodes("companion_standalone", "dbo", seed=73, rtc=RTC).start()
    u, _ = iface(n)
    assert u.cli("set pin 246813").startswith("> pin is now")
    u.close()
    n.restart()
    b = CompanionClient(n, sock=n.connect_ble(246813).sock)
    b.device_query()
    b.app_start()
    bi = mecon_iface.IfaceClient(b._send, b._read_frame)
    assert bi.request("status.get")["status"] == "ok"   # the positive control: the link works
    for op, args in (("debug.list", None), ("sub.start", {"stream": "debug", "lifetime_s": 60})):
        r = bi.request(op, args)
        assert r["status"] == "refused" and r["error"] == "untrusted-transport", (op, r)
