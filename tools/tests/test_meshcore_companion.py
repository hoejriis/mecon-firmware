"""tools/bench: the Companion protocol layer, the BLE helpers and the three assertions, against a fake device (Issue #679).

The fake speaks the native frames of examples/companion_radio/MyMesh.cpp and the interface frames of tools/mecon_iface.py on a
virtual clock, so a 35 s collection window costs no time. What it cannot show: BLE, a real radio, the real firmware's timing.
The simulator's own Companion is not used here (it builds on Linux only; tools/tests runs without it).
"""
import heapq
import json
import os
import struct
import sys
import types

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "bench"))
sys.path.insert(0, os.path.join(HERE, ".."))
import ble_transport  # noqa: E402
import companion_checks as cc  # noqa: E402
import mecon_debug  # noqa: E402
import meshcore_companion as mc  # noqa: E402
import mecon_iface  # noqa: E402

SENDER = bytes.fromhex("aabbccddeeff") + bytes(26)
RECIPIENT = bytes.fromhex("112233445566") + bytes(26)
V = "v1.18.0-mecon.0.3.9"


def msg_frame_contact(prefix, text, ts=100, v3=True, txt_type=0, extra=b""):
    head = bytes([mc.RESP_CONTACT_MSG_RECV_V3, 8, 0, 0]) if v3 else bytes([mc.RESP_CONTACT_MSG_RECV])
    return head + prefix[:6] + bytes([0xFF, txt_type]) + struct.pack("<I", ts) + extra + text.encode()


def msg_frame_channel(slot, text, ts=100, v3=True):
    head = bytes([mc.RESP_CHANNEL_MSG_RECV_V3, 0xF8, 0, 0]) if v3 else bytes([mc.RESP_CHANNEL_MSG_RECV])
    return head + bytes([slot, 0xFF, 0]) + struct.pack("<I", ts) + text.encode()


class Clock:
    def __init__(self):
        self.now = 1000.0

    def time(self):
        return self.now


class Fake:
    """A Companion on a virtual clock. Frames it sends are released by read_frame as the clock passes their time."""

    def __init__(self, clock):
        self.clock, self.q, self.n = clock, [], 0
        self.msgs = []                  # the offline queue, as frames
        self.local_slots = set()        # channel slots no send is accepted on
        self.refuse_code = mc.ERR_NOT_PERMITTED
        self.contacts = {RECIPIENT: "Recipient"}
        self.contact_gap_s = 0.0        # time between contact frames (a Heltec V3 over BLE: about 0.07 s)
        self.contacts_end = True        # False: the list never ends (a stalled link)
        self.responders = []            # [name, jitter_s, last_broadcast_time or None]
        self.ack_delay = 6.0            # None: the recipient never ACKs
        self.iface_push = False         # the firmware raises no ACK push for an interface send (OPERATIONS.md, message.send)
        self.events_on_send = ["transmitted", "acked"]
        self.sent = []                  # what the client transmitted: ("dm"|"chan", ...)
        self.rx = mecon_iface.Reassembler()
        self.subs = set()
        self.refuse_streams = {"logs", "inventory", "location", "rf", "screen"}
        self.stream_events = 0

    # -- the transport the client sees
    def send_frame(self, f):
        f = bytes(f)
        if f[0] == mecon_iface.FRAME_CODE:
            m = self.rx.feed(f)
            if m is not None:
                self.iface(json.loads(m))
            return
        c = f[0]
        if c == mc.CMD_DEVICE_QUERY:
            self.out(bytes([mc.RESP_DEVICE_INFO, 14, 50, 8]) + bytes(4) + bytes(12) + bytes(40) + V.encode().ljust(20, b"\0"))
        elif c == mc.CMD_APP_START:
            self.out(bytes([mc.RESP_SELF_INFO, 1, 20, 22]) + SENDER[:32] + bytes(40))
        elif c == mc.CMD_SYNC_NEXT_MESSAGE:
            self.out(self.msgs.pop(0) if self.msgs else bytes([mc.RESP_NO_MORE_MESSAGES]))
        elif c == mc.CMD_GET_CONTACTS:
            self.out(bytes([mc.RESP_CONTACTS_START]) + struct.pack("<I", len(self.contacts)))
            for i, (k, name) in enumerate(self.contacts.items()):
                self.out(bytes([mc.RESP_CONTACT]) + k + bytes([1, 0, 0xFF]) + bytes(64) + name.encode().ljust(32, b"\0") + bytes(16),
                         self.contact_gap_s * (i + 1))
            if self.contacts_end:
                self.out(bytes([mc.RESP_END_OF_CONTACTS]) + bytes(4), self.contact_gap_s * (len(self.contacts) + 1))
        elif c == mc.CMD_SEND_CHANNEL_TXT_MSG:
            slot, text = f[2], f[7:].decode()
            if slot in self.local_slots:
                self.out(bytes([mc.RESP_ERR, self.refuse_code]))
                return
            self.out(bytes([mc.RESP_OK]))
            self.sent.append(("chan", slot, text))
            self.hear(slot, text)
        elif c == mc.CMD_SEND_TXT_MSG:
            pre, text = f[7:13], f[13:].decode()
            key = next((k for k in self.contacts if k[:6] == pre), None)
            if key is None:
                self.out(bytes([mc.RESP_ERR, mc.ERR_NOT_FOUND]))
                return
            self.sent.append(("dm", pre.hex(), text))
            ack = self.start_dm()
            self.out(bytes([mc.RESP_SENT, 1]) + ack + struct.pack("<I", 12000))
        else:
            self.out(bytes([mc.RESP_ERR, mc.ERR_UNSUPPORTED_CMD]))

    def read_frame(self, timeout):
        end = self.clock.now + timeout
        if self.q and self.q[0][0] <= end:
            t, _, f = heapq.heappop(self.q)
            self.clock.now = max(self.clock.now, t)
            return f
        self.clock.now = end
        return None

    # -- the device
    def out(self, f, delay=0.0):
        self.n += 1
        heapq.heappush(self.q, (self.clock.now + delay, self.n, bytes(f)))

    def deliver(self, frame, delay=0.0):
        self.msgs.append(frame)
        self.out(bytes([mc.PUSH_MSG_WAITING]), delay)

    def hear(self, slot, text):
        """A ping sent on the management channel: each responder answers by the documented rules."""
        t = self.clock.now
        for r in self.responders:
            name, jitter, last = r
            if text == "ping" and (last is None or t - last >= 300):
                r[2] = t + jitter
            elif text == "ping " + name:
                pass
            else:
                continue
            self.pending_pong(slot, name, jitter if text == "ping" else 1.0)

    def pending_pong(self, slot, name, delay):
        self.n += 1
        frame = msg_frame_channel(slot, "%s: pong %s up 5m3s bat 4.05V temp 22.5C rx 120 tx 45 ok" % (name, V))
        # delivered into the queue when due: the message is on the offline queue from then on
        heapq.heappush(self.q, (self.clock.now + delay, self.n, ("MSG", frame)))

    def start_dm(self, push=True):
        ack = os.urandom(4)
        self.last_ack = ack
        if push and self.ack_delay is not None:
            self.out(bytes([mc.PUSH_SEND_CONFIRMED]) + ack + struct.pack("<I", 4321), self.ack_delay)
        return ack

    def iface(self, req):
        op, rid, args = req["op"], req["id"], req.get("args", {})
        if op == "sub.start":
            if args["stream"] in self.refuse_streams:
                res = {"v": 1, "id": rid, "status": "refused"}
            else:
                self.subs.add(args["stream"])
                res = {"v": 1, "id": rid, "status": "ok", "result": {"stream": args["stream"]}}
                self.reply(self.event(args["stream"], {"n": 1}))
        elif op == "message.send":
            key = bytes.fromhex(args["to"])
            if key not in self.contacts:
                res = {"v": 1, "id": rid, "status": "failed", "error": "no-contact"}
            else:
                ack = self.start_dm(push=self.iface_push)
                self.sent.append(("dm", key[:6].hex(), args["text"]))
                res = {"v": 1, "id": rid, "status": "ok", "result": {"message": rid, "state": "queued", "hash": "0123456789abcdef",
                                                                    "route": "flood", "ack": ack.hex(), "est_ms": 12000}}
                for i, st in enumerate(self.events_on_send):
                    self.reply(self.event("message", {"message": rid, "hash": "0123456789abcdef", "state": st}), 2.0 + 4.0 * i)
        else:
            res = {"v": 1, "id": rid, "status": "invalid"}
        self.reply(res)

    def event(self, name, data):
        self.stream_events += 1
        return {"v": 1, "ev": name, "seq": self.stream_events, "epoch": 1, "ts": 0, "data": data}

    def reply(self, obj, delay=0.0):
        for fr in mecon_iface.fragment(json.dumps(obj).encode(), 1):
            self.out(fr, delay)


class _FakeWithMsgQueue(Fake):
    def read_frame(self, timeout):
        f = super().read_frame(timeout)
        if isinstance(f, tuple):    # a ("MSG", frame) entry came due: queue it and tell the client
            self.msgs.append(f[1])
            return bytes([mc.PUSH_MSG_WAITING])
        return f


@pytest.fixture
def dev(monkeypatch):
    clock = Clock()
    fake_time = types.SimpleNamespace(time=clock.time, sleep=lambda s: None)
    monkeypatch.setattr(mc, "time", fake_time)
    monkeypatch.setattr(cc, "time", fake_time)
    d = _FakeWithMsgQueue(clock)
    c = mc.Companion(d.send_frame, d.read_frame)
    c.open()
    d.c = c
    return d


# ---- codec ----------------------------------------------------------------------------------------------------------

def test_parse_v3_contact_message():
    m = mc.parse_message(msg_frame_contact(SENDER, "hello", ts=77))
    assert m == {"kind": "direct", "snr": 2.0, "from": SENDER[:6], "path_len": 255, "txt_type": 0, "ts": 77, "text": "hello"}


def test_parse_v3_channel_message():
    m = mc.parse_message(msg_frame_channel(3, "Alice: hi there", ts=9))
    assert (m["kind"], m["channel"], m["text"], m["snr"], m["ts"]) == ("channel", 3, "Alice: hi there", -2.0, 9)


def test_parse_legacy_frames_and_signed_prefix():
    assert mc.parse_message(msg_frame_contact(SENDER, "old", v3=False))["text"] == "old"
    assert mc.parse_message(msg_frame_channel(1, "x: y", v3=False))["channel"] == 1
    m = mc.parse_message(msg_frame_contact(SENDER, "signed", txt_type=2, extra=b"\x01\x02\x03\x04"))
    assert m["text"] == "signed" and m["signer"] == b"\x01\x02\x03\x04"


def test_unknown_message_frame_is_refused():
    with pytest.raises(AssertionError):
        mc.parse_message(bytes([99, 0, 0]))


def test_harness_uses_this_decoder():
    sys.path.insert(0, os.path.join(HERE, "..", ".."))
    try:
        from sim import harness
    except Exception as e:   # the simulator's imports are Linux-side; the decoder test above stands alone
        pytest.skip("sim.harness not importable here: %s" % e)
    for f in (msg_frame_contact(SENDER, "a"), msg_frame_channel(2, "b: c")):
        assert harness.CompanionClient.parse_message(f) == mc.parse_message(f)


def test_send_encoding_matches_firmware_layout():
    f = mc.encode_send_dm(SENDER, "hey", 0x01020304)
    assert f == bytes([2, 0, 0, 4, 3, 2, 1]) + SENDER[:6] + b"hey"      # MyMesh.cpp: type, attempt, ts, prefix6, text
    assert mc.encode_send_channel(5, "yo", 7) == bytes([3, 0, 5, 7, 0, 0, 0]) + b"yo"
    assert mc.encode_device_query() == bytes([22, 3]) and mc.encode_app_start()[:8] == bytes([1]) + bytes(7)
    with pytest.raises(ValueError):
        mc.encode_send_dm(b"abc", "x", 1)


def test_parse_sent_and_confirmed():
    s = mc.parse_sent(bytes([6, 1]) + b"\xde\xad\xbe\xef" + struct.pack("<I", 9000))
    assert s == {"flood": True, "ack": b"\xde\xad\xbe\xef", "timeout_ms": 9000}
    assert mc.parse_confirmed(bytes([0x82]) + b"\xde\xad\xbe\xef" + struct.pack("<I", 1234)) == {"ack": b"\xde\xad\xbe\xef", "trip_ms": 1234}


# ---- session --------------------------------------------------------------------------------------------------------

def test_open_sequence_and_sync_to_end(dev):
    assert dev.c.device_info["version"] == V and dev.c.self_info["pub_key"] == SENDER
    dev.msgs += [msg_frame_contact(SENDER, "one"), msg_frame_channel(2, "A: two"), msg_frame_contact(SENDER, "three", v3=False)]
    got = dev.c.sync_messages()
    assert [m["text"] for m in got] == ["one", "A: two", "three"] and dev.c.sync_messages() == []


def test_a_long_contact_list_is_read_to_its_end(dev):
    # 525 contacts at the pace measured over BLE take about 37 s: longer than the old 30 s total limit.
    dev.contacts = {bytes([i // 256, i % 256]) + bytes(30): "c%d" % i for i in range(525)}
    dev.contact_gap_s = 0.07
    assert len(dev.c.get_contacts()) == 525


def test_a_stalled_contact_list_times_out(dev):
    dev.contacts_end = False
    with pytest.raises(TimeoutError, match="after 1 contacts"):
        dev.c.get_contacts(idle_s=5.0)


def test_error_reply_raises_and_channel_refusal_is_an_answer(dev):
    with pytest.raises(mc.CompanionError) as e:
        dev.c.send_dm(b"\x00" * 6, "x")
    assert e.value.code == mc.ERR_NOT_FOUND
    dev.local_slots.add(4)
    assert dev.c.send_channel(4, "x") == {"ok": False, "err": mc.ERR_NOT_PERMITTED}
    assert dev.c.send_channel(1, "x") == {"ok": True, "err": None}


def test_pushes_between_command_and_reply_are_kept_not_mistaken(dev):
    dev.out(bytes([mc.PUSH_MSG_WAITING]))
    dev.out(bytes([mc.PUSH_SEND_CONFIRMED]) + b"\x01\x02\x03\x04" + bytes(4))
    dev.msgs.append(msg_frame_contact(SENDER, "x"))
    assert dev.c.sync_messages()[0]["text"] == "x"
    assert [p[0] for p in dev.c.pushes] == [mc.PUSH_MSG_WAITING, mc.PUSH_SEND_CONFIRMED]
    assert dev.c.wait_push(mc.PUSH_SEND_CONFIRMED, 1, match=lambda f: f[1:5] == b"\x09\x09\x09\x09") is None
    assert dev.c.wait_push(mc.PUSH_SEND_CONFIRMED, 1) is not None


def test_send_dm_then_ack_push(dev):
    sent = dev.c.send_dm(RECIPIENT[:6], "ping me")
    assert dev.sent == [("dm", RECIPIENT[:6].hex(), "ping me")] and sent["timeout_ms"] == 12000
    push = dev.c.wait_push(mc.PUSH_SEND_CONFIRMED, 30)
    assert mc.parse_confirmed(push)["ack"] == sent["ack"]


def test_interface_events_and_results_share_the_link(dev):
    r = dev.c.iface_request("sub.start", {"stream": "health", "period_s": 5, "lifetime_s": 30})
    assert r["status"] == "ok"
    assert [e["ev"] for e in dev.c.events] == ["health"]


# ---- assertion 1: delegates ---------------------------------------------------------------------------------------------

def delegates(dev, **kw):
    a = dict(sender_prefix=SENDER[:6].hex(), sender_name="Alice", plain_text="to-plain", channel_text="to-chan", slot=3, timeout=20)
    a.update(kw)
    return cc.check_delegates(dev.c, **a)


def deliver_good(dev):
    dev.deliver(msg_frame_contact(SENDER, "to-plain"))
    dev.deliver(msg_frame_channel(3, "Alice: to-chan"), 3.0)
    dev.local_slots.add(3)


def test_delegates_pass(dev):
    deliver_good(dev)
    ok, ev = delegates(dev)
    assert ok, ev
    assert not [s for s in dev.sent if s[0] == "chan" and s[1] == 3 and False] and dev.sent == []   # the refused send never went out


def test_delegates_fail_when_the_channel_bound_dm_comes_as_contact_message(dev):
    dev.deliver(msg_frame_contact(SENDER, "to-plain"))
    dev.deliver(msg_frame_contact(SENDER, "to-chan"))
    ok, ev = delegates(dev)
    assert not ok and any("NO channel message" in x for x in ev) and any("ALSO arrived as a contact" in x for x in ev)
    assert dev.sent == []       # no send attempted into a slot that showed no delegate traffic


def test_delegates_fail_when_plain_dm_missing_or_from_other_sender(dev):
    dev.deliver(msg_frame_contact(RECIPIENT, "to-plain"))
    dev.deliver(msg_frame_channel(3, "Alice: to-chan"))
    dev.local_slots.add(3)
    ok, ev = delegates(dev)
    assert not ok and any("NO contact message" in x for x in ev)


def test_delegates_fail_on_wrong_slot_or_line_format(dev):
    dev.deliver(msg_frame_contact(SENDER, "to-plain"))
    dev.deliver(msg_frame_channel(2, "Alice: to-chan"))
    dev.local_slots.add(3)
    ok, ev = delegates(dev)
    assert not ok and any("NO channel message on slot 3" in x for x in ev)
    dev.deliver(msg_frame_contact(SENDER, "to-plain"))
    dev.deliver(msg_frame_channel(3, "to-chan"))     # no "sender: " prefix
    assert not delegates(dev)[0]


def test_delegates_fail_when_the_send_is_not_refused(dev):
    deliver_good(dev)
    dev.local_slots.clear()
    ok, ev = delegates(dev)
    assert not ok and any("NOT refused" in x for x in ev)


def test_delegates_fail_on_other_error_code(dev):
    deliver_good(dev)
    dev.refuse_code = mc.ERR_NOT_FOUND
    assert not delegates(dev)[0]


def test_delegates_without_refusal_check_sends_nothing(dev):
    deliver_good(dev)
    ok, ev = delegates(dev, refusal=False)
    assert ok and dev.sent == []


# ---- assertion 2: ping ------------------------------------------------------------------------------------------------

def test_pong_format():
    p = cc.parse_pong("Rep-1: pong %s up 2d3h bat 4.05V temp -2.5C rx 120 tx 45 err 4" % V)
    assert p["name"] == "Rep-1" and p["ver"] == V and p["up"] == "2d3h" and p["temp"] == "-2.5C" and p["state"] == "err 4"
    assert cc.parse_pong("A: pong")["name"] == "A"
    assert cc.parse_pong("A: pong up 12s")["up"] == "12s"
    for bad in ("A: pong v1 up soon", "A: pung", "pong", "A: pong rx 1 tx 2", "A: pong v1 bat 4V"):
        assert cc.parse_pong(bad) is None, bad


def ping_dev(dev):
    dev.responders = [["Rep-1", 12.0, None], ["Room-2", 25.0, None]]
    return dev


def run_ping(dev, **kw):
    a = dict(slot=2, name="Rep-1", expect=["Rep-1", "Room-2"])
    a.update(kw)
    return cc.check_ping(dev.c, **a)


def test_ping_pass(dev):
    ok, ev = run_ping(ping_dev(dev))
    assert ok, ev
    assert [s[2] for s in dev.sent] == ["ping", "ping Rep-1", "ping"]


def test_ping_fail_when_one_device_is_silent(dev):
    dev.responders = [["Rep-1", 12.0, None]]
    ok, ev = run_ping(dev)
    assert not ok and any("Room-2: 0 replies" in x for x in ev)


def test_ping_fail_on_duplicate_reply(dev):
    ping_dev(dev)
    dev.responders.append(["Rep-1", 20.0, None])
    ok, ev = run_ping(dev)
    assert not ok and any("Rep-1: 2 replies" in x for x in ev)


def test_ping_fail_when_second_broadcast_is_answered(dev):
    ping_dev(dev)
    real = dev.hear

    def forgetful(slot, text):   # a device that has no 5 minute limit
        for r in dev.responders:
            r[2] = None
        real(slot, text)
    dev.hear = forgetful
    ok, ev = run_ping(dev)
    assert not ok and any("UNEXPECTED replies" in x for x in ev)


def test_ping_fail_on_malformed_reply(dev):
    def malformed(slot, text):
        if text == "ping":
            dev.n += 1
            heapq.heappush(dev.q, (dev.clock.now + 3, dev.n, ("MSG", msg_frame_channel(slot, "Rep-1: pong v1 up soon"))))
    dev.hear = malformed
    ok, ev = run_ping(dev, expect=["Rep-1"])
    assert not ok and any("documented format" in x for x in ev)


def test_ping_named_reply_must_come_from_that_device(dev):
    dev.responders = [["Rep-1", 5.0, None], ["Rep-3", 5.0, None]]
    real = dev.hear

    def everyone(slot, text):    # a device answers `ping <name>` for any name
        if text.startswith("ping "):
            for n, *_ in dev.responders:
                dev.pending_pong(slot, n, 1.0)
            return
        real(slot, text)
    dev.hear = everyone
    ok, ev = run_ping(dev, expect=["Rep-1", "Rep-3"])
    assert not ok and any("expected exactly one from Rep-1" in x for x in ev)


def test_ping_second_broadcast_after_five_minutes_is_not_asserted(dev):
    ping_dev(dev)
    t = iter([1000.0, 1400.0, 1400.0])
    ok, ev = run_ping(dev, clock=lambda: next(t))
    assert not ok and any("more than 5 minutes" in x for x in ev)


# ---- assertion 3: dm-ack ----------------------------------------------------------------------------------------------

def test_dm_ack_pass(dev):
    ok, ev = cc.check_dm_ack(dev.c, RECIPIENT[:6].hex(), "hello", 12)
    assert ok, ev
    assert any("streams subscribed: 7 of 12" in x for x in ev)      # the fake refuses five private streams
    assert any("['transmitted', 'acked']" in x for x in ev)
    assert any("PUSH_CODE_SEND_CONFIRMED for this send: none" in x for x in ev)


def test_dm_ack_fail_without_acked_event(dev):
    dev.events_on_send = ["transmitted"]
    ok, ev = cc.check_dm_ack(dev.c, RECIPIENT[:6].hex(), "hello", 3, wait_s=20)
    assert not ok and any("['transmitted']" in x for x in ev)


def test_dm_ack_fail_when_the_stock_app_is_told_of_an_interface_send(dev):
    dev.iface_push = True
    dev.ack_delay = 6.0   # the push comes with the `acked` event (2 + 4 s), inside the check's 1 s look after it
    ok, ev = cc.check_dm_ack(dev.c, RECIPIENT[:6].hex(), "hello", 3)
    assert not ok and any("the stock app was told" in x for x in ev)


def test_dm_ack_fail_without_an_ack_code(dev):
    real = dev.iface

    def no_ack(req):
        if req["op"] == "message.send":
            dev.start_dm = lambda push=True: b"\x00\x00\x00\x00"
        real(req)
    dev.iface = no_ack
    ok, ev = cc.check_dm_ack(dev.c, RECIPIENT[:6].hex(), "hello", 3)
    assert not ok and any("no ACK code" in x for x in ev)


def test_dm_ack_native_fail_without_ack_push(dev):
    dev.ack_delay = None
    ok, ev = cc.check_dm_ack(dev.c, RECIPIENT[:6].hex(), "hello", 3, wait_s=20, native=True)
    assert not ok and any("none matching" in x for x in ev)


def test_dm_ack_native_ignores_a_push_for_another_message(dev):
    dev.ack_delay = None
    dev.out(bytes([mc.PUSH_SEND_CONFIRMED]) + b"\xff\xff\xff\xff" + bytes(4), 1.0)
    ok, ev = cc.check_dm_ack(dev.c, RECIPIENT[:6].hex(), "hello", 3, wait_s=20, native=True)
    assert not ok


def test_dm_ack_unknown_recipient(dev):
    ok, ev = cc.check_dm_ack(dev.c, "000000000000", "hello", 3)
    assert not ok and "0 matching" in ev[0]


def test_dm_ack_native_path_needs_only_the_sent_code_and_push(dev):
    ok, ev = cc.check_dm_ack(dev.c, RECIPIENT[:6].hex(), "hello", 2, native=True)
    assert ok, ev
    assert any(x.startswith("RESP_CODE_SENT") for x in ev) and not any("message events" in x for x in ev)


# ---- the debug ring after a check (--key) -----------------------------------------------------------------------------------

def entry(seq, ev, **members):
    return dict({"seq": seq, "up_ms": seq * 1000, "ts": None, "sub": "msg", "ev": ev}, **members)


TX = entry(4, "tx", id="01234567", path="flood", hops=0)
ACK = entry(6, "ack", id="01234567", dir="in", ms=4321)


class RingDevice:
    """The fake Companion with a debug ring that answers a signed debug.list (or refuses it), two entries a page."""

    def __init__(self, dev, adds, refuse=None):
        self.dev, self.adds, self.refuse, self.real, self.signed = dev, adds, refuse, dev.iface, 0
        self.ring = [{"seq": 0, "up_ms": 1, "ts": None, "sub": "boot", "ev": "reset", "code": None, "name": "poweron"},
                     entry(1, "tx", id="01234567", path="flood", hops=0), entry(2, "ack", id="01234567", dir="in", ms=1)]
        dev.iface = self.iface

    def iface(self, req):
        if "mecon_auth" in req:
            body = json.loads(req["body"])
            assert body["op"] == "debug.list" and body["job_id"] > 7 and body["channel_nonce"]
            self.signed += 1
            if self.refuse:
                return self.dev.reply({"v": 1, "id": body["id"], "status": "refused", "error": self.refuse})
            frm = body["args"]["from"]
            page = [e for e in self.ring if e["seq"] >= frm][:2]
            nxt = page[-1]["seq"] + 1 if page and page[-1] is not self.ring[-1] else None
            return self.dev.reply({"v": 1, "id": body["id"], "status": "ok", "result": {"entries": page, "next": nxt}})
        if req["op"] == "hello":
            return self.dev.reply({"v": 1, "id": req["id"], "status": "ok", "result": {"node_key": "ab" * 32, "channel_nonce": "cd" * 16}})
        if req["op"] == "deployment.get":
            return self.dev.reply({"v": 1, "id": req["id"], "status": "ok", "result": {
                "state": "provisioned", "deployment_id": "ef" * 16, "authority_revision": 1,
                "members": [{"instance_id": mecon_debug.test_key().instance_id, "mark": 7}]}})
        self.real(req)
        if req["op"] == "message.send":
            self.ring += self.adds


def dm_with_ring(dev, adds, refuse=None):
    r = RingDevice(dev, adds, refuse)
    ok, ev = cc.with_ring(dev.c, mecon_debug.test_key(), lambda: cc.check_dm_ack(dev.c, RECIPIENT[:6].hex(), "hello", 2),
                          lambda es, seen: cc.ring_after_dm_ack(es, cc._sent_hash(seen)))
    return ok, ev, r


def test_dm_ack_finds_its_message_and_acknowledgement_in_the_ring(dev):
    ok, ev, r = dm_with_ring(dev, [TX, ACK])
    assert ok, ev
    assert r.signed > 2 and any("arrived after 4321 ms" in x for x in ev)
    assert not any("ms=1" == x.split()[-1] for x in ev)   # what the ring held before is not the check's


@pytest.mark.parametrize("adds", [[], [TX], [ACK], [dict(TX, id="99999999"), dict(ACK, id="99999999")], [dict(TX, fwd=True), ACK],
                                  [TX, dict(ACK, dir="out")]])
def test_dm_ack_fails_when_the_ring_lacks_its_trace(dev, adds):
    ok, ev, _ = dm_with_ring(dev, adds)
    assert not ok and any(x.startswith("debug ring:") for x in ev), ev


def test_a_ring_that_cannot_be_read_is_a_fail_with_the_reason(dev):
    ok, ev, _ = dm_with_ring(dev, [TX, ACK], refuse="untrusted-transport")
    assert not ok and ev == ["debug ring not read: debug.list: refused untrusted-transport"]


def test_the_ring_after_ping_needs_a_message_sent_and_one_opened():
    tx, rx = entry(1, "tx", id="0" * 8, path="channel", hops=0), entry(2, "rx", id="1" * 8, path="channel", hops=1, rssi=-80, snr=5)
    assert cc.ring_after_ping([tx, rx])[0]
    for es in ([], [tx], [rx], [tx, dict(rx, fwd=True)], [dict(tx, fwd=True), rx], [tx, dict(rx, path="direct")]):
        assert not cc.ring_after_ping(es)[0], es


# ---- BLE helpers (no bleak, no radio) ----------------------------------------------------------------------------------------

def test_read_pin_needs_a_private_file(tmp_path):
    f = tmp_path / "pin"
    f.write_text("123456\n")
    os.chmod(f, 0o644)
    with pytest.raises(ble_transport.BleError, match="mode 600"):
        ble_transport.read_pin(str(f))
    os.chmod(f, 0o600)
    assert ble_transport.read_pin(str(f)) == "123456"
    f.write_text("12ab\n")
    with pytest.raises(ble_transport.BleError) as e:
        ble_transport.read_pin(str(f))
    assert "12ab" not in str(e.value)


def test_bluetoothctl_lines():
    k = ble_transport.classify_bluetoothctl_line
    assert k("[agent] Enter passkey (number in 0-999999): ") == "passkey"
    assert k("\x1b[0;94m[agent]\x1b[0m Request passkey") == "passkey"
    assert k("[CHG] Device AA:BB Paired: yes\nPairing successful") == "done"
    assert k("Failed to pair: org.bluez.Error.AuthenticationFailed") == "failed"
    assert k("[NEW] Device AA:BB:CC:DD:EE:FF Name") is None


def test_transport_construction_and_frame_limit():
    with pytest.raises(ValueError):
        ble_transport.BleTransport()
    with pytest.raises(ValueError):
        ble_transport.BleTransport(name="a", address="b")
    t = ble_transport.BleTransport(name="x")
    assert t.read_frame(0.01) is None
    with pytest.raises(ble_transport.BleError, match="exceeds"):
        t.send_frame(bytes(ble_transport.MAX_FRAME_SIZE + 1))
    assert ble_transport.MAX_FRAME_SIZE == mc.MAX_FRAME_SIZE
    assert ble_transport.RX_UUID.endswith("e0a9-e50e24dcca9e") and ble_transport.SERVICE_UUID.startswith("6e400001")


# ---- a Repeater: login, status, a command line (MyMesh.cpp, onContactResponse) -------------------------------------------

SERVER = bytes.fromhex("5e0000000001") + bytes(26)
VER_TEXT = V + " (Build: 1 Jan 2026)"


def login_push(prefix, ok=True, admin=1):
    if not ok:
        return bytes([mc.PUSH_LOGIN_FAIL, 0]) + prefix[:6]
    return bytes([mc.PUSH_LOGIN_SUCCESS, admin]) + prefix[:6] + struct.pack("<I", 1760000000) + bytes([3 if admin else 0, 2])


def status_push(prefix, pad=4):
    values = (4100, 0, -110, -42, 5, 6, 7, 8, 9, 10, 11, 12, 0, 26, 1, 2, 13, 14)
    return bytes([mc.PUSH_STATUS_RESPONSE, 0]) + prefix[:6] + mc.REPEATER_STATS.pack(*values) + bytes(pad)


class ServerFake:
    """A Companion with one Repeater contact: ``answers`` are the pushes and the reply its requests draw."""

    def __init__(self, password="pw-1234", admin=1, ver=VER_TEXT, ctype=2):
        self.password, self.admin, self.ver, self.ctype = password, admin, ver, ctype
        self.q, self.msgs, self.sent = [], [], []
        self.login_answer = None      # a frame to answer any login with

    def send_frame(self, f):
        f = bytes(f)
        self.sent.append(f)
        sent = bytes([mc.RESP_SENT, 0]) + bytes(4) + struct.pack("<I", 1000)
        c = f[0]
        if c == mc.CMD_GET_CONTACTS:
            self.q += [bytes([mc.RESP_CONTACTS_START]) + struct.pack("<I", 1),
                       bytes([mc.RESP_CONTACT]) + SERVER + bytes([self.ctype, 0, 0xFF]) + bytes(64) +
                       b"Hill".ljust(32, b"\0") + bytes(16), bytes([mc.RESP_END_OF_CONTACTS]) + bytes(4)]
        elif c == mc.CMD_SEND_LOGIN:
            self.q.append(sent)
            if self.login_answer:
                self.q.append(self.login_answer)
            elif f[33:].decode() == self.password:
                self.q.append(login_push(f[1:7], admin=self.admin))
        elif c == mc.CMD_SEND_STATUS_REQ:
            self.q += [sent, status_push(f[1:7])]
        elif c == mc.CMD_SEND_TXT_MSG:
            self.q.append(sent)
            if self.ver is not None and self.admin:
                self.msgs.append(msg_frame_contact(SERVER, self.ver, txt_type=mc.TXT_TYPE_CLI_DATA))
                self.q.append(bytes([mc.PUSH_MSG_WAITING]))
        elif c == mc.CMD_SYNC_NEXT_MESSAGE:
            self.q.append(self.msgs.pop(0) if self.msgs else bytes([mc.RESP_NO_MORE_MESSAGES]))

    def read_frame(self, timeout):
        return self.q.pop(0) if self.q else None


def server(**kw):
    fake = ServerFake(**kw)
    return fake, mc.Companion(fake.send_frame, fake.read_frame)


def repeater_check(c, who="Hill", password="pw-1234"):
    return cc.check_repeater(c, who, password, timeout=0.05, cli_timeout=0.05)


def test_server_frames_are_as_the_firmware_reads_them():
    assert mc.encode_login(SERVER, "pw") == bytes([26]) + SERVER + b"pw"
    assert mc.encode_status_req(SERVER) == bytes([27]) + SERVER
    assert mc.encode_send_cli(SERVER, "ver") == bytes([2, 1, 0, 0, 0, 0, 0]) + SERVER[:6] + b"ver"
    with pytest.raises(ValueError):
        mc.encode_login(SERVER[:6], "pw")


def test_login_pushes_decode():
    r = mc.parse_login(login_push(SERVER))
    assert r == {"ok": True, "is_admin": True, "prefix": SERVER[:6], "server_time": 1760000000, "permissions": 3,
                 "fw_ver_level": 2}
    assert mc.parse_login(login_push(SERVER, ok=False)) == {"ok": False, "prefix": SERVER[:6]}
    assert mc.parse_login(bytes([mc.PUSH_LOGIN_SUCCESS, 0]) + SERVER[:6]) == {"ok": True, "is_admin": False, "prefix": SERVER[:6]}


def test_status_push_decodes_past_the_block_padding():
    s = mc.parse_status(status_push(SERVER, pad=4))
    assert mc.REPEATER_STATS.size == 56
    assert (s["batt_mv"], s["noise_floor"], s["last_rssi"], s["packets_recv"], s["up_time_s"]) == (4100, -110, -42, 5, 8)
    assert (s["last_snr"], s["direct_dups"], s["rx_air_time_s"], s["recv_errors"]) == (6.5, 1, 13, 14)
    with pytest.raises(mc.CompanionError):
        mc.parse_status(status_push(SERVER, pad=0)[:-1])


def test_the_repeater_check_reads_every_step_and_prints_no_password():
    fake, c = server()
    ok, ev = repeater_check(c, who="5E00")
    assert ok, ev
    assert [ln.split(":")[0] for ln in ev] == ["PASS contact", "PASS login", "PASS status", "PASS ver"]
    assert VER_TEXT in ev[3] and "batt_mv=4100" in ev[2] and not any("pw-1234" in ln for ln in ev)


def test_the_repeater_check_fails_a_refused_or_unanswered_login():
    fake, c = server()
    fake.login_answer = login_push(SERVER, ok=False)
    ok, ev = repeater_check(c)
    assert not ok and ev[1] == "FAIL login: refused by the server", ev
    fake, c = server()
    ok, ev = repeater_check(c, password="wrong")
    assert not ok and ev[1].startswith("FAIL login: no answer"), ev
    assert not any(f[0] == mc.CMD_SEND_STATUS_REQ for f in fake.sent)


def test_a_login_push_from_another_server_is_not_this_answer():
    fake, c = server()
    fake.login_answer = login_push(bytes.fromhex("0badc0de0001"))
    assert c.login(SERVER, "pw-1234", timeout=0.05) is None


def test_an_old_reply_is_not_taken_for_this_command():
    fake, c = server(ver=None)
    fake.msgs.append(msg_frame_contact(SERVER, VER_TEXT, txt_type=mc.TXT_TYPE_CLI_DATA))
    assert c.run_cli(SERVER, "ver", timeout=0.05) is None


def test_a_plain_message_from_the_repeater_is_not_the_reply():
    fake, c = server(ver=None)
    send = fake.send_frame

    def send_frame(f):
        send(f)
        if f[0] == mc.CMD_SEND_TXT_MSG:
            fake.msgs.append(msg_frame_contact(SERVER, VER_TEXT))
    c = mc.Companion(send_frame, fake.read_frame)
    assert c.run_cli(SERVER, "ver", timeout=0.05) is None


def test_the_repeater_check_fails_an_unusable_ver_answer():
    fake, c = server(ver="Unknown command")
    ok, ev = repeater_check(c)
    assert not ok and ev[3] == "FAIL ver: 'Unknown command'", ev
    fake, c = server(admin=0)
    ok, ev = repeater_check(c)
    assert not ok and "not an administrator" in ev[3], ev


def test_the_repeater_check_needs_one_repeater_contact():
    fake, c = server(ctype=1)
    ok, ev = repeater_check(c)
    assert not ok and "not a Repeater" in ev[0], ev
    assert not any(f[0] == mc.CMD_SEND_LOGIN for f in fake.sent)
    fake, c = server()
    ok, ev = repeater_check(c, who="nobody")
    assert not ok and "0 matching" in ev[0], ev


def test_the_checks_take_exactly_one_of_port_name_and_address(capsys):
    for argv in (["repeater", "--repeater", "ab", "--password", "x"],
                 ["--port", "/dev/nonexistent", "--name", "n", "repeater", "--repeater", "ab", "--password", "x"],
                 ["--port", "/dev/nonexistent", "--address", "a", "repeater", "--repeater", "ab", "--password", "x"]):
        with pytest.raises(SystemExit) as e:
            cc.main(argv)
        assert e.value.code == 2
        assert "exactly one of --port, --name and --address" in capsys.readouterr().err


def test_a_usb_port_alone_is_enough_and_a_missing_one_fails_cleanly(capsys):
    assert cc.main(["--port", "/dev/nonexistent-mecon-port", "repeater", "--repeater", "ab", "--password", "x"]) == 2
    out = capsys.readouterr().out
    assert "FAIL repeater" in out and "could not open the Companion over USB" in out


def test_a_usb_port_waits_longer_for_the_repeater_answers(monkeypatch):
    seen = {}

    def fake_open(a):
        seen.update(timeout=a.timeout_s, cli=a.cli_timeout_s)
        raise OSError("stop here")
    monkeypatch.setattr(cc, "_open", fake_open)
    base = ["repeater", "--repeater", "ab", "--password", "x"]
    cc.main(["--port", "/dev/x"] + base)
    assert seen == {"timeout": cc.USB_TIMEOUT_S, "cli": cc.USB_CLI_TIMEOUT_S}
    cc.main(["--name", "n"] + base)
    assert seen == {"timeout": 30.0, "cli": 60.0}
    cc.main(["--port", "/dev/x"] + base + ["--timeout-s", "5", "--cli-timeout-s", "7"])
    assert seen == {"timeout": 5.0, "cli": 7.0}
