"""A confirmed contact or channel write is followed by a fresh inventory snapshot (docs/contract/TELEMETRY.md, stream
`inventory`), so a Backend's stored list does not wait for the next period. A refused write sends none, and writes close
together give one snapshot, plus one more if the build in progress had not finished."""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_iface  # noqa: E402
from sim.harness import CompanionClient  # noqa: E402

RTC = 1792800000
KEY = bytes(range(0x10, 0x20))
PERIOD_S = 3600   # far beyond any wait here: a snapshot that arrives was caused by the write


def started(nodes, name):
    n = nodes("companion_standalone", name, seed=21, rtc=RTC).start()
    c = CompanionClient(n)
    c.device_query()
    c.app_start()
    i = mecon_iface.IfaceClient(c._send, c._read_frame)
    r = i.request("sub.start", {"stream": "inventory", "period_s": PERIOD_S, "lifetime_s": 600})
    assert r["status"] == "ok", r
    snapshots(i, 8.0, until_idle=2.0)   # the first snapshot, sent at once
    return c, i


def snapshots(i, seconds, until_idle=None):
    """Inventory pages that arrive within `seconds` (or until `until_idle` s pass with none), grouped by snapshot
    number: {snapshot: {"pages": n, "last": bool, "entries": [...]}}."""
    out, end, quiet_since = {}, time.time() + seconds, time.time()

    def take(e):
        d = e["data"]
        s = out.setdefault(d["snapshot"], {"pages": 0, "last": False, "entries": []})
        s["pages"] += 1
        s["last"] = s["last"] or bool(d["last"])
        s["entries"] += d["entries"]

    while time.time() < end:
        for e in list(i.events):
            i.events.remove(e)
            if e.get("ev") == "inventory":
                take(e)
                quiet_since = time.time()
        m = i.read_message(0.25)
        if m and m.get("ev") == "inventory":
            take(m)
            quiet_since = time.time()
        elif m and "ev" in m:
            i.events.append(m)
        if until_idle and out and time.time() - quiet_since > until_idle:
            break
    return out


def put(i, k, name, ctype="chat"):
    return i.request("contact.put", {"key": bytes([k]).hex() * 32, "name": name, "type": ctype})


def keys(s):
    return {e["key"] for e in s["entries"] if e["kind"] == "contact"}


def test_a_contact_put_is_followed_by_a_snapshot_that_lists_it(nodes):
    c, i = started(nodes, "iw1")
    assert put(i, 0x31, "fresh")["status"] == "ok"
    got = snapshots(i, 10.0, until_idle=2.0)
    complete = [s for s in got.values() if s["last"]]
    assert len(complete) == 1 and bytes([0x31]).hex() * 32 in keys(complete[0]), got


def test_a_contact_remove_is_followed_by_a_snapshot_without_it(nodes):
    c, i = started(nodes, "iw2")
    assert put(i, 0x32, "gone")["status"] == "ok"
    snapshots(i, 10.0, until_idle=2.0)
    r = i.request("contact.remove", {"key": bytes([0x32]).hex() * 32})
    assert r["status"] == "ok", r
    got = snapshots(i, 10.0, until_idle=2.0)
    complete = [s for s in got.values() if s["last"]]
    assert len(complete) == 1 and bytes([0x32]).hex() * 32 not in keys(complete[0]), got


def test_a_channel_put_is_followed_by_a_snapshot_that_lists_it(nodes):
    c, i = started(nodes, "iw3")
    r = i.request("channel.put", {"slot": 2, "name": "after", "secret": KEY.hex()})
    assert r["status"] == "ok", r
    got = snapshots(i, 10.0, until_idle=2.0)
    complete = [s for s in got.values() if s["last"]]
    assert len(complete) == 1, got
    assert any(e["kind"] == "channel" and e["name"] == "after" for e in complete[0]["entries"]), got


def test_a_refused_write_sends_no_snapshot(nodes):
    c, i = started(nodes, "iw4")
    assert put(i, 0x33, "bad", ctype="no-such-type")["status"] != "ok"
    assert i.request("channel.put", {"slot": 2, "name": "bad", "secret": "00"})["status"] != "ok"
    assert i.request("contact.put", {"key": "zz", "name": "x", "type": "chat"})["status"] != "ok"
    got = snapshots(i, 5.0)
    assert got == {}, "a refused write must not schedule a snapshot: %s" % got


def test_a_burst_of_writes_gives_at_most_two_snapshots_and_the_last_has_them_all(nodes):
    c, i = started(nodes, "iw5")
    ks = [0x40 + k for k in range(5)]
    for k in ks:
        assert put(i, k, "b%d" % k)["status"] == "ok"
    got = snapshots(i, 15.0, until_idle=3.0)
    complete = [s for s in got.values() if s["last"]]
    assert 1 <= len(complete) <= 2, got
    newest = complete[-1]
    assert {bytes([k]).hex() * 32 for k in ks} <= keys(newest), got
