"""The device interface over LoRa, point to point (docs/contract/LORA_MANAGEMENT.md), on the simulated Companion, Repeater and
Room server. A second Companion is the manager's radio: rf.request sends the signed bytes and the rf stream brings the reply back,
so both ends run the real firmware over the simulated channel."""
import hashlib
import json
import sys
import os
import time

import pytest

from sim.harness import CompanionClient

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_iface  # noqa: E402
import mecon_schema  # noqa: E402
from test_deployment_authority import SECRET, Dev, RTC, apply_name, provision_args, update_args, wrap  # noqa: E402
from test_deployment_authority_server import Srv  # noqa: E402
from test_provenance import verifies  # noqa: E402

KINDS = ["companion_standalone", "repeater", "room_server"]
FAST = "869.525,250,7,5"   # the 10% band and short packets: the default's 1% would hold most of a message for many minutes


def rf_request(i, args, timeout=300.0):
    """rf.request, tried again while the relay's duty window cannot take the whole message (busy, error duty, wait_s): a node just
    booted has the hour's window seeded full. Anything else is returned as it is."""
    end = time.time() + timeout
    while True:
        r = i.request("rf.request", args)
        if r["status"] != "busy" or r.get("error") != "duty" or time.time() > end:
            return r
        assert r["result"]["wait_s"] >= 1, r
        time.sleep(0.5)


class Radio:
    """The manager's Companion."""

    def __init__(self, nodes, ether, target, extra=None):
        name = "mgr" + target
        ether.set_link(name, target)
        n = nodes("companion_standalone", name, seed=7, rtc=RTC, ether_path=ether.path, extra=extra).start()
        c = CompanionClient(n)
        c.app_start()
        assert c.cli("set radio " + FAST).startswith("OK")
        c.close()
        n.restart()
        self.c = CompanionClient(n)
        self.c.app_start()
        self.i = mecon_iface.IfaceClient(self.c._send, self.c._read_frame)
        r = self.i.request("sub.start", {"stream": "rf", "lifetime_s": 300})
        assert r["status"] == "ok", r

    def send(self, to, message, timeout=45.0, slot=None, xid=None):
        """The message as text to node key `to`; the reply as a parsed message, with .raw, or None. With a slot, on that channel;
        with an xid, re-sent under that number. The xid used is kept in .last_xid."""
        text = message if isinstance(message, str) else json.dumps(message, separators=(",", ":"))
        args = {"to": to, "message": text}
        if slot is not None:
            args["slot"] = slot
        if xid is not None:
            args["xid"] = xid
        r = rf_request(self.i, args)
        assert r["status"] == "ok", r
        assert not mecon_schema.check(r["result"], mecon_schema.load("rf.request.result.json")), r
        xid = r["result"]["xid"]
        self.last_xid = xid
        sender = to if slot is None else to[:16]
        end = time.time() + timeout
        while time.time() < end:
            for e in list(self.i.events):   # a reply may have come while the request above was being answered
                if e.get("ev") == "rf":
                    problems = mecon_schema.check(e["data"], mecon_schema.load("event.rf.json"))
                    assert not problems, (problems, e)
                if e.get("ev") == "rf" and e["data"]["from"] == sender and e["data"].get("xid") == xid:
                    self.i.events.remove(e)
                    return Reply(e["data"]["message"])
            m = self.i.read_message(0.5)
            if m and "ev" in m:
                self.i.events.append(m)
        return None


class Reply(dict):
    def __init__(self, raw):
        super().__init__(json.loads(raw))
        self.raw = raw


def target(nodes, ether, kind, name, seed=31, extra=None):
    n = nodes(kind, name, seed=seed, rtc=RTC, ether_path=ether.path, extra=extra).start()
    d = Dev(n) if kind == "companion_standalone" else Srv(n)
    line = d.c.cli if kind == "companion_standalone" else d.cli.command
    assert line("set radio " + FAST).startswith("OK")
    d.reboot()
    return d


def enrolled(nodes, ether, kind, name):
    d = target(nodes, ether, kind, name)
    assert d.provision()["status"] == "ok"
    return d, Radio(nodes, ether, name)


@pytest.mark.parametrize("kind", KINDS)
def test_a_signed_request_runs_once_and_its_signed_result_comes_back(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "lt" + kind[:2])
    w = wrap(d.node_key, "config.apply", apply_name("OverLora"), job=1)
    r = m.send(d.node_key, w)
    assert r and r["status"] == "ok", r
    assert verifies(r.raw, d.node_key, "result"), "signed like every result, so the radio in between cannot change it"
    assert r["op"] == "config.apply" and r["job_id"] == 1, r
    assert d.i.request("status.get")["status"] == "ok"
    assert "OverLora" in d.name(), d.name()
    again = m.send(d.node_key, w)
    assert again and again["status"] == "ok" and again["result"] == r["result"], "the stored result, not a second run: %s" % again
    assert d.i.request("deployment.get")["result"]["members"][0]["mark"] == 1, "nothing ran twice"
    assert d.i.request("status.get")["result"]["lora"]["frames"] >= 5, "the link counts what it heard"


def test_a_retry_under_the_same_number_is_answered_again_point_to_point(ether, nodes):
    # Issue #689: the stored result under the same xid is the same answer; without a trailer it would be the same packet,
    # and the manager's own radio, which heard the first, would drop it as already seen.
    d, m = enrolled(nodes, ether, "repeater", "lrx")
    w = wrap(d.node_key, "config.apply", apply_name("Twice"), job=1)
    first = m.send(d.node_key, w)
    assert first and first["status"] == "ok", first
    again = m.send(d.node_key, w, xid=m.last_xid)
    assert again is not None, "a retry under the same number must be answered"
    assert again["status"] == "ok" and again["result"] == first["result"], again
    third = m.send(d.node_key, w, xid=m.last_xid)
    assert third is not None and third["result"] == first["result"], "and so must the next one: %s" % third
    assert d.i.request("deployment.get")["result"]["members"][0]["mark"] == 1, "nothing ran twice"


@pytest.mark.parametrize("kind", ["repeater"])
def test_an_unsigned_request_runs_nothing_and_a_read_is_signed(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "lu" + kind[:2])
    r = m.send(d.node_key, {"v": 1, "id": "u1", "op": "config.apply", "args": apply_name("NotThis")})
    assert r and r["status"] == "refused" and r["error"] == "unauthenticated", r
    assert "NotThis" not in d.name()
    r = m.send(d.node_key, wrap(d.node_key, "status.get", {}, job=None, rid="s1"))
    assert r and r["status"] == "ok" and verifies(r.raw, d.node_key, "result"), r


@pytest.mark.parametrize("kind", KINDS)
def test_an_operation_this_link_does_not_carry_is_unknown_here(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "lk" + kind[:2])
    r = m.send(d.node_key, wrap(d.node_key, "channel.remove", {"slot": 1}, job=1))
    assert r and r["status"] == "unknown-op", "never over LoRa without a flag, whatever the signature: %s" % r
    r = m.send(d.node_key, wrap(d.node_key, "identity.rotate", {}, job=2))
    assert r and r["status"] == "refused", "a sensitive one needs a nonce, which this link never gives: %s" % r
    assert d.i.request("hello")["result"]["node_key"] == d.node_key


def test_unverified_answers_stay_within_their_budget(ether, nodes):
    d, m = enrolled(nodes, ether, "repeater", "lb")
    assert m.send(d.node_key, wrap(d.node_key, "status.get", {}, job=None, rid="s0")), "the window's boot seed is past"

    def seen():
        """The answers that reached the manager, and the requests the target left without one."""
        dropped = d.i.request("status.get")["result"]["lora"]["dropped_budget"]
        return sum(1 for e in m.i.events if e.get("ev") == "rf" and '"status":"refused"' in e["data"]["message"]), dropped

    assert seen() == (0, 0)
    t0 = d.i.request("status.get")["result"]["uptime_s"]
    for i in range(7):   # a burst from one sender: the budget is shared, so more keys would change nothing
        assert rf_request(m.i, {"to": d.node_key, "message": json.dumps({"v": 1, "id": "u%d" % i, "op": "status.get"})})["status"] == "ok"
        time.sleep(1.0)
    end = time.time() + 60   # ends when all seven are accounted for; the 60 s only end a run that lost one
    while sum(seen()) < 7 and time.time() < end:
        msg = m.i.read_message(0.5)
        if msg and "ev" in msg:
            m.i.events.append(msg)
    answered, dropped = seen()
    # The budget is four, and one more for each 15 s of the target's own time (a loaded host makes the test longer).
    took = d.i.request("status.get")["result"]["uptime_s"] - t0 + 1
    print("%d answered, %d dropped in %d s of the target's time" % (answered, dropped, took))
    assert answered + dropped == 7, (answered, dropped)
    assert 4 <= answered <= 4 + took // 15, "4 a minute, whatever is asked: %d in %d s" % (answered, took)


def test_a_request_for_another_node_is_refused(ether, nodes):
    d, m = enrolled(nodes, ether, "repeater", "lw")
    r = m.send(d.node_key, wrap("ab" * 32, "config.apply", apply_name("Wrong"), job=1))
    assert r and r["status"] == "refused" and r["error"] == "wrong_device", r
    assert "Wrong" not in d.name()


def test_hello_over_lora_offers_only_what_this_link_carries(ether, nodes):
    d, m = enrolled(nodes, ether, "repeater", "lh")
    caps, cursor, n = [], None, 0
    while n < 6:
        r = m.send(d.node_key, wrap(d.node_key, "hello", {} if cursor is None else {"cursor": cursor}, job=None, rid="h%d" % n))
        assert r and r["status"] == "ok", r
        # each page within the LoRa budget (700 bytes of result), so a longer list pages instead of outgrowing a reply
        assert len(json.dumps(r["result"], separators=(",", ":"))) <= 720, len(json.dumps(r["result"]))
        caps += r["result"]["capabilities"]
        cursor, n = r["result"].get("next"), n + 1
        if cursor is None:
            break
    assert cursor is None, "the pages end"
    assert "config.apply" in caps and "identity.rotate" not in caps and not [c for c in caps if c.startswith("stream.")], caps
    # not an operation but what the target takes: a manager offering an update over LoRa reads it here
    assert "update.lora.deflate" in caps and "update.chunk" not in caps, caps


def test_a_native_login_on_the_same_datagram_type_still_works(ether, nodes):
    d, m = enrolled(nodes, ether, "repeater", "ln")
    assert d.i.request("status.get")["status"] == "ok"
    # a marker-free anonymous request is a password, as ever: refused here, and not read as a management frame
    assert m.c.cli("get name") is not None


# ------------------------------------------------------------------ the management channel

KEY = bytes(range(0x10, 0x20))
CH = 1


def on_channel(nodes, ether, kind, name):
    """Bound to the management channel, then enrolled; the manager's radio holds the same channel in slot CH."""
    d = target(nodes, ether, kind, name)
    slot = 1 if kind == "companion_standalone" else 0
    assert d.i.request("channel.put", {"slot": slot, "name": "ops", "secret": KEY.hex()})["status"] == "ok"
    assert d.i.request("mgmt.channel.bind", {"slot": slot})["status"] == "ok"
    assert d.provision()["status"] == "ok"
    m = Radio(nodes, ether, name)
    assert m.i.request("channel.put", {"slot": CH, "name": "ops", "secret": KEY.hex()})["status"] == "ok"
    return d, m


@pytest.mark.parametrize("kind", KINDS)
def test_a_signed_request_runs_over_the_channel_with_the_same_result(ether, nodes, kind):
    d, m = on_channel(nodes, ether, kind, "ct" + kind[:2])
    r = m.send(d.node_key, wrap(d.node_key, "config.apply", apply_name("OnChannel"), job=1), slot=CH)
    assert r and r["status"] == "ok", r
    assert verifies(r.raw, d.node_key, "result")
    assert "OnChannel" in d.name()
    again = m.send(d.node_key, wrap(d.node_key, "config.apply", apply_name("OnChannel"), job=1))
    assert again and again["status"] == "ok" and again["result"] == r["result"], "a retry on the other path runs nothing: %s" % again


def test_a_retry_under_the_same_number_fills_a_gap_on_the_channel(ether, nodes):
    frames = 5   # that the request below takes
    d, m = on_channel(nodes, ether, "repeater", "cg")
    text = json.dumps(wrap(d.node_key, "config.apply", apply_name("Filled"), job=1), separators=(",", ":"))
    args = {"to": d.node_key, "message": text, "slot": CH}

    def send(lost, **more):
        """One sending of the request, which loses the frames numbered in `lost`; back when its last frame has ended."""
        before = len(ether.tx_log)
        ether.lose("mgrcg", "cg", lost)
        q = rf_request(m.i, dict(args, **more))
        assert q["status"] == "ok", q
        end = time.time() + 120
        while len([t for t in ether.tx_log[before:] if t.src == "mgrcg"]) < frames:
            assert time.time() < end, "the relay did not send the whole request"
            time.sleep(0.05)
        assert ether.wait_quiet(1.0)
        return q["result"]["xid"]

    # Each sending alone has a gap; the two together have every frame. The one that completes the request is the last of the
    # second sending, so the reply does not meet a frame of it on the air.
    xid = send([1, frames - 1])
    assert "Filled" not in d.name(), "a request with a gap does not run"
    assert send([0, 2], xid=xid) == xid
    res = None
    end = time.time() + 60
    while time.time() < end and not res:
        msg = m.i.read_message(0.5)
        if msg and msg.get("ev") == "rf" and msg["data"].get("xid") == xid:
            res = json.loads(msg["data"]["message"])
    assert res and res["status"] == "ok", res
    assert "Filled" in d.name()


def test_the_channel_refuses_what_its_members_could_read_and_says_nothing_unverified(ether, nodes):
    d, m = on_channel(nodes, ether, "repeater", "cr")
    r = m.send(d.node_key, wrap(d.node_key, "status.get", {}, job=None, rid="s1"), slot=CH)
    assert r and r["status"] == "unknown-op", "a read reveals state to every member: %s" % r
    assert m.send(d.node_key, {"v": 1, "id": "u1", "op": "status.get"}, slot=CH, timeout=8.0) is None, "never answered"
    assert m.send(d.node_key, wrap("ab" * 32, "config.apply", apply_name("No"), job=2), slot=CH, timeout=8.0) is None, "nor a wrong target"
    assert "No" != d.name()[2:]


@pytest.mark.parametrize("kind", ["companion_standalone", "repeater"])
def test_a_device_takes_only_its_bound_channel(ether, nodes, kind):
    d = target(nodes, ether, kind, "cu" + kind[:2])
    slot = 1 if kind == "companion_standalone" else 0
    # it holds the key, as an ordinary channel: without the binding that takes nothing
    assert d.i.request("channel.put", {"slot": slot, "name": "ops", "secret": KEY.hex()})["status"] == "ok"
    assert d.provision()["status"] == "ok"
    m = Radio(nodes, ether, "cu" + kind[:2])
    assert m.i.request("channel.put", {"slot": CH, "name": "ops", "secret": KEY.hex()})["status"] == "ok"
    r = m.send(d.node_key, wrap(d.node_key, "config.apply", apply_name("NoBinding"), job=1), slot=CH, timeout=25.0)
    assert r is None, "no binding: not read at all: %s" % r
    assert "NoBinding" not in d.name()


def test_an_unbind_takes_effect_at_once(ether, nodes):
    d, m = on_channel(nodes, ether, "repeater", "cb")
    r = m.send(d.node_key, wrap(d.node_key, "config.apply", apply_name("Bound"), job=1), slot=CH)
    assert r and r["status"] == "ok", r
    r = d.send(wrap(d.node_key, "mgmt.channel.unbind", {"confirm": {"within_s": 60}}, job=2))
    assert r["status"] == "ok", r
    assert d.send(wrap(d.node_key, "job.confirm", {"job": r["result"]["job"]}, job=3))["status"] == "ok"
    time.sleep(1)
    r = m.send(d.node_key, wrap(d.node_key, "config.apply", apply_name("Unbound"), job=4), slot=CH, timeout=10.0)
    assert r is None, "no longer bound: not read: %s" % r
    assert "Unbound" not in d.name()


def test_only_the_addressed_node_answers_on_the_channel(ether, nodes):
    d, m = on_channel(nodes, ether, "repeater", "cn")
    other = target(nodes, ether, "repeater", "co", seed=33)
    ether.set_link("mgrcn", "co")
    ether.set_link("cn", "co")
    assert other.i.request("channel.put", {"slot": 0, "name": "ops", "secret": KEY.hex()})["status"] == "ok"
    assert other.i.request("mgmt.channel.bind", {"slot": 0})["status"] == "ok"
    assert other.provision()["status"] == "ok"
    msg = wrap(d.node_key, "config.apply", apply_name("JustOne"), job=1)
    r = m.send(d.node_key, msg, slot=CH)
    if r is None:
        # The request goes in parts, back to back, and `co` repeats each part it hears. Its repeat can start in the same
        # instant as the manager's next part (51 us apart in one CI run, too soon for listen-before-talk to see it): both
        # collide at `cn`, and `co`, transmitting, misses that part too, so `cn` never has the whole request and never
        # answers. A manager fills the gap with a retry under the same number (the test above), once the channel is quiet.
        assert ether.wait_quiet(), "the channel never went quiet"
        r = m.send(d.node_key, msg, slot=CH, xid=m.last_xid)
    assert r and r["status"] == "ok", r
    time.sleep(2)
    assert "JustOne" in d.name() and "JustOne" not in other.name()
    # it may repeat what it hears, as any repeater does (a hop in the path), and starts nothing of its own on the channel
    own = [t for t in ether.tx_of("co") if (t.data[0] >> 2) & 15 == 6 and t.data[1] & 63 == 0]
    assert not own, "only the addressed node answers: %d" % len(own)


# ------------------------------------------------------------------ compact reports and standing instructions

import base64  # noqa: E402

import mecon_report  # noqa: E402
from sim import ed25519_ref  # noqa: E402


def next_report(m, timeout=30.0, after=None):
    """The next compact report the manager hears. `after`: the report.now answer it follows; one held for airtime
    (duty_held) is sent on the device's clock when room comes, so the wait grows by its estimate."""
    if after and (after.get("result") or {}).get("duty_held"):
        timeout += after["result"]["wait_s"]
    end = time.time() + timeout
    renew = 0
    while time.time() < end:
        if time.time() > renew:   # a scaled clock runs a subscription's lifetime out quickly
            assert m.i.request("sub.start", {"stream": "rf", "lifetime_s": 600})["status"] == "ok"
            renew = time.time() + 5
        for e in list(m.i.events):
            if e.get("ev") == "rf" and "report" in e["data"]:
                m.i.events.remove(e)
                assert not mecon_schema.check(e["data"], mecon_schema.load("event.rf.json")), e
                return e["data"]
        msg = m.i.read_message(0.5)
        if msg and "ev" in msg:
            m.i.events.append(msg)
    return None


def checked(report, key):
    raw = base64.b64decode(report["report"])
    out, signed, sig = mecon_report.decode(raw)
    assert ed25519_ref.verify(bytes.fromhex(key), signed, sig), "signed by the device, so any radio or member in between cannot change it"
    return out


def radio_key(m):
    return m.i.request("hello")["result"]["node_key"]


@pytest.mark.parametrize("kind", KINDS)
def test_a_report_now_reaches_the_manager_signed_with_what_was_asked(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "rp" + kind[:2])
    r = m.send(d.node_key, wrap(d.node_key, "report.now", {"fields": ["health", "radio"], "to": radio_key(m)}, job=1))
    assert r and r["status"] == "ok", r
    got = next_report(m, after=r)
    assert got and got["from"] == d.node_key, got
    out = checked(got, d.node_key)
    assert out["health"]["uptime_s"] > 0 and out["radio"]["rx"] > 0, out
    # Soon after a boot the duty window may have no room yet: then the answer says so, carries no seq, and the report follows.
    if r["result"]["duty_held"]:
        assert "seq" not in r["result"] and r["result"]["wait_s"] >= 1, r
    else:
        assert out["seq"] == r["result"]["seq"], (out, r)
    assert "location" not in out
    r2 = m.send(d.node_key, wrap(d.node_key, "report.now", {"fields": ["health"], "to": radio_key(m)}, job=2))
    assert r2 and r2["status"] == "busy" and r2["error"] == "rate-limited", r2


def test_a_field_the_board_lacks_is_an_answer(ether, nodes):
    d, m = on_channel(nodes, ether, "repeater", "rq")
    r = d.send(wrap(d.node_key, "report.now", {"fields": ["location"], "to": radio_key(m)}, job=1))
    assert r["status"] == "failed" and r["error"] == "unsupported-field", "no receiver here: never a made-up zero: %s" % r
    r = d.send(wrap(d.node_key, "report.now", {"fields": ["nope"], "to": radio_key(m)}, job=2))
    assert r["status"] == "invalid", r


def test_location_goes_point_to_point_and_never_on_a_channel(ether, nodes):
    n = nodes("repeater", "rl", seed=31, rtc=RTC, ether_path=ether.path)
    with open(n.dir + ".gps", "w") as f:
        f.write("fix 59913900 10752200 23456 9 4\n")
    n.start()
    d = Srv(n)
    assert d.cli.command("set radio " + FAST).startswith("OK")
    d.reboot()
    assert d.i.request("channel.put", {"slot": 0, "name": "ops", "secret": KEY.hex()})["status"] == "ok"
    assert d.i.request("mgmt.channel.bind", {"slot": 0})["status"] == "ok"
    assert d.provision()["status"] == "ok"
    m = Radio(nodes, ether, "rl")
    key = radio_key(m)
    r = d.send(wrap(d.node_key, "report.now", {"fields": ["location"], "slot": 0, "to": key}, job=1))
    assert r["status"] == "refused" and r["error"] == "private", r
    r = d.send(wrap(d.node_key, "report.now", {"fields": ["location"], "to": key}, job=2))
    assert r["status"] == "ok", r
    got = next_report(m, after=r)
    assert got and checked(got, d.node_key)["location"] == {"fix": True, "sats": 9, "lat_e6": 59913900, "lon_e6": 10752200, "alt_m": 23, "age_s": 4}, got
    r = d.send(wrap(d.node_key, "standing.put", {"id": "l", "fields": ["location"], "every_s": 3600, "slot": 0}, job=3))
    assert r["status"] == "refused" and r["error"] == "private", "nor as a standing instruction: %s" % r


def test_a_report_on_the_channel_names_its_sender(ether, nodes):
    d, m = on_channel(nodes, ether, "repeater", "rc")
    r = m.send(d.node_key, wrap(d.node_key, "report.now", {"fields": ["health"], "slot": 0, "to": radio_key(m)}, job=1), slot=CH)
    assert r and r["status"] == "ok", r
    got = next_report(m, after=r)
    assert got and got["from"] == d.node_key[:16], got
    assert checked(got, d.node_key)["health"]["uptime_s"] > 0


@pytest.mark.timescale(60)
@pytest.mark.parametrize("kind", ["repeater", "companion_standalone", "room_server"])
def test_a_standing_instruction_runs_keeps_across_a_reboot_and_can_be_removed(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "st" + kind[:2])
    key = radio_key(m)
    r = d.send(wrap(d.node_key, "standing.put", {"id": "h1", "fields": ["health"], "every_s": 900, "to": key}, job=1))
    assert r["status"] == "ok", r
    got = next_report(m, timeout=40)
    assert got, "the first one, a period from now"
    assert checked(got, d.node_key)["health"]["uptime_s"] >= 800
    listed = d.i.request("standing.list")["result"]["instructions"]
    assert listed[0]["id"] == "h1" and listed[0]["runs"] >= 1 and listed[0]["every_s"] == 900, listed
    d.reboot()
    assert d.i.request("standing.list")["result"]["instructions"][0]["id"] == "h1", "kept across a boot"
    assert next_report(m, timeout=40), "and it runs on"
    r = d.send(wrap(d.node_key, "standing.remove", {"id": "h1"}, job=d.i.request("deployment.get")["result"]["members"][0]["mark"] + 1))
    assert r["status"] == "ok", r
    assert d.i.request("standing.list")["result"]["instructions"] == []
    m.i.events.clear()
    assert next_report(m, timeout=25) is None, "removed: no more"


@pytest.mark.timescale(60)
@pytest.mark.parametrize("kind", ["repeater", "companion_standalone"])
def test_a_run_with_no_airtime_is_skipped_counted_and_sends_nothing(ether, nodes, kind):
    # 869.55 MHz at 250 kHz: a 0.1 % band, 3.6 s an hour, and a boot starts with the hour full. At SF11 a report needs about
    # 2 s, so the first period ends with too little room, and the second or third with enough.
    name = "skp" + kind[:2]
    n = nodes(kind, name, seed=31, rtc=RTC, ether_path=ether.path).start()
    d = Dev(n) if kind == "companion_standalone" else Srv(n)
    line = d.c.cli if kind == "companion_standalone" else d.cli.command
    assert line("set radio 869.55,250,11,5").startswith("OK")
    d.reboot()
    r = d.i.request("standing.put", {"id": "h", "fields": ["health"], "every_s": 900, "to": "ab" * 32})
    assert r["status"] == "ok", r
    end = time.time() + 30   # 30 minutes at this scale: a period, and the five minutes it waits
    s = None
    while time.time() < end:
        s = d.i.request("standing.list")["result"]["instructions"][0]
        if s["skipped"]:
            break
        time.sleep(0.5)
    assert s["skipped"] == 1 and s["runs"] == 0 and s["failed"] == 0, s
    reports = lambda: [t for t in ether.tx_of(name) if (t.data[0] >> 2) & 15 == 7]   # an anonymous datagram: a boot's advert is not one
    assert not reports(), "skipped: nothing went on the air"
    end = time.time() + 60
    while time.time() < end and not s["runs"]:
        s = d.i.request("standing.list")["result"]["instructions"][0]
        time.sleep(0.5)
    assert s["runs"] >= 1 and s["failed"] == 0, "room came back, and it runs: %s" % s
    assert reports(), "and that one did go"


ONE_PERCENT = "868.3,125,10,5"   # a 1 % band, 36 s an hour; at SF10 a report needs over a second, so a boot's full window holds it minutes


def anonymous_datagrams(ether, name):
    return [t for t in ether.tx_of(name) if (t.data[0] >> 2) & 15 == 7]   # a report; a boot's advert is not one


def test_a_companion_relay_with_a_full_duty_window_answers_busy_and_queues_nothing_then_carries_the_request(ether, nodes):
    d, m = enrolled(nodes, ether, "repeater", "cb")   # the manager's Companion has just booted: its window is seeded full
    msg = json.dumps(wrap(d.node_key, "status.get", job=None, rid="busy-1"), separators=(",", ":"))
    args = {"to": d.node_key, "message": msg}
    r = m.i.request("rf.request", args)
    assert r["status"] == "busy" and r["error"] == "duty" and r["result"]["wait_s"] >= 1, r
    time.sleep(1)
    assert not anonymous_datagrams(ether, "mgrcb"), "nothing queued, so nothing sent"
    again = m.i.request("rf.request", args)
    assert again["status"] == "busy" and again["error"] == "duty", "and nothing kept: it is not refused as rf-busy: %s" % again
    reply = m.send(d.node_key, msg)   # tries again until the window has room
    assert reply and reply["status"] == "ok", reply


@pytest.mark.timescale(10)
@pytest.mark.parametrize("kind", ["repeater", "companion_standalone"])
def test_a_report_now_after_a_boot_is_held_for_airtime_unnumbered_and_sent_when_room_comes(ether, nodes, kind):
    name = "rh" + kind[:2]
    n = nodes(kind, name, seed=31, rtc=RTC, ether_path=ether.path).start()
    d = Dev(n) if kind == "companion_standalone" else Srv(n)
    line = d.c.cli if kind == "companion_standalone" else d.cli.command
    assert line("set radio " + ONE_PERCENT).startswith("OK")
    d.reboot()   # the hour's window starts full
    r = d.i.request("report.now", {"fields": ["health"], "to": "ab" * 32})
    assert r["status"] == "ok", r
    res = r["result"]
    assert res["duty_held"] is True and "seq" not in res, "held, not a plain OK, and nothing numbered yet: %s" % r
    assert 30 <= res["wait_s"] <= 600, "the estimate: some bins of the seeded hour must age out first: %s" % r
    assert not mecon_schema.check(res, mecon_schema.load("report.now.result.json")), res
    listed = d.i.request("standing.list")["result"]
    assert listed["report_now_held"] is True and listed["report_now_expired"] == 0, listed
    assert not mecon_schema.check(listed, mecon_schema.load("standing.list.result.json")), listed
    assert not anonymous_datagrams(ether, name), "nothing handed to the radio while there is no room"
    end = time.time() + 65   # ten minutes at this scale: the bound
    while time.time() < end and d.i.request("standing.list")["result"]["report_now_held"]:
        time.sleep(0.5)
    listed = d.i.request("standing.list")["result"]
    assert not listed["report_now_held"] and listed["report_now_expired"] == 0, "room came within the bound: %s" % listed
    end = time.time() + 10
    while time.time() < end and not anonymous_datagrams(ether, name):
        time.sleep(0.2)
    assert len(anonymous_datagrams(ether, name)) == 1, "and it went, once"


@pytest.mark.timescale(10)
@pytest.mark.parametrize("kind", ["repeater", "companion_standalone"])
def test_a_report_now_with_room_goes_at_once_with_its_seq(ether, nodes, kind):
    name = "rw" + kind[:2]
    d = target(nodes, ether, kind, name)   # the 10 % band: a minute after a boot there is room for a report
    time.sleep(6)
    r = d.i.request("report.now", {"fields": ["health"], "to": "ab" * 32})
    assert r["status"] == "ok" and r["result"]["duty_held"] is False and r["result"]["seq"] >= 1, r
    assert not mecon_schema.check(r["result"], mecon_schema.load("report.now.result.json")), r
    end = time.time() + 5
    while time.time() < end and not anonymous_datagrams(ether, name):
        time.sleep(0.2)
    assert anonymous_datagrams(ether, name), "it went"
    listed = d.i.request("standing.list")["result"]
    assert not listed["report_now_held"] and listed["report_now_expired"] == 0, listed
    from test_telemetry_streams import check as check_event, first_event  # noqa: E402
    radio = check_event(first_event(d.i, "radio"), "radio")
    assert radio["report_now_expired"] == 0, "the radio stream counts held report.now requests dropped unsent: %s" % radio


@pytest.mark.timescale(10)
@pytest.mark.parametrize("kind", ["repeater", "companion_standalone"])
def test_a_report_now_with_room_answers_the_seq_the_report_carries(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "rs" + kind[:2] + "q")   # the 10 % band: a minute after a boot there is room
    time.sleep(6)
    r = d.send(wrap(d.node_key, "report.now", {"fields": ["health"], "to": radio_key(m)}, job=1))   # enrolled: signed
    assert r["status"] == "ok" and r["result"]["duty_held"] is False, "with room it goes at once, not held: %s" % r
    assert "seq" in r["result"], "a report that went is numbered in the answer, so the caller can match it: %s" % r
    got = next_report(m, after=r)
    assert got and got["from"] == d.node_key, got
    assert checked(got, d.node_key)["seq"] == r["result"]["seq"], "the answer's seq is the one on the air"


def test_standing_bounds(ether, nodes):
    d = target(nodes, ether, "repeater", "sb")
    key = "ab" * 32
    base = {"fields": ["health"], "to": key}
    assert d.i.request("standing.put", dict(base, id="x", every_s=899))["status"] == "invalid", "not under 15 minutes"
    for i in range(4):
        assert d.i.request("standing.put", dict(base, id="i%d" % i, every_s=3600))["status"] == "ok"
    r = d.i.request("standing.put", dict(base, id="i9", every_s=3600))
    assert r["status"] == "busy" and r["error"] == "full", r
    assert d.i.request("standing.put", dict(base, id="i1", every_s=7200))["status"] == "ok", "the same id replaces"
    assert d.i.request("standing.remove", {"id": "nope"})["status"] == "failed"
    assert d.i.request("standing.put", dict(base, id="t", every_s=3600, durable=False))["status"] == "busy", "still full"
    assert d.i.request("standing.remove", {"id": "i0"})["status"] == "ok"
    assert d.i.request("standing.put", dict(base, id="t", every_s=3600, durable=False))["status"] == "ok"
    d.reboot()
    ids = [s["id"] for s in d.i.request("standing.list")["result"]["instructions"]]
    assert "t" not in ids and "i1" in ids, "a temporary instruction ends with the boot: %s" % ids


@pytest.mark.timescale(60)
def test_a_revoked_members_instruction_stops(ether, nodes):
    from test_identity_rotate import revoking_set
    d, m = enrolled(nodes, ether, "repeater", "sr")
    key = radio_key(m)
    r = d.send(wrap(d.node_key, "standing.put", {"id": "h1", "fields": ["health"], "every_s": 900, "to": key}, job=1))
    assert r["status"] == "ok", r
    r = d.i.request("deployment.authority_update", revoking_set())
    assert r["status"] == "ok", r
    assert d.i.request("standing.list")["result"]["instructions"][0]["id"] == "h1", "until it next comes due"
    m.i.events.clear()
    assert next_report(m, timeout=25) is None, "it stops, with its member"
    assert d.i.request("standing.list")["result"]["instructions"] == []


@pytest.mark.parametrize("kind", ["companion_standalone", "repeater_wifi"])
@pytest.mark.parametrize("key", ["wifi.profile.0.pwd", "mqtt.profile.0.pwd"])
def test_a_password_is_refused_over_lora_on_both_paths_and_nothing_is_written(ether, nodes, kind, key):
    d, m = on_channel(nodes, ether, kind, "wo" + kind[:2] + key[:2])
    args = {"set": {key: "not-on-the-air", "name": "NotThisEither"}}
    for job, slot in ((1, None), (2, CH)):
        kw = {"slot": slot} if slot is not None else {}
        r = m.send(d.node_key, wrap(d.node_key, "config.apply", args, job=job), **kw)
        assert r and r["status"] == "refused" and r["error"] == "not-over-lora:" + key, (slot, r)
        assert "NotThisEither" not in d.name(), "nothing in the set is written"
    r = m.send(d.node_key, wrap(d.node_key, "config.apply", apply_name("StillWorks"), job=3), slot=CH)
    assert r and r["status"] == "ok", "a plain key still goes: %s" % r
    assert "StillWorks" in d.name()


@pytest.mark.timescale(100000)
@pytest.mark.parametrize("every_s", [2592000, 2200000])
def test_a_period_past_a_signed_difference_runs_once_a_period(nodes, every_s):
    """Above about 24.8 days a signed difference of milliseconds reads as already due, so it ran on every pass. Here a period
    takes 26 s and 22 s, and nothing runs until it is over."""
    n = nodes("repeater", "lp%d" % (every_s // 100000), seed=31, rtc=RTC).start()
    d = Srv(n)
    assert d.provision()["status"] == "ok"
    r = d.send(wrap(d.node_key, "standing.put", {"id": "long", "fields": ["health"], "every_s": every_s, "to": "ab" * 32}, job=1))
    assert r["status"] == "ok", r

    def count():
        s = d.i.request("standing.list")["result"]["instructions"][0]
        return s["runs"] + s["failed"]

    time.sleep(every_s / 100000.0 * 0.7)
    assert count() == 0, "nothing within the period: %d" % count()
    time.sleep(every_s / 100000.0 * 0.6)
    assert count() == 1, "once, when it is over: %d" % count()


def test_a_companion_reports_only_on_its_bound_channel(ether, nodes):
    d, m = on_channel(nodes, ether, "companion_standalone", "cbc")
    r = d.send(wrap(d.node_key, "report.now", {"fields": ["health"], "slot": 0}, job=1))
    assert (r["status"], r.get("error")) == ("busy", "not-sent"), "slot 0 is Public: %s" % r
    r = d.send(wrap(d.node_key, "report.now", {"fields": ["health"], "slot": 1}, job=2))
    assert r["status"] == "ok", "slot 1 is the bound one: %s" % r


OTHER = bytes(range(0x40, 0x50))


@pytest.mark.timescale(60)   # a period of 15 minutes in 15 s
def test_a_companion_standing_report_on_another_channel_never_goes_on_the_air(ether, nodes):
    # report.now answers not-sent before any send; a standing instruction is stored as asked, and its runs go to the
    # report sender, which alone keeps a Companion's reports on its bound channel.
    d = target(nodes, ether, "companion_standalone", "cso")
    assert d.i.request("channel.put", {"slot": 1, "name": "ops", "secret": KEY.hex()})["status"] == "ok"
    assert d.i.request("channel.put", {"slot": 2, "name": "other", "secret": OTHER.hex()})["status"] == "ok"
    assert d.i.request("mgmt.channel.bind", {"slot": 1})["status"] == "ok"
    assert d.provision()["status"] == "ok"
    for job, (sid, slot) in enumerate((("bound", 1), ("other", 2)), start=1):   # enrolled: signed
        r = d.send(wrap(d.node_key, "standing.put", {"id": sid, "fields": ["health"], "every_s": 900, "slot": slot}, job=job))
        assert r["status"] == "ok", r
    end = time.time() + 60
    runs = {}
    while time.time() < end:
        runs = {s["id"]: s for s in d.i.request("standing.list")["result"]["instructions"]}
        if all(s["runs"] + s["failed"] >= 1 for s in runs.values()):
            break
        time.sleep(0.5)
    hash_of = lambda key: hashlib.sha256(key).digest()[0]
    own_now = lambda: [t for t in ether.tx_of("cso") if (t.data[0] >> 2) & 15 == 6 and t.data[1] & 63 == 0]   # its own group datagrams
    assert runs["bound"]["runs"] >= 1, "the bound channel's instruction runs: %s" % runs
    # A run counts when the report is handed to the radio queue; just after a boot the duty window is seeded full, so the
    # packet itself can wait there for airtime. Wait for it on the channel rather than reading the channel at once.
    end = time.time() + 60
    while time.time() < end and not [t for t in own_now() if t.data[2] == hash_of(KEY)]:
        time.sleep(0.5)
    own = own_now()
    assert [t for t in own if t.data[2] == hash_of(KEY)], "the bound channel's report is on the air (the check sees it)"
    assert not [t for t in own if t.data[2] == hash_of(OTHER)], "nothing on the other channel"
    assert runs["other"]["runs"] == 0 and runs["other"]["failed"] >= 1, "the other channel's run is refused: %s" % runs


@pytest.mark.timescale(10)   # the first answer after a boot waits for the duty window (docs/SIMULATION.md)
@pytest.mark.parametrize("kind", KINDS)
def test_a_signature_changes_the_posture_over_lora(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "ps" + kind[:2])
    r = d.send(wrap(d.node_key, "deployment.set_unlock", {"unlock_secret": SECRET}, job=1, nonce=d.nonce()))
    assert r["status"] == "ok", r
    job = 2
    for want in ("hardened", "normal"):
        r = m.send(d.node_key, wrap(d.node_key, "posture.set", {"posture": want}, job=job), timeout=100)   # the first answer after a boot is slow
        assert r and r["status"] == "ok" and r["result"] == {"posture": want}, (want, r)
        assert d.n.wait_exit(90) == 75, "a change reboots the device, once the answer has gone out"
        d.n.start()
        d.attach()
        got = d.send(wrap(d.node_key, "status.get", job=None, rid="post-%s" % want))
        assert got["result"]["posture"] == want, got
        job = d.i.request("deployment.get")["result"]["members"][0]["mark"] + 1


@pytest.mark.timescale(10)   # the first answer after a boot waits for the duty window (docs/SIMULATION.md)
@pytest.mark.parametrize("kind", KINDS)
def test_a_signed_reboot_goes_over_lora_answers_first_then_reboots(ether, nodes, kind):
    # #800: a board whose own network is down is rebooted through a neighbour's radio, not by a posture change.
    d, m = enrolled(nodes, ether, kind, "rb" + kind[:2])
    r = m.send(d.node_key, wrap(d.node_key, "device.reboot", job=1), timeout=100)   # the first answer after a boot is slow
    assert r and r["status"] == "ok" and r["result"] == {}, r
    assert verifies(r.raw, d.node_key, "result"), "signed like every result"
    assert d.n.wait_exit(90) == 75, "the device reboots, once the answer has gone out"
    d.n.start()
    d.attach()
    got = d.send(wrap(d.node_key, "status.get", job=None, rid="post-reboot"))
    assert got["result"]["uptime_s"] < 60, "a fresh boot: %s" % got["result"]["uptime_s"]
    assert d.i.request("deployment.get")["result"]["members"][0]["mark"] == 1 + 256, "the job counted once, and the boot's step"


@pytest.mark.timescale(10)
def test_a_signed_reboot_goes_over_the_channel(ether, nodes):
    d, m = on_channel(nodes, ether, "repeater", "rbc")
    r = m.send(d.node_key, wrap(d.node_key, "device.reboot", job=1), slot=CH, timeout=100)
    assert r and r["status"] == "ok" and r["result"] == {}, r
    assert d.n.wait_exit(90) == 75, "the addressed device reboots, once the answer has gone out"


@pytest.mark.timescale(10)   # 60 s of LoRa reboot delay in 6 s: a reboot that ran would have happened within the wait below
def test_an_unsigned_reboot_over_lora_runs_nothing(ether, nodes):
    d, m = enrolled(nodes, ether, "repeater", "rbu")
    r = m.send(d.node_key, {"v": 1, "id": "u1", "op": "device.reboot"})
    assert r and r["status"] == "refused", r
    time.sleep(8)
    assert d.n.proc.poll() is None, "still running"
    assert d.i.request("deployment.get")["result"]["members"][0]["mark"] == 0, "nothing ran"


@pytest.mark.parametrize("kind", ["repeater", "companion_standalone"])
def test_only_a_request_that_can_change_the_binding_reads_it_from_flash(ether, nodes, kind):
    # About 0.9 s on an ESP32, before the answer goes: v0.2.0 did this after every request, and each took a second.
    d = target(nodes, ether, kind, "br" + kind[:2])
    reads = lambda: d.i.request("status.get")["result"]["lora"]["binding_reads"]
    time.sleep(0.5)   # the first read, on the first pass
    before = reads()
    for op in ("status.get", "hello", "config.schema", "channel.list", "deployment.get", "job.list") * 2:
        assert d.i.request(op)["status"] == "ok", op
    assert reads() == before, "not one per request"
    time.sleep(0.2)
    before = reads()
    assert d.i.request("channel.put", {"slot": 0 if kind == "repeater" else 1, "name": "ops", "secret": KEY.hex()})["status"] == "ok"
    time.sleep(0.2)
    assert reads() > before, "a channel written can change the binding"
    before = reads()
    assert d.i.request("mgmt.channel.bind", {"slot": 0 if kind == "repeater" else 1})["status"] == "ok"
    time.sleep(0.2)
    assert reads() > before, "and a bind does: the link must take the new key at once"


@pytest.mark.timescale(60)
@pytest.mark.parametrize("kind", ["repeater", "companion_standalone"])
def test_the_binding_is_not_read_from_flash_on_a_timer(ether, nodes, kind):
    d = target(nodes, ether, kind, "bt" + kind[:2])
    reads = lambda: d.i.request("status.get")["result"]["lora"]["binding_reads"]
    time.sleep(0.5)
    before = reads()
    time.sleep(8)   # eight minutes at this scale
    assert reads() == before, "each would hold the loop for about 0.9 s on an ESP32"


def test_a_native_channel_write_makes_the_companion_read_the_binding(ether, nodes):
    d = target(nodes, ether, "companion_standalone", "bn")
    reads = lambda: d.i.request("status.get")["result"]["lora"]["binding_reads"]
    time.sleep(0.5)
    before = reads()
    d.c.set_channel(1, "ops", KEY)
    time.sleep(0.2)
    assert reads() > before, "a slot written by a frame can leave the binding stale, and no request said so"


@pytest.mark.parametrize("kind", ["repeater", "room_server"])
def test_the_region_tree_is_managed_over_lora_with_confirm(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "rg" + kind[:2])
    r = m.send(d.node_key, wrap(d.node_key, "region.put", {"name": "city", "confirm": {"within_s": 120}}, job=1))
    assert r and r["status"] == "ok" and r["result"]["job_state"] == "awaiting-confirm", r
    assert verifies(r.raw, d.node_key, "result")
    c = m.send(d.node_key, wrap(d.node_key, "job.confirm", {"job": r["result"]["job"]}, job=2))
    assert c and c["status"] == "ok", c
    page = m.send(d.node_key, wrap(d.node_key, "region.list", job=3))   # a job id: accepted whether or not it is a plain read
    assert page and page["status"] == "ok", page
    assert [e["name"] for e in page["result"]["regions"]] == ["city"], page


def test_a_full_length_region_tree_pages_over_lora(ether, nodes):
    # Eight 30-byte names do not fit one LoRa reply with the signature; the list pages instead of answering too-large
    d = target(nodes, ether, "repeater", "rgl")
    names = ["%s%02d" % ("r" * 28, k) for k in range(8)]
    for name in names:   # made over the cable before enrolling, so each takes effect at once
        assert d.i.request("region.put", {"name": name})["status"] == "ok"
    assert d.provision()["status"] == "ok"
    m = Radio(nodes, ether, "rgl")
    got, cursor, job, pages = [], 0, 1, 0
    while cursor is not None and pages < 8:
        r = m.send(d.node_key, wrap(d.node_key, "region.list", {"cursor": cursor}, job=job))
        assert r and r["status"] == "ok", r
        got += [e["name"] for e in r["result"]["regions"]]
        cursor, job, pages = r["result"]["next"], job + 1, pages + 1
    assert got == names and pages >= 2, (pages, got)


@pytest.mark.parametrize("kind", ["repeater", "room_server"])
def test_the_settings_schema_and_the_deployment_read_arrive_over_lora(ether, nodes, kind):
    # Pages sized for the 1,536-byte result could not be signed in a LoRa reply, and a deployment.get that fit LoRa was
    # lost at the manager's Companion once escaped. Over LoRa both now answer in pages and fields that arrive.
    d, m = enrolled(nodes, ether, kind, "sd" + kind[:2])
    whole = []
    cur = 0
    while cur is not None:
        whole += [k["key"] for k in d.i.request("config.schema", {"cursor": cur})["result"]["keys"]]
        cur = d.i.request("config.schema", {"cursor": cur})["result"]["next"]
    got, cur, job, pages = [], 0, 1, 0
    while cur is not None and pages < 12:
        r = m.send(d.node_key, wrap(d.node_key, "config.schema", {"cursor": cur}, job=job))
        assert r and r["status"] == "ok", r
        got += [k["key"] for k in r["result"]["keys"]]
        cur, job, pages = r["result"]["next"], job + 1, pages + 1
    assert got == whole, (got, whole)
    r = m.send(d.node_key, wrap(d.node_key, "deployment.get", job=job))
    assert r and r["status"] == "ok" and r["result"]["state"] == "provisioned" and r["result"]["members"], r
    # A two-member set, whose text with everything else would pass what one LoRa reply carries: the answer reports its length
    assert d.i.request("deployment.authority_update", update_args())["status"] == "ok"   # rev 2, through the rotation
    r = m.send(d.node_key, wrap(d.node_key, "deployment.get", job=job + 1))
    assert r and r["status"] == "ok" and len(r["result"]["members"]) == 2, r
    assert "authority_set_len" in r["result"] and len(r.raw) <= 1024, (len(r.raw), sorted(r["result"]))


def test_a_companions_whole_status_reaches_a_companion_manager(ether, nodes):
    # A Companion's signed status.get is near 1 KB: 7 reply frames, which all full would be past the 1,024-byte bound.
    # The manager took only the last of them until the bound was read from the last frame's length (#457).
    d, m = enrolled(nodes, ether, "companion_standalone", "rfc")
    r = m.send(d.node_key, wrap(d.node_key, "status.get", job=None, rid="sg1"), timeout=90.0)
    assert r and r["status"] == "ok", r
    assert len(r.raw) > 900, len(r.raw)
    assert verifies(r.raw, d.node_key, "result"), "read whole: the signature still holds"
    rf = m.i.request("status.get")["result"]["rf"]   # the manager's side, where a lost reply would be seen (#531)
    assert rf["replies"] >= 6 and rf["completed"] >= 1, rf
    # every frame each side queued went on air, a message's first among them (#542)
    tx = d.i.request("status.get")["result"]["lora_tx"]       # the target: the reply's frames
    assert tx["first_queued"] == tx["first_sent"] == 1 and tx["rest_queued"] == tx["rest_sent"] >= 5, tx
    assert tx["failed"] == 0 and tx["untracked"] == 0, tx
    tx = m.i.request("status.get")["result"]["lora_tx"]       # the manager: the request's frames
    assert tx["first_queued"] == tx["first_sent"] == 1 and tx["rest_queued"] == tx["rest_sent"] >= 1, tx
    # when each frame went on the air and was heard (#542): the target's frame 0 is among its sends, and the manager heard
    # every reply frame, in order, its times rising and none from the future
    sent = d.i.request("lora.trace")["result"]
    assert 0 in [f[0] for f in sent["sent"]], sent
    assert all(f[1] <= sent["now_ms"] for f in sent["sent"]), sent
    heard = m.i.request("lora.trace")["result"]
    idx = [h[1] for h in reversed(heard["heard"])]
    assert idx[:7] == sorted(idx[:7]) and 0 in idx, heard
    times = [h[2] for h in reversed(heard["heard"])]
    assert times == sorted(times) and times[-1] <= heard["now_ms"], heard


def anon_reqs_from(ether, src, since):
    """The management request frames (ANON_REQ) node `src` put on the air since tx_log index `since`."""
    return [t for t in ether.tx_log[since:] if t.src == src and ((t.data[0] >> 2) & 0x0F) == 7]


def test_a_request_to_a_contact_with_no_path_is_not_rebroadcast_into_its_reply(ether, nodes):
    # A request to a stored contact with no known path was flooded, so every repeater in range rebroadcast each frame, and a
    # rebroadcast that landed in the target's direct reply destroyed a frame of it: on the bench, frame 0, sent soonest (#542).
    # It goes zero-hop now, which nothing forwards.
    d, m = enrolled(nodes, ether, "companion_standalone", "zh")
    target(nodes, ether, "repeater", "zhr", seed=55)
    ether.set_link("mgrzh", "zhr")
    ether.set_link("zh", "zhr")
    m.c.add_contact(bytes.fromhex(d.node_key), "zh-target")   # a contact, with no path known
    since = len(ether.tx_log)
    r = m.send(d.node_key, wrap(d.node_key, "status.get", job=None, rid="zh1"), timeout=90.0)
    assert r and r["status"] == "ok", r
    assert anon_reqs_from(ether, "mgrzh", since), "the request went out"
    assert not anon_reqs_from(ether, "zhr", since), "the repeater rebroadcast the manager's request"


def test_a_target_beyond_zero_hop_is_reached_by_flood_after_the_wait(ether, nodes):
    # The fallback: a target the manager cannot hear directly answers nothing zero-hop, so the next request after the wait
    # floods, through the repeater.
    d, m = enrolled(nodes, ether, "companion_standalone", "zf")
    target(nodes, ether, "repeater", "zfr", seed=57)
    ether.set_link("mgrzf", "zf", loss=1.0)                 # out of each other's reach
    ether.set_link("mgrzf", "zfr")
    ether.set_link("zf", "zfr")
    m.c.add_contact(bytes.fromhex(d.node_key), "zf-target")
    r = m.send(d.node_key, wrap(d.node_key, "status.get", job=None, rid="zf1"), timeout=25.0)
    assert r is None, "zero-hop could not reach it"
    # The 20 s wait runs from the attempt's last frame on the air (#578), a few seconds after it was asked for.
    time.sleep(10)
    since = len(ether.tx_log)
    r = m.send(d.node_key, wrap(d.node_key, "status.get", job=None, rid="zf2"), timeout=120.0)
    assert r and r["status"] == "ok", r
    assert anon_reqs_from(ether, "zfr", since), "it went by flood, through the repeater"


def test_an_enrolled_managers_status_still_fits_a_signed_result(ether, nodes):
    # v0.3.6 put the frame timing in status.get. On an enrolled Companion that had managed (bilbo on F2, 2026-11-14), every
    # status.get then answered busy too-large-to-sign: the signed result had no room for the rings. The rings now have a
    # read of their own, lora.trace, and status.get keeps the counts.
    d, m = enrolled(nodes, ether, "companion_standalone", "rft")
    for k in range(3):   # enough requests and replies to fill both rings, 8 sent and 8 heard
        r = m.send(d.node_key, wrap(d.node_key, "status.get", job=None, rid="st%d" % k), timeout=90.0)
        assert r and r["status"] == "ok", r
    key = m.i.request("hello")["result"]["node_key"]
    assert m.i.request("deployment.provision", provision_args(key))["status"] == "ok"   # the manager's results are signed now
    s = m.i.request("status.get")
    assert s["status"] == "ok", s
    assert s["result"]["rf"]["replies"] >= 6 and s["result"]["lora_tx"]["first_sent"] >= 1, s["result"]
    flat = json.dumps(s["result"])
    assert all('"%s"' % k not in flat for k in ("heard", "sent", "recent")), "the rings are lora.trace's, not status.get's"
    t = m.i.request("lora.trace")
    assert t["status"] == "ok", t
    assert not mecon_schema.check(t["result"], mecon_schema.load("lora.trace.result.json")), t
    newest = t["result"]["heard"][0][0]   # the ring also holds the end of the reply before
    idx = [h[1] for h in reversed(t["result"]["heard"]) if h[0] == newest]
    assert 0 in idx and idx == sorted(idx), t["result"]
    assert all(f[1] <= t["result"]["now_ms"] for f in t["result"]["sent"]), t["result"]


def test_an_rf_reply_waits_for_room_behind_observations(ether, nodes, tmp_path):
    # Each reply frame the manager hears is also an observations event of about 600 B, so with that stream subscribed the
    # queue's 1,536 B for events was full when the reply completed, and its 1.4 KB event was dropped after it had been
    # signed: the manager never heard it, and a usig_seq gap was all that showed (#531, wiotest on v0.3.5). Here the host
    # stops reading while the reply comes back, so the observations stay queued; the reply must wait and then arrive.
    d = target(nodes, ether, "companion_standalone", "rfo")
    assert d.provision()["status"] == "ok"
    hold = tmp_path / "tx-hold"
    m = Radio(nodes, ether, "rfo", extra=["--tx-hold-file", str(hold)])
    assert m.i.request("sub.start", {"stream": "observations", "lifetime_s": 300})["status"] == "ok"
    msg = json.dumps(wrap(d.node_key, "status.get", job=None, rid="ro1"), separators=(",", ":"))
    r = rf_request(m.i, {"to": d.node_key, "message": msg})
    assert r["status"] == "ok", r
    xid = r["result"]["xid"]
    assert "events_dropped" not in m.i.request("status.get")["result"], "nothing dropped yet, so nothing said"
    hold.write_text("")                                        # the host stops reading
    sent = len(ether.tx_log)
    end, last = time.time() + 90, (0, time.time())
    while time.time() < end:                                   # until the target's reply frames have all gone out
        n = sum(1 for t in ether.tx_log[sent:] if t.src == "rfo")
        if n != last[0]:
            last = (n, time.time())
        if n >= 6 and time.time() - last[1] > 3:
            break
        time.sleep(0.2)
    assert last[0] >= 6, "the target did not answer: %d frames" % last[0]
    hold.unlink()                                              # the host reads again, well inside the 10 s a reply waits
    got, end = None, time.time() + 20
    while time.time() < end and got is None:
        for e in list(m.i.events):
            if e.get("ev") == "rf" and e["data"].get("xid") == xid:
                got = e
        msg_in = m.i.read_message(0.5)
        if msg_in and "ev" in msg_in:
            m.i.events.append(msg_in)
    assert got, "the reply was lost behind the observations"
    assert "message" in got["data"], got["data"]
    assert verifies(got["data"]["message"], d.node_key, "result")
    assert any(e.get("ev") == "observations" for e in m.i.events), "the queue held observations, as on the board"
    st = m.i.request("status.get")["result"]
    assert st.get("events_dropped", 0) >= 1, "the observations with no room are counted, a usig_seq gap's cause (#536)"


def test_a_job_event_waits_for_room_on_a_full_queue(ether, nodes, tmp_path):
    # A job's state goes out once, as an event. With a link's queue full of other events it was dropped after it had been
    # signed, and the manager never learned the job had ended (F2 kept v3test's update job awaiting-confirm, #536). Here the
    # host stops reading while three subscriptions' results and snapshots fill the queue, then a signed job.confirm runs on
    # that link: its event must wait and arrive once the host reads again.
    hold = tmp_path / "tx-hold"
    d = target(nodes, ether, "companion_standalone", "rfj", extra=["--tx-hold-file", str(hold)])
    assert d.provision()["status"] == "ok"
    tx = d.i.request("config.get", {"keys": ["tx"]})["result"]["values"]["tx"]
    r = d.send(wrap(d.node_key, "config.apply", {"set": {"tx": tx - 1}, "confirm": {"within_s": 300}}, job=7), 10)
    assert r["status"] == "ok" and r["result"]["state"] == "awaiting-confirm", r
    job = r["result"]["job"]
    time.sleep(1)
    while d.i.read_message(0.5):                               # the apply's own job events
        pass
    hold.write_text("")                                        # the host stops reading
    # Their results and first snapshots fill the queue's event slots (7 of 8) whatever their sizes, so no job event fits
    # (mecon-firmware #615: with three streams a snapshot dropped for bytes left a slot, the job event fitted at once, and
    # a mutant that never holds it survived).
    for stream in ("health", "radio", "connectivity", "power"):
        d.i.send_raw(json.dumps(d.i.envelope("sub.start", {"stream": stream, "lifetime_s": 300})).encode())
        time.sleep(1)
    w = wrap(d.node_key, "job.confirm", {"job": job}, job=8)
    d.i.send_raw(json.dumps(w, separators=(",", ":")).encode())   # runs now; its result and the job event wait
    time.sleep(2)
    hold.unlink()                                              # the host reads again, inside the 10 s a job event waits
    r = d.i.wait_result(json.loads(w["body"])["id"], 20)
    assert r and r["status"] == "ok" and r["result"]["state"] == "confirmed", r
    got, end = None, time.time() + 20
    while time.time() < end and got is None:
        got = next((e for e in d.i.events if e.get("ev") == "job" and e["data"]["job"] == job
                    and e["data"]["state"] == "confirmed"), None)
        msg_in = d.i.read_message(0.5)
        if msg_in and "ev" in msg_in:
            d.i.events.append(msg_in)
    assert got, "the job's confirmed state was lost on the full queue: %s" % [e.get("ev") for e in d.i.events]
    assert d.i.request("status.get")["result"].get("events_dropped", 0) >= 1, "the queue was full: a snapshot was dropped"


def test_a_companion_that_has_managed_still_answers_its_whole_status_over_lora(ether, nodes):
    # A Companion's status.get gains rf once it has received a reply frame (#531). Over LoRa that took its whole status past
    # one signed reply: wiotest, a manager earlier that night, answered bilbo's relay "too-large-to-sign" (#539). Over LoRa the
    # manager's own members are left out; over the cable they stay.
    d, m = enrolled(nodes, ether, "companion_standalone", "rfm")
    r = m.send(d.node_key, wrap(d.node_key, "status.get", job=None, rid="m1"), timeout=90.0)
    assert r and r["status"] == "ok", r
    assert "rf" in m.i.request("status.get")["result"], "the manager now has rf counts, over its cable"
    m_key = m.i.request("hello")["result"]["node_key"]
    assert m.i.request("deployment.provision", provision_args(m_key, 1))["status"] == "ok"
    assert d.i.request("sub.start", {"stream": "rf", "lifetime_s": 300})["status"] == "ok"
    msg = json.dumps(wrap(m_key, "status.get", job=None, rid="back1"), separators=(",", ":"))
    q = d.send(wrap(d.node_key, "rf.request", {"to": m_key, "message": msg}, job=9), 10)   # d is enrolled: signed
    assert q["status"] == "ok", q
    xid, got, end = q["result"]["xid"], None, time.time() + 90
    while time.time() < end and got is None:
        got = next((e for e in d.i.events if e.get("ev") == "rf" and e["data"].get("xid") == xid), None)
        e = d.i.read_message(0.5)
        if e and "ev" in e:
            d.i.events.append(e)
    assert got and "message" in got["data"], got
    back = json.loads(got["data"]["message"])
    assert back["status"] == "ok", "the manager's whole status over LoRa: %s" % back
    assert "rf" not in back["result"] and "events_dropped" not in back["result"], sorted(back["result"])
    assert verifies(got["data"]["message"], m_key, "result")


def test_a_reply_missing_frames_expires_counted_with_the_frames_that_came(ether, nodes):
    # In the night run wiotest took 10 reply frames and made no message, yet counted nothing: the manager's side was never
    # ticked, so a reply missing a frame never met its deadline (#539). Here the target's reply is cut after its first frame.
    d, m = enrolled(nodes, ether, "companion_standalone", "rfx")
    msg = json.dumps(wrap(d.node_key, "status.get", job=None, rid="x1"), separators=(",", ":"))
    sent = len(ether.tx_log)
    assert rf_request(m.i, {"to": d.node_key, "message": msg})["status"] == "ok"
    end = time.time() + 90
    while time.time() < end and not any(t.src == "rfx" and t.length > 100 and "mgrrfx" in t.delivered_to
                                        for t in ether.tx_log[sent:]):   # a reply frame, delivered
        time.sleep(0.02)
    ether.set_loss("rfx", "mgrrfx", 1.0, both=False)           # the rest of the reply never reaches the manager
    time.sleep(75)                                            # past the 60 s reassembly deadline
    rf = m.i.request("status.get")["result"]["rf"]
    assert rf["incomplete"] == 1 and rf["completed"] == 0, rf
    li = rf["last_incomplete"]
    assert li["count"] >= 6 and li["have"] & 1 and li["have"] != (1 << li["count"]) - 1, li
