"""A confirmed contact or channel write is followed by a fresh inventory snapshot (docs/contract/TELEMETRY.md, stream
`inventory`), so a Backend's stored list does not wait for the next period. A refused write sends none, and writes close
together give one snapshot, plus one more if the build in progress had not finished."""
import os
import sys
import time

import pytest

sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_iface  # noqa: E402
from sim.harness import CompanionClient  # noqa: E402

RTC = 1792800000
KEY = bytes(range(0x10, 0x20))   # also used by the management-channel setup below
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


# ---- the management channel's own changes (sim/tests/test_mgmt_channel.py drives the same ops)

def ble_with_inventory(nodes, name):
    from test_device_interface import PIN, ble_boot
    from test_mgmt_channel import companion_client, ble, put as chput, state, wait_job   # noqa: F401
    n = ble_boot(nodes, name, PIN)
    u, ui = companion_client(n)
    assert chput(ui, 2, "ops", KEY)["status"] == "ok"
    assert ui.request("mgmt.channel.bind", {"slot": 2})["status"] == "ok"
    u.close()
    b, i = ble(n)
    r = i.request("sub.start", {"stream": "inventory", "period_s": PERIOD_S, "lifetime_s": 600})
    assert r["status"] == "ok", r
    snapshots(i, 8.0, until_idle=2.0)
    return i, wait_job


def channel_names(s):
    return {e["name"] for e in s["entries"] if e["kind"] == "channel"}


@pytest.mark.timescale(10)
def test_a_rotation_that_renames_the_slot_is_followed_by_a_snapshot(nodes):
    i, wait_job = ble_with_inventory(nodes, "iw6")
    r = i.request("mgmt.channel.rotate", {"secret": bytes(range(0x50, 0x60)).hex(), "name": "renamed", "confirm": {"within_s": 60}})
    assert r["status"] == "ok", r
    got = [s for s in snapshots(i, 10.0, until_idle=2.0).values() if s["last"]]
    assert got and "renamed" in channel_names(got[-1]), got


@pytest.mark.timescale(10)
def test_a_revert_of_an_unconfirmed_change_is_followed_by_a_snapshot_without_it(nodes):
    i, wait_job = ble_with_inventory(nodes, "iw7")
    r = i.request("mgmt.channel.rotate", {"secret": bytes(range(0x50, 0x60)).hex(), "name": "tentative", "confirm": {"within_s": 30}})
    assert r["status"] == "ok", r
    first = [s for s in snapshots(i, 6.0, until_idle=2.0).values() if s["last"]]
    assert first and "tentative" in channel_names(first[-1]), first
    assert wait_job(i, r["result"]["job"]) == "reverted"
    after = [s for s in snapshots(i, 10.0, until_idle=2.0).values() if s["last"]]
    assert after and "tentative" not in channel_names(after[-1]) and "ops" in channel_names(after[-1]), after


@pytest.mark.timescale(10)
def test_an_unbind_that_removes_the_slot_is_followed_by_a_snapshot_and_a_plain_unbind_is_not(nodes):
    i, wait_job = ble_with_inventory(nodes, "iw8")
    r = i.request("mgmt.channel.unbind", {"confirm": {"within_s": 60}})
    assert r["status"] == "ok", r
    assert snapshots(i, 5.0) == {}, "an unbind that keeps the channel changes nothing the inventory lists"
    assert i.request("job.confirm", {"job": r["result"]["job"]})["status"] == "ok"
    r = i.request("mgmt.channel.bind", {"slot": 2, "confirm": {"within_s": 60}})
    assert r["status"] == "ok", r
    assert i.request("job.confirm", {"job": r["result"]["job"]})["status"] == "ok"
    r = i.request("mgmt.channel.unbind", {"remove": True, "confirm": {"within_s": 60}})
    assert r["status"] == "ok", r
    got = [s for s in snapshots(i, 10.0, until_idle=2.0).values() if s["last"]]
    assert got and "ops" not in channel_names(got[-1]), got
