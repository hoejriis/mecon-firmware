"""tools/mecon_debug.py against a fake enrolled device (mecon-firmware Issue #128; the contract is docs/contract/DEBUG.md).

The fake speaks the 0x7F interface frames of tools/mecon_iface.py and checks signatures the way the firmware does
(AUTHORITY.md sections 3.3, 7 and 8, with the public test keys). What it cannot show: a real port, a real board's
reset behaviour, the real firmware's event timing.
"""
import base64
import json
import os
import stat
import sys

import pytest
from datetime import datetime, timezone

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, os.path.join(HERE, "..", "..", "sim"))
import ed25519_ref  # noqa: E402
import mecon_debug  # noqa: E402
import mecon_iface  # noqa: E402

V = json.load(open(os.path.join(HERE, "..", "..", "test", "fixtures", "deployment_authority_public_v1.json")))
SEED_A = V["keys"]["instance a"]["seed_hex"]
PUB_A = V["keys"]["instance a"]["public_key"]
INST_A = V["instance_ids"]["a"]
DEP = V["deployment_id"]
NODE_SEED = bytes.fromhex(V["keys"]["device node"]["seed_hex"])
NODE_KEY = V["keys"]["device node"]["public_key"]

HISTORY = [{"seq": 0, "up_ms": 12, "ts": None, "sub": "boot", "ev": "reset", "code": 1, "name": "poweron"},
           {"seq": 1, "up_ms": 2200, "ts": None, "sub": "wifi", "ev": "scan", "heard": 3, "profiles": [], "ms": 1800}]
LIVE = [{"seq": 2, "up_ms": 5100, "ts": 1790001200, "sub": "wifi", "ev": "join", "profile": 0, "ssid": "lab", "blind": True},
        {"seq": 3, "up_ms": 9100, "ts": 1790001204, "sub": "wifi", "ev": "drop", "profile": 0, "code": 201, "name": "not-found"},
        {"seq": 4, "up_ms": 9105, "ts": 1790001204, "sub": "wifi", "ev": "backoff", "ms": 30000, "why": "none-heard",
         "dropped": 2, "cut": True}]


class Clock:
    def __init__(self):
        self.now = 1790001000.0

    def time(self):
        return self.now


class FakeDevice:
    """An enrolled device on a virtual clock, behind send_frame/read_frame. Every signed request is verified against the
    member's key; the rules are the contract's: a private stream's sub.start needs the nonce and no job id, every other
    signed operation needs a job id above the member's mark."""

    def __init__(self, clock, mark=7, enrolled=True, history=HISTORY, live=LIVE):
        self.clock, self.mark, self.enrolled = clock, mark, enrolled
        self.history, self.live = [dict(h) for h in history], [dict(e) for e in live]   # own copies: the live list is consumed
        self.rx = mecon_iface.Reassembler()
        self.out = []        # frames to the host
        self.requests = []   # (op, body dict, wrapper or None) in order
        self.subscribed = False
        self.seq = 0
        self.nonces = 0          # each hello issues a fresh nonce; a nonce is accepted once
        self.live_nonce = None

    # the transport the tool sees
    def send_frame(self, f):
        msg = self.rx.feed(f)
        if msg is not None:
            self.handle(json.loads(msg.decode()))

    def read_frame(self, timeout):
        if self.out:
            return self.out.pop(0)
        if self.subscribed and self.live:
            self.clock.now += 1.0
            self.emit(self.live.pop(0))
            return self.out.pop(0)
        self.clock.now += timeout
        return None

    def reply(self, obj):
        for f in mecon_iface.fragment(json.dumps(obj, separators=(",", ":")).encode(), 0x55):
            self.out.append(f)

    def emit(self, entry):
        self.seq += 1
        self.reply({"v": 1, "ev": "debug", "seq": self.seq, "epoch": 1, "ts": int(self.clock.now), "data": entry})

    # the device
    def handle(self, m):
        wrapper = None
        if "mecon_auth" in m:
            wrapper, body = m, json.loads(m["body"])
            ok = ed25519_ref.verify(bytes.fromhex(PUB_A), mecon_debug.DOMAIN + m["body"].encode(),
                                    base64.b64decode(m["sig"]))
            if not ok or body.get("issuer") != INST_A or body.get("deployment_id") != DEP \
                    or body.get("target_public_key") != NODE_KEY or body.get("authority_revision") != 1:
                return self.reply({"v": 1, "id": body.get("id", ""), "status": "refused", "error": "bad_signature"})
        else:
            body = m
        op, args, rid = body.get("op"), body.get("args") or {}, body.get("id")
        self.requests.append((op, body, wrapper))
        if op == "hello":
            self.nonces += 1
            self.live_nonce = "%032x" % self.nonces
            return self.reply({"v": 1, "id": rid, "status": "ok", "result": {
                "role": "companion", "node_key": NODE_KEY, "channel_nonce": self.live_nonce,
                "capabilities": ["hello", "deployment.get", "stream.health", "stream.debug", "debug.list"]}})
        if op == "deployment.get":
            if not self.enrolled:
                return self.reply({"v": 1, "id": rid, "status": "ok", "result": {"state": "none"}})
            return self.reply({"v": 1, "id": rid, "status": "ok", "result": {
                "state": "provisioned", "deployment_id": DEP, "authority_epoch": 1, "authority_revision": 1,
                "members": [{"instance_id": INST_A, "admitted_revision": 1, "mark": self.mark}]}})
        signed_private = op == "sub.start" and args.get("stream") == "debug"
        sensitive = signed_private or op in ("debug.list", "diag.wifi.scan")   # the reply is private: the nonce too
        if op in ("sub.start", "sub.stop", "debug.list", "diag.wifi.scan"):
            if self.enrolled and wrapper is None:
                return self.reply({"v": 1, "id": rid, "status": "refused", "error": "enrolled-unsigned"})
            if wrapper is not None:
                job = body.get("job_id")
                if signed_private and job is not None:
                    return self.reply({"v": 1, "id": rid, "status": "refused", "error": "bad_channel_nonce"})
                if not signed_private:
                    if job is None or not 1 <= job <= 4294967294:
                        return self.reply({"v": 1, "id": rid, "status": "refused", "error": "unauthenticated"})
                    if job <= self.mark:
                        return self.reply({"v": 1, "id": rid, "status": "refused",
                                           "error": "replay" if job < self.mark else "duplicate"})
                if sensitive:
                    if body.get("channel_nonce") != self.live_nonce or self.live_nonce is None:
                        return self.reply({"v": 1, "id": rid, "status": "refused", "error": "bad_channel_nonce"})
                    self.live_nonce = None   # used once
                elif "channel_nonce" in body:
                    return self.reply({"v": 1, "id": rid, "status": "invalid", "error": "bad-args"})
                if not signed_private:
                    self.mark = job
        if op == "sub.start":
            self.reply({"v": 1, "id": rid, "status": "ok", "result": {"stream": "debug", "lifetime_s": args["lifetime_s"]}})
            self.subscribed = True
            for h in self.history:
                self.emit(dict(h, history=True))
            return None
        if op == "sub.stop":
            self.subscribed = False
            return self.reply({"v": 1, "id": rid, "status": "ok", "result": {"stream": "debug"}})
        if op == "debug.list":
            entries = self.history if args["boot"] == "this" else [dict(h, seq=h["seq"] + 100) for h in self.history]
            frm = args["from"]
            page = entries[frm:frm + 1]
            nxt = frm + 1 if frm + 1 < len(entries) else None
            return self.reply({"v": 1, "id": rid, "status": "ok", "result": {"boot": args["boot"], "entries": page, "next": nxt}})
        if op == "diag.wifi.scan":
            nets = [{"ssid": "lab", "bssid": "aa:bb:cc:dd:ee:01", "channel": 6, "rssi": -61, "auth": "wpa2", "profile": 0},
                    {"ssid": "", "bssid": "aa:bb:cc:dd:ee:02", "channel": 11, "rssi": -80, "auth": "wpa3", "profile": None}]
            frm = args["from"]
            return self.reply({"v": 1, "id": rid, "status": "ok", "result": {"age_s": 4, "networks": nets[frm:frm + 1],
                                                                            "next": frm + 1 if frm + 1 < len(nets) else None}})
        return self.reply({"v": 1, "id": rid, "status": "unknown-op"})


def tool(tmp_path, dev, clock, key=True):
    client = mecon_iface.IfaceClient(dev.send_frame, dev.read_frame, id_prefix="t")
    lines = []
    k = None
    if key:
        p = tmp_path / "member.json"
        p.write_text(json.dumps({"seed_hex": SEED_A, "instance_id": INST_A}))
        p.chmod(0o600)
        k = mecon_debug.load_key(str(p))
    d = mecon_debug.Debugger(client, k, out=lines.append, clock=clock.time)
    d.hello()
    d.deployment()
    return d, lines


def test_a_signed_stream_prints_the_history_then_the_live_entries(tmp_path):
    clock = Clock()
    dev = FakeDevice(clock)
    d, lines = tool(tmp_path, dev, clock)
    assert d.stream(3) == 0
    start = [r for r in dev.requests if r[0] == "sub.start"][0]
    body, wrapper = start[1], start[2]
    assert wrapper is not None and "job_id" not in body and body["channel_nonce"] == "%032x" % dev.nonces
    assert body["args"] == {"stream": "debug", "lifetime_s": 3}
    assert list(body) == ["v", "id", "op", "args", "issuer", "deployment_id", "authority_revision", "issued_at",
                          "target_public_key", "channel_nonce"]
    events = [ln for ln in lines if "/" in ln.split(" ")[1:2][0]] if len(lines) > 2 else []
    assert events[0] == "up=0.012s boot/reset code=1 name=\"poweron\" [history]"
    assert events[1] == "up=2.200s wifi/scan heard=3 ms=1800 profiles=[] [history]"
    t0 = datetime.fromtimestamp(1790001200, timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    t4 = datetime.fromtimestamp(1790001204, timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    assert t0.endswith("Z") and t0 != t4
    assert events[2] == t0 + " wifi/join blind=true profile=0 ssid=\"lab\""
    assert events[3] == t4 + " wifi/drop code=201 name=\"not-found\" profile=0"
    assert events[4] == t4 + " wifi/backoff ms=30000 why=\"none-heard\" [dropped 2] [cut]"
    assert lines[-1] == "5 debug events"
    joined = "\n".join(lines)
    assert SEED_A not in joined and SEED_A[:16] not in joined


def test_without_a_key_an_enrolled_device_refuses_and_the_tool_says_so(tmp_path):
    clock = Clock()
    dev = FakeDevice(clock)
    d, lines = tool(tmp_path, dev, clock, key=False)
    assert d.stream(3) == mecon_debug.REFUSED
    assert lines == ["sub.start debug: refused enrolled-unsigned"]
    assert [r[2] for r in dev.requests] == [None, None, None]


def test_with_a_key_on_a_device_in_no_deployment_the_requests_go_unsigned_and_the_tool_says_so(tmp_path):
    clock = Clock()
    dev = FakeDevice(clock, enrolled=False)
    d, lines = tool(tmp_path, dev, clock)
    assert lines == ["the device holds no Deployment: requests go unsigned (the cable is answered), the key is not used"]
    assert d.stream(3) == 0
    start = [r for r in dev.requests if r[0] == "sub.start"][0]
    assert start[2] is None and "mecon_auth" not in start[1]
    assert lines[-1] == "5 debug events"


def test_request_ids_differ_within_one_second(tmp_path):
    clock = Clock()
    dev = FakeDevice(clock)
    d, lines = tool(tmp_path, dev, clock)
    ids = {d.wrap("debug.list", {"boot": "this", "from": 0}, job=8 + i, nonce="0" * 32)[1] for i in range(3)}
    assert len(ids) == 3


def test_debug_list_numbers_its_jobs_above_the_mark_and_follows_the_pages(tmp_path):
    clock = Clock()
    dev = FakeDevice(clock, mark=7)
    d, lines = tool(tmp_path, dev, clock)
    assert d.list_ring("previous") == 0
    pages = [r[1] for r in dev.requests if r[0] == "debug.list"]
    assert [b["job_id"] for b in pages] == [8, 9]
    assert [len(b["channel_nonce"]) for b in pages] == [32, 32] and pages[0]["channel_nonce"] != pages[1]["channel_nonce"]
    ops = [r[0] for r in dev.requests]
    assert ops[-4:] == ["hello", "debug.list", "hello", "debug.list"]   # a fresh nonce before each page
    assert [r[1]["args"] for r in dev.requests if r[0] == "debug.list"] == [
        {"boot": "previous", "from": 0}, {"boot": "previous", "from": 1}]
    assert lines[-1] == "2 entries (boot previous)" and lines[0].startswith("up=0.012s boot/reset")


def test_a_replay_refusal_reads_the_mark_again_and_signs_afresh_never_the_same_bytes(tmp_path):
    clock = Clock()
    dev = FakeDevice(clock, mark=7)
    d, lines = tool(tmp_path, dev, clock)
    dev.mark = 40          # another manager session moved the mark after we read it
    assert d.list_ring("this") == 0
    sent = [r for r in dev.requests if r[0] == "debug.list"]
    assert [r[1]["job_id"] for r in sent] == [8, 41, 42]
    assert len({r[2]["sig"] for r in sent}) == 3


def test_a_wrong_nonce_is_reported_as_the_device_refuses_it(tmp_path):
    clock = Clock()
    dev = FakeDevice(clock)
    d, lines = tool(tmp_path, dev, clock)
    dev.live_nonce = None            # the link's nonce is gone (the device dropped it); hello now gives a stale one
    real_hello = dev.handle

    def stale_hello(m):
        real_hello(m)
        if m.get("op") == "hello":
            dev.live_nonce = "f" * 32   # what the device will accept differs from what it told the host
    dev.handle = stale_hello
    assert d.stream(3) == mecon_debug.REFUSED
    assert lines == ["sub.start debug: refused bad_channel_nonce"]


def test_the_scan_lists_each_network(tmp_path):
    clock = Clock()
    dev = FakeDevice(clock)
    d, lines = tool(tmp_path, dev, clock)
    assert d.scan(True) == 0
    # a fresh scan is asked for on the first page only, so the second page indexes the same list
    scans = [r[1] for r in dev.requests if r[0] == "diag.wifi.scan"]
    assert [b["args"] for b in scans] == [{"fresh": True, "from": 0}, {"fresh": False, "from": 1}]
    assert all("job_id" in b and len(b["channel_nonce"]) == 32 for b in scans)
    assert lines[0] == "scan age 4 s" and lines[1].startswith('"lab"') and "rssi=-61" in lines[1]
    assert lines[2].startswith('""') and "ch=11" in lines[2] and lines[-1] == "2 networks"


def test_the_key_file_is_checked_and_the_instance_id_derived_when_absent(tmp_path):
    p = tmp_path / "k.json"
    p.write_text(json.dumps({"seed_hex": SEED_A}))
    p.chmod(0o644)
    with pytest.raises(mecon_debug.DebugError, match="0600"):
        mecon_debug.load_key(str(p))
    p.chmod(0o600)
    k = mecon_debug.load_key(str(p))
    assert k.public_key == PUB_A and len(k.instance_id) == 32 and k.instance_id != INST_A  # the test ids are not derived
    assert SEED_A not in repr(k)
    p.write_text(json.dumps({"seed_hex": "zz"}))
    with pytest.raises(mecon_debug.DebugError, match="seed_hex"):
        mecon_debug.load_key(str(p))
    q = tmp_path / "link.json"
    os.symlink(str(p), str(q))
    with pytest.raises(mecon_debug.DebugError, match="regular file"):
        mecon_debug.load_key(str(q))
    assert stat.S_ISLNK(os.lstat(str(q)).st_mode)


def test_a_key_reproduces_the_fixture_signature_byte_for_byte():
    # the public vector is signed by instance b; the tool's own --test-keys uses instance a
    k = mecon_debug.Key(bytes.fromhex(V["keys"]["instance b"]["seed_hex"]), V["instance_ids"]["b"])
    wire = json.loads(V["iface_request"]["wire"])
    assert wire["issuer"] == k.instance_id
    assert mecon_debug.test_key().instance_id == INST_A
    sig = base64.b64encode(k.sign(mecon_debug.DOMAIN + wire["body"].encode())).decode()
    assert sig == wire["sig"]
    assert (mecon_debug.DOMAIN + wire["body"].encode()).hex() == V["iface_request"]["signed_bytes_hex"]


def test_format_event_without_a_clock_uses_uptime_and_marks_everything():
    line = mecon_debug.format_event({"seq": 3, "up_ms": 1500, "ts": None, "sub": "mqtt", "ev": "session", "code": None,
                                     "ok": False, "profile": 1, "history": True, "dropped": 1, "cut": True})
    assert line == "up=1.500s mqtt/session code=null ok=false profile=1 [history] [dropped 1] [cut]"
