"""update.floor.recover (docs/contract/UPDATES.md section 4) on the simulated board, whose floor is a file beside the data
directory: a file that is not a number cannot be read, as a torn floor page on an nRF52 cannot, and no install passes it.
Only a member's signature recovers it, and only an unreadable store is touched. The page itself (every slot looked at, the
highest verifying floor kept, holds dropped, the read-back) is covered by the native tests in test/test_upd_floor_page."""
import json
import os
import re
import sys

import pytest

sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_schema  # noqa: E402
from test_deployment_authority import Dev, RTC, bare, wrap  # noqa: E402
from test_deployment_authority_server import Srv  # noqa: E402
from test_updates import Dev as UpdDev  # noqa: E402

OP = "update.floor.recover"


def floor_path(n):
    return n.dir.rstrip("/") + ".floor"


def tear(n):
    with open(floor_path(n), "w") as f:
        f.write("not a number\n")


def companion(nodes, name, seed, torn=True):
    n = nodes("companion_standalone", name, seed=seed, rtc=RTC)
    if torn:
        tear(n)
    return Dev(n.start())


def recover(d, job):
    return d.send(wrap(d.node_key, OP, {}, job=job))


def status(d):
    return d.i.request("update.status")["result"]


def capabilities(d):
    caps, cursor = [], None
    for _ in range(10):
        r = d.i.request("hello", {"cursor": cursor} if cursor is not None else None)["result"]
        caps += r["capabilities"]
        cursor = r.get("next")
        if cursor is None:
            return caps
    raise AssertionError("hello never ended")


def floor_entries(d):
    r = d.i.request("audit.list")
    assert r["status"] == "ok", r
    return [e for e in r["result"]["entries"] if e["event"] == "floor-recover"]


def recovered(r):
    assert r["status"] == "ok", r
    res = bare(r["result"])
    assert not mecon_schema.check(res, mecon_schema.load(OP + ".result.json")), res
    return res


def test_hello_lists_it_on_the_simulator(nodes):
    d = companion(nodes, "frh", 91, torn=False)
    assert OP in capabilities(d)
    s = Srv(nodes("repeater", "frq", seed=92, rtc=RTC).start())
    assert OP in capabilities(s), "the Repeater's console carries it too"


def test_an_unsigned_caller_is_refused_standalone_and_enrolled(nodes):
    d = companion(nodes, "fru", 93)
    assert status(d)["security_floor"] is None
    r = d.i.request(OP, {})
    assert (r["status"], r.get("error")) == ("refused", "signature-required"), "the cable of a standalone device: " + str(r)
    assert d.provision()["status"] == "ok"
    r = d.i.request(OP, {})
    assert (r["status"], r.get("error")) == ("refused", "unauthenticated"), "once enrolled: " + str(r)
    assert status(d)["security_floor"] is None, "nothing written"
    assert open(floor_path(d.n)).read() == "not a number\n"
    assert floor_entries(d) == []


def test_a_signed_request_recovers_an_unreadable_floor_to_the_compiled_version(nodes):
    d = companion(nodes, "frs", 94)
    assert d.provision()["status"] == "ok"
    res = recovered(recover(d, 5))
    assert res["source"] == "compiled" and res["slot_max"] is None, res
    assert res["holds_dropped"] is False and res["torn_slots"] == 1, res
    assert res["floor"] >= 1, "every build with the authority layer is at least 1"
    assert status(d)["security_floor"] == res["floor"], "the store reads again, at the compiled version"
    assert int(open(floor_path(d.n)).read()) == res["floor"]
    # The floor holds: a release below it is still refused.
    u = UpdDev.__new__(UpdDev)   # test_updates' manifest and stage helpers, on the same link
    u.c, u.i = d.c, d.i
    u.hello = d.i.request("hello")["result"]
    r = u.stage(u.manifest(security_version=res["floor"] - 1))
    assert r["status"] == "ok" and r["result"]["preflight"] == "below-security-floor", r
    # One audit entry: the caller, the new floor and its source. Nothing else.
    got = floor_entries(d)
    assert len(got) == 1, got
    assert got[0]["caller"] == "cable" and got[0]["what"] == "compiled:%d" % res["floor"] and got[0]["count"] == 1, got
    assert set(got[0]) == {"ts", "event", "caller", "what", "count"}, got
    assert re.fullmatch(r"(slot|compiled):\d+\+?", got[0]["what"]), got
    # It survives a reboot.
    d.reboot()
    assert status(d)["security_floor"] == res["floor"]


def test_a_readable_floor_is_refused_and_left_as_it_is(nodes):
    d = companion(nodes, "frr", 95, torn=False)
    assert d.provision()["status"] == "ok"
    path = floor_path(d.n)
    before = open(path).read() if os.path.exists(path) else None
    r = recover(d, 3)
    assert (r["status"], r.get("error")) == ("invalid", "floor-page-readable"), r
    after = open(path).read() if os.path.exists(path) else None
    assert after == before, (before, after)
    assert floor_entries(d) == [], "nothing recovered, nothing audited"


def test_the_same_signed_bytes_never_run_twice_and_an_older_job_is_a_replay(nodes):
    d = companion(nodes, "frd", 96)
    assert d.provision()["status"] == "ok"
    w = wrap(d.node_key, OP, {}, job=10)
    first = d.send(w)
    res = recovered(first)
    tear(d.n)   # torn again: a second run would recover again and leave a second audit count
    again = d.send(w)
    assert (again["status"] == "ok" and bare(again["result"]) == res) or \
           (again["status"], again.get("error")) == ("failed", "duplicate"), again
    assert open(floor_path(d.n)).read() == "not a number\n", "the resend wrote nothing"
    r = recover(d, 9)
    assert (r["status"], r.get("error")) == ("refused", "replay") and r["result"]["mark"] == 10, r
    assert open(floor_path(d.n)).read() == "not a number\n", "the older job wrote nothing"
    got = floor_entries(d)
    assert len(got) == 1 and got[0]["count"] == 1, got


@pytest.mark.timescale(10)
def test_busy_while_another_job_is_open(nodes):
    d = companion(nodes, "frb", 97)
    assert d.provision()["status"] == "ok"
    r = d.send(wrap(d.node_key, "config.apply", {"set": {"txdelay": "0.7"}, "confirm": {"within_s": 60}}, job=20))
    assert r["status"] == "ok" and r["result"]["state"] == "awaiting-confirm", r
    job = r["result"]["job"]
    w = wrap(d.node_key, OP, {}, job=21)
    r = d.send(w)
    assert (r["status"], r.get("error")) == ("busy", "job-open:" + job), r
    assert status(d)["security_floor"] is None, "busy wrote nothing"
    r = d.send(wrap(d.node_key, "job.cancel", {"job": job}, job=22))
    assert r["status"] == "ok", r
    res = recovered(recover(d, 23))
    assert status(d)["security_floor"] == res["floor"]


def test_a_store_that_cannot_be_written_answers_io_error(nodes):
    """A directory where the file should be: it cannot be read, and it cannot be written either."""
    n = nodes("companion_standalone", "fri", seed=98, rtc=RTC)
    os.makedirs(floor_path(n))
    d = Dev(n.start())
    assert d.provision()["status"] == "ok"
    assert status(d)["security_floor"] is None
    r = recover(d, 4)
    assert (r["status"], r.get("error")) == ("failed", "io-error"), r
    assert floor_entries(d) == []


@pytest.mark.parametrize("kind", ["repeater", "room_server"])
def test_a_server_recovers_on_a_signed_request(nodes, kind):
    n = nodes(kind, "frp", seed=99, rtc=RTC)
    tear(n)
    s = Srv(n.start())
    assert s.provision()["status"] == "ok"
    r = s.i.request(OP, {})
    assert (r["status"], r.get("error")) == ("refused", "unauthenticated"), r
    res = recovered(s.send(wrap(s.node_key, OP, {}, job=2)))
    assert res["source"] == "compiled" and res["torn_slots"] == 1, res
    assert s.i.request("update.status")["result"]["security_floor"] == res["floor"]
    got = [e for e in s.i.request("audit.list")["result"]["entries"] if e["event"] == "floor-recover"]
    assert len(got) == 1 and got[0]["what"] == "compiled:%d" % res["floor"], got
