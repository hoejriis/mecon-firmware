"""rf.request on a Repeater (docs/contract/OPERATIONS.md, LORA_MANAGEMENT.md): an enrolled Repeater with a broker or console
link carries a manager's signed request to a LoRa neighbour, point to point, and brings the neighbour's signed reply back on its
rf stream. It adds no authority: the target verifies the message. Both Repeaters run the real firmware over the simulated
channel; the relay is driven on its console, as the broker session would drive it."""
import json
import os
import sys
import time

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_schema  # noqa: E402
from test_deployment_authority import wrap  # noqa: E402
from test_lora_management import Reply, anonymous_datagrams, target  # noqa: E402
from test_provenance import verifies  # noqa: E402

_rids = iter(range(1, 1000))


def pair(nodes, ether, name, kind="repeater"):
    """The target, and the relay beside it, both enrolled; the relay's console subscribed to rf."""
    d = target(nodes, ether, "repeater", name + "t", seed=31)
    r = target(nodes, ether, kind, name + "r", seed=41)
    ether.set_link(name + "r", name + "t")
    assert d.provision()["status"] == "ok"
    assert r.provision()["status"] == "ok"
    if kind == "repeater":
        s = r.i.request("sub.start", {"stream": "rf", "lifetime_s": 300})
        assert s["status"] == "ok", s
    return d, r


def relay(r, to, message, timeout=60.0, signed=True, retry=True, **extra):
    """The message to node key `to` through relay r: (r's own result, the reply as a parsed message or None). A relay whose duty
    window cannot take the message answers busy/duty with wait_s: with retry the request is sent again until it can."""
    args = {"to": to, "message": json.dumps(message, separators=(",", ":"))}
    args.update(extra)
    rid = "rf-%d" % next(_rids)
    give_up = time.time() + 300
    while True:
        if signed:
            r.job = getattr(r, "job", 0) + 1   # a signed write carries its job number, above the last (replay)
            got = r.send(wrap(r.node_key, "rf.request", args, job=r.job, rid=rid))
        else:
            got = r.i.request("rf.request", args, rid=rid)
        if retry and got["status"] == "busy" and got.get("error") == "duty" and time.time() < give_up:
            rid = "rf-%d" % next(_rids)
            time.sleep(0.5)
            continue
        break
    if got["status"] != "ok":
        return got, None
    assert not mecon_schema.check(got["result"], mecon_schema.load("rf.request.result.json")), got
    xid = got["result"]["xid"]
    end = time.time() + timeout
    while time.time() < end:
        for e in list(r.i.events):
            if e.get("ev") != "rf":
                continue
            problems = mecon_schema.check(e["data"], mecon_schema.load("event.rf.json"))
            assert not problems, (problems, e)
            assert verifies(e.raw.decode(), r.node_key, "rf"), "the relay signs its events, as every event"
            if e["data"]["from"] == to and e["data"].get("xid") == xid:
                r.i.events.remove(e)
                return got, Reply(e["data"]["message"])
        m = r.i.read_message(0.5)
        if m and "ev" in m:
            r.i.events.append(m)
    return got, None


@pytest.mark.timescale(10)   # the first answer after a boot waits for the duty window (docs/SIMULATION.md)
def test_a_repeater_relays_a_signed_request_and_brings_the_signed_reply_back(ether, nodes):
    d, r = pair(nodes, ether, "rq")
    got, reply = relay(r, d.node_key, wrap(d.node_key, "status.get", job=None, rid="via-relay"), timeout=100)
    assert got["status"] == "ok" and got["result"]["frames"] >= 1, got
    assert reply and reply["status"] == "ok", reply
    assert verifies(reply.raw, d.node_key, "result"), "the target's own signature: the relay in between cannot change it"
    assert reply["result"]["lora"]["frames"] >= 1, "the target heard it over LoRa"


@pytest.mark.timescale(10)
def test_a_repeater_whose_network_is_down_is_rebooted_through_a_relay(ether, nodes):
    d, r = pair(nodes, ether, "rb")
    _, reply = relay(r, d.node_key, wrap(d.node_key, "device.reboot", job=1), timeout=100)
    assert reply and reply["status"] == "ok" and reply["result"] == {}, reply
    assert d.n.wait_exit(90) == 75, "the target reboots, once its answer has gone out"


def test_a_relay_with_a_full_duty_window_answers_busy_and_sends_nothing_then_carries_the_same_request(ether, nodes):
    d, r = pair(nodes, ether, "rw")   # a boot seeds the hour's window full
    msg = wrap(d.node_key, "status.get", job=None, rid="via-relay")   # a signed wrapper: more than one frame
    sent_before = len(anonymous_datagrams(ether, "rwr"))
    got, reply = relay(r, d.node_key, msg, retry=False)
    assert got["status"] == "busy" and got["error"] == "duty", got
    assert got["result"]["wait_s"] >= 1, got
    time.sleep(1)
    assert len(anonymous_datagrams(ether, "rwr")) == sent_before, "nothing queued, nothing sent"
    assert not [e for e in r.i.events if e.get("ev") == "rf"], "and nothing came back"
    # the same request, once the window has room: accepted at once, and every frame goes out together
    got, reply = relay(r, d.node_key, msg, timeout=100)
    assert got["status"] == "ok" and got["result"]["frames"] >= 2, got
    assert reply and reply["status"] == "ok", reply
    assert reply["result"]["lora"]["frames"] >= 2, "the target reassembled all of it"


def test_an_unsigned_relay_request_is_refused_and_nothing_goes_on_the_air(ether, nodes):
    d, r = pair(nodes, ether, "ru")
    before = len(anonymous_datagrams(ether, "rur"))
    got, _ = relay(r, d.node_key, wrap(d.node_key, "status.get", job=None), signed=False)
    assert got["status"] == "refused" and got["error"] == "unauthenticated", got   # enrolled: an unsigned write is refused
    time.sleep(2)
    assert len(anonymous_datagrams(ether, "rur")) == before, "the relay's airtime is not any link's to spend"


def test_a_channel_and_the_relay_itself_are_refused(ether, nodes):
    d, r = pair(nodes, ether, "rc")
    got, _ = relay(r, d.node_key, {"v": 1, "id": "x", "op": "hello"}, slot=1)
    assert got["status"] == "invalid" and got["error"] == "unsupported", "point to point only: %s" % got
    got, _ = relay(r, r.node_key, {"v": 1, "id": "x", "op": "hello"})
    assert got["status"] == "invalid" and got["error"] == "self", got


def test_a_standalone_repeater_does_not_relay(ether, nodes):
    d = target(nodes, ether, "repeater", "rst", seed=31)
    r = target(nodes, ether, "repeater", "rsr", seed=41)
    ether.set_link("rsr", "rst")
    got = r.i.request("rf.request", {"to": d.node_key, "message": "{}"})
    assert got["status"] == "refused" and got["error"] == "signature-required", "no caller is signed before enrolment: %s" % got
    time.sleep(2)
    assert not anonymous_datagrams(ether, "rsr"), "nothing on the air"


@pytest.mark.parametrize("kind", ["repeater", "room_server"])
def test_only_the_repeater_offers_the_relay(ether, nodes, kind):
    d = target(nodes, ether, kind, "rh" + kind[:2], seed=41)
    caps = []
    nxt = None
    while True:
        h = d.i.request("hello", {"cursor": nxt} if nxt is not None else None)["result"]
        caps += h["capabilities"]
        nxt = h.get("next")
        if nxt is None:
            break
    assert ("rf.request" in caps) == (kind == "repeater"), caps
    assert ("stream.rf" in caps) == (kind == "repeater"), caps


def test_the_relays_rf_stream_needs_the_links_nonce_like_every_private_stream(ether, nodes):
    _, r = pair(nodes, ether, "rn")
    got = r.send(wrap(r.node_key, "sub.start", {"stream": "rf", "lifetime_s": 60}, job=None, rid="rn-1"))
    assert got["status"] == "refused", "a signed sub.start of rf without the link's nonce: %s" % got
    got = r.send(wrap(r.node_key, "sub.start", {"stream": "rf", "lifetime_s": 60}, nonce=r.nonce(), job=None, rid="rn-2"))
    assert got["status"] == "ok", got
