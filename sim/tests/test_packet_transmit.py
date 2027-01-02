"""packet.transmit (OPERATIONS.md, "Packet transmission"): a Repeater puts a manager's native packet on the air, as given. The
packet here is a real Companion channel message, taken from the air log while nobody could hear it, so the Repeater forwards
captured bytes it cannot read, and a stock Companion receives them."""
import base64
import json
import os
import re
import sys
import time

from sim.harness import CompanionClient
from test_deployment_authority import RTC, wrap  # noqa: E402
from test_deployment_authority_server import Srv  # noqa: E402

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_schema  # noqa: E402
import meshcore_grp  # noqa: E402

PAYLOAD_TYPE_GRP_TXT, PAYLOAD_TYPE_ADVERT = 5, 4


def companion(nodes, ether, name, seed):
    n = nodes("companion_standalone", name, seed=seed, rtc=RTC, ether_path=ether.path).start()
    c = CompanionClient(n)
    c.device_query()   # app protocol 3: the V3 message frames sync_messages reads
    c.app_start()
    return c


def capabilities(srv):
    """Every page of hello's capabilities."""
    caps, cursor = [], None
    for _ in range(10):
        r = srv.i.request("hello", {"cursor": cursor} if cursor is not None else None)["result"]
        caps += r["capabilities"]
        cursor = r.get("next")
        if cursor is None:
            return caps
    raise AssertionError("hello never ended")


def captured_channel_message(ether, sender, text):
    """sender's channel message on the Public channel, sent where nobody hears it: its raw bytes from the air log."""
    return captured_channel_message_from(ether, sender, "pta", text)


def captured_channel_message_from(ether, sender, src, text, wait=20):
    seen = len(ether.tx_log)
    assert sender.send_channel(0, text, RTC + 100)[0] == 0
    end = time.time() + wait
    while time.time() < end:
        for t in ether.tx_log[seen:]:
            if t.src == src and (t.data[0] >> 2) & 0x0F == PAYLOAD_TYPE_GRP_TXT:
                return t.data
        time.sleep(0.1)
    raise AssertionError("the channel message never went on air: %s" % [(t.src, t.data[0]) for t in ether.tx_log[seen:]][:10])


def test_a_repeater_transmits_a_captured_packet_once_and_a_stock_companion_receives_it(ether, nodes):
    r = Srv(nodes("repeater", "ptr", seed=41, rtc=RTC, ether_path=ether.path).start())
    assert r.provision()["status"] == "ok"
    assert "packet.transmit" in capabilities(r)
    a = companion(nodes, ether, "pta", 42)
    b = companion(nodes, ether, "ptb", 43)
    ether.set_link("ptr", "ptb")                      # the Repeater reaches b; a reaches nobody
    raw = captured_channel_message(ether, a, "via the repeater")
    assert b.sync_messages(timeout=3) == [], "b could not hear a"
    w = wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(raw).decode()}, job=1)
    res = r.send(w, 10)
    assert res["status"] == "ok" and res["result"]["job_state"] == "accepted", res
    assert "packet" not in json.dumps(res["result"]), "the bytes are not echoed"
    assert not mecon_schema.check(res["result"], mecon_schema.load("packet.transmit.result.json")), res["result"]
    job = res["result"]["job"]
    got = b.sync_messages(timeout=20)
    assert got and got[0]["kind"] == "channel" and "via the repeater" in got[0]["text"], got
    end, st = time.time() + 10, None
    while time.time() < end:
        st = r.i.request("job.get", {"job": job})["result"]
        if st["state"] != "accepted" and st["state"] != "progress":
            break
        time.sleep(0.3)
    assert st["state"] == "applied" and st["result"] == {"outcome": "transmitted"}, st
    sent = [t for t in ether.tx_log if t.src == "ptr" and t.data == raw]
    assert len(sent) == 1, "on air once, exactly as supplied: %d" % len(sent)
    again = r.send(w, 10)                              # the same signed bytes: its job, not a second send
    assert again["status"] == "ok" and again["result"]["job"] == job, again
    assert not mecon_schema.check(again["result"], mecon_schema.load("packet.transmit.result.json")), again["result"]
    time.sleep(2)
    assert len([t for t in ether.tx_log if t.src == "ptr" and t.data == raw]) == 1
    other = r.send(wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(raw).decode()}, job=2), 10)
    assert other["status"] == "refused" and other["error"] == "already-heard", other


def test_a_repeater_goes_on_repeating_beside_a_managers_packet(ether, nodes):
    r = Srv(nodes("repeater", "ptr", seed=41, rtc=RTC, ether_path=ether.path).start())
    assert r.provision()["status"] == "ok"
    a, b = companion(nodes, ether, "pta", 42), companion(nodes, ether, "ptb", 43)
    raw = captured_channel_message(ether, a, "from the manager")
    ether.set_link("pta", "ptr")
    ether.set_link("ptb", "ptr")                      # a and b hear only the Repeater
    res = r.send(wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(raw).decode()}, job=1), 10)
    assert res["status"] == "ok", res
    assert a.send_channel(0, "from the neighbour", RTC + 200)[0] == 0
    texts, end = "", time.time() + 40
    while time.time() < end and not ("from the manager" in texts and "from the neighbour" in texts):
        texts += " ".join(m.get("text", "") for m in b.sync_messages(timeout=3))
    assert "from the manager" in texts and "from the neighbour" in texts, texts


def test_only_a_signed_caller_may_and_only_allowed_well_formed_packets_go(ether, nodes):
    r = Srv(nodes("repeater", "ptq", seed=44, rtc=RTC, ether_path=ether.path).start())
    a = companion(nodes, ether, "pta", 45)
    raw = captured_channel_message(ether, a, "never sent")
    b64 = base64.b64encode(raw).decode()
    # standalone, the cable may change settings unsigned; it still may not inject RF
    u = r.i.request("packet.transmit", {"packet": b64})
    assert u["status"] == "refused" and u["error"] == "signature-required", u
    assert r.provision()["status"] == "ok"
    u = r.i.request("packet.transmit", {"packet": b64})   # enrolled: every unsigned write is refused before the operation
    assert u["status"] == "refused" and u["error"] == "unauthenticated", u
    advert = bytes([(raw[0] & 0xC3) | (PAYLOAD_TYPE_ADVERT << 2)]) + raw[1:]
    x = r.send(wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(advert).decode()}, job=3), 10)
    assert x["status"] == "invalid" and x["error"] == "unsupported-type", x
    y = r.send(wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(raw[:2]).decode()}, job=4), 10)
    assert y["status"] == "invalid" and y["error"] == "malformed", y
    z = r.send(wrap(r.node_key, "packet.transmit", {"packet": b64, "within_s": 600}, job=5), 10)
    assert z["status"] == "invalid", z
    assert not [t for t in ether.tx_log if t.src == "ptq" and t.data in (raw, advert)], "nothing refused went on air"


def test_the_room_server_does_not_offer_it(ether, nodes):
    s = Srv(nodes("room_server", "pts", seed=46, rtc=RTC, ether_path=ether.path).start())
    assert "packet.transmit" not in capabilities(s)
    assert s.i.request("packet.transmit", {"packet": "AAAA"})["error"] == "not-on-this-device"


def test_a_channel_message_a_manager_built_reaches_a_stock_companion_through_the_repeater(ether, nodes):
    # As on the bench (#537 stage 3): the manager builds the packet on a private test channel the receiver holds, and
    # the Repeater only transmits it; it holds no channel key.
    r = Srv(nodes("repeater", "ptm", seed=47, rtc=RTC, ether_path=ether.path).start())
    assert r.provision()["status"] == "ok"
    b = companion(nodes, ether, "ptb", 48)
    secret = bytes(range(16, 32))                    # a test channel's, made up here
    assert b.set_channel(1, "t537", secret)[0] == 0
    ether.set_link("ptm", "ptb")
    raw = meshcore_grp.grp_txt(secret, "bench", "built by the manager", RTC + 200)
    res = r.send(wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(raw).decode()}, job=7), 10)
    assert res["status"] == "ok", res
    got = b.sync_messages(timeout=90)   # the duty window starts full after a boot: it is held until there is room
    assert got and got[0]["kind"] == "channel" and got[0]["channel"] == 1, got
    assert got[0]["text"] == "bench: built by the manager", got


def test_a_cancelled_held_packet_never_goes_on_air_and_frees_the_slot(ether, nodes):
    # A packet held for the duty window is dropped when its job is cancelled: cancelled means it never went out, and the
    # next packet.transmit is taken. A job already handed to the radio can't be recalled, so job.cancel refuses it.
    r = Srv(nodes("repeater", "ptc", seed=46, rtc=RTC, ether_path=ether.path).start())
    assert "OK" in r.cli.command("set dutycycle 1")   # before enrolment, when the cable may still change it unsigned
    assert r.provision()["status"] == "ok"
    a = companion(nodes, ether, "pta", 45)
    other = captured_channel_message(ether, a, "the next one")
    b = companion(nodes, ether, "ptd", 42)
    raw = captured_channel_message_from(ether, b, "ptd", "held then cancelled " + "x" * 40)
    res = r.send(wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(raw).decode(), "within_s": 120}, job=6), 10)
    assert res["status"] == "ok" and res["result"]["duty_held"] is True, res
    job = res["result"]["job"]
    c = r.send(wrap(r.node_key, "job.cancel", {"job": job}, job=7), 10)
    assert c["status"] == "ok" and c["result"]["state"] == "cancelled", c
    # Long enough for the duty window to make room for the held packet (it is seeded full at boot): without the drop it would
    # go out in this time.
    time.sleep(60)
    assert not [t for t in ether.tx_log if t.src == "ptc" and t.data == raw], "a cancelled packet never goes on air"
    st = r.i.request("job.get", {"job": job})["result"]
    assert st["state"] == "cancelled", st
    nxt = r.send(wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(other).decode(), "within_s": 5}, job=8), 10)
    assert nxt["status"] == "ok", "the slot is free once the held packet is dropped: %s" % nxt


def duty_room_ms(r):
    """The Repeater's remaining duty budget now, from `get dutycycle` (limit % of an hour, less what the window has used)."""
    m = DUTY.match(r.cli.command("get dutycycle"))
    assert m, "unparsed get dutycycle"
    return int(float(m.group(1)) * 36000) - int(m.group(2))


DUTY = re.compile(r"^> band \S+?(?: MHz)?, limit (\d+\.\d\d)%, floor \S+, user \d+\.\d\d%, used (\d+) ms")


def job_state(r, job):
    return r.i.request("job.get", {"job": job})["result"]


def held_packet(ether, nodes, name, seed, within_s):
    """A Repeater whose duty window has room for a packet.transmit at admission, and none a moment later: adverts queued just
    ahead of it take the room before it reaches the radio, so the radio holds it. Returns (repeater, raw, answer)."""
    a = companion(nodes, ether, "pta", seed + 1)
    raw = captured_channel_message_from(ether, a, "pta", "held after queueing " + "x" * 60, wait=90)   # while nobody else is on air
    r = Srv(nodes("repeater", name, seed=seed, rtc=RTC, ether_path=ether.path).start())
    assert "OK" in r.cli.command("set dutycycle 2.5")
    assert r.provision()["status"] == "ok"
    # The packet is 714 ms on air and an advert 836 ms. With room for the packet but not for the packet after an advert, an
    # advert on the air when the packet is queued uses the room first (airtime is booked when a send ends): the radio holds it.
    end = time.time() + 300
    while not 800 <= duty_room_ms(r) <= 1450 and time.time() < end:   # the window is seeded full at boot and frees a bin at a time
        time.sleep(0.5)
    assert 800 <= duty_room_ms(r) <= 1450, "the window never had the room"
    seen = len(ether.tx_log)
    adv = r.send(wrap(r.node_key, "cli.run", {"line": "advert"}, job=8), 10)   # a flood advert, on air 1.5 s on
    assert adv["status"] == "ok", adv
    end = time.time() + 20
    while not [t for t in ether.tx_log[seen:] if t.src == name and (t.data[0] >> 2) & 0x0F == PAYLOAD_TYPE_ADVERT] and time.time() < end:
        time.sleep(0.02)
    w = wrap(r.node_key, "packet.transmit", {"packet": base64.b64encode(raw).decode(), "within_s": within_s}, job=9)
    res = r.send(w, 10)
    assert res["status"] == "ok" and res["result"]["duty_held"] is False, res   # it fitted when it was queued
    return r, raw, res["result"]["job"]


def test_a_packet_held_for_airtime_after_queueing_stays_in_progress_and_goes_out_once_within_its_deadline(ether, nodes):
    r, raw, job = held_packet(ether, nodes, "pth", 51, within_s=120)
    time.sleep(2)
    st = job_state(r, job)
    assert st["state"] == "progress", st   # held in the radio queue: not ended, not on air
    assert not [t for t in ether.tx_log if t.src == "pth" and t.data == raw], "held, so not yet on air"
    end = time.time() + 110
    while job_state(r, job)["state"] in ("accepted", "progress") and time.time() < end:
        time.sleep(1)
    st = job_state(r, job)
    assert st["state"] == "applied" and st["result"] == {"outcome": "transmitted"}, st
    assert len([t for t in ether.tx_log if t.src == "pth" and t.data == raw]) == 1, "on air once"


def test_a_packet_held_past_its_deadline_is_taken_out_at_once_and_never_goes_on_air(ether, nodes):
    # The hold lasts to the next 30 s bin, past this 8 s deadline: the job ends expired as soon as the radio reports the hold
    # (long before the deadline), with its packet out of the queue, so the packet never goes on air afterwards.
    r, raw, job = held_packet(ether, nodes, "pte", 53, within_s=8)
    time.sleep(3)
    st = job_state(r, job)
    assert st["state"] == "failed" and st["result"] == {"outcome": "expired"}, st   # not unknown, and not left to the deadline
    time.sleep(45)   # past the next bin: a packet left in the queue would go now
    assert not [t for t in ether.tx_log if t.src == "pte" and t.data == raw], "an expired job's packet never goes on air"
