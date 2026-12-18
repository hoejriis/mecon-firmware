"""tools/bench/lora_manage.py against a fake manager Companion and a fake target (LORA_MANAGEMENT.md on the USB frames).

The fake speaks the native frames and the interface frames of the real Companion and models a target that verifies the
public test authority's signatures, keeps a result per job, and answers over LoRa. What it cannot show: a real radio, duty
windows, the real firmware's timing."""
import json
import os
import struct
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "bench"))
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, os.path.join(HERE, "..", "..", "sim"))
import ed25519_ref  # noqa: E402
import lora_manage as lm  # noqa: E402
import mecon_iface  # noqa: E402
import mecon_report  # noqa: E402
import meshcore_companion as mc  # noqa: E402
import radio_guard  # noqa: E402

MGR_KEY = "ab" * 32
TARGET = "cd" * 32
SEED = bytes(range(32))
TARGET_KEY = ed25519_ref.public_key(SEED).hex()


def self_info(freq_khz, bw_hz):
    return bytes([mc.RESP_SELF_INFO, 1, 20, 22]) + bytes(32) + bytes(12) + struct.pack("<II", freq_khz, bw_hz) + bytes(8)


def report(seed=SEED, tamper=False):
    body = bytes([0x1E, 1, 1]) + struct.pack("<III", 1, 1, 0) + struct.pack("<IHH", 5, 100, 3700)
    sig = ed25519_ref.sign(seed, mecon_report.DOMAIN + body)
    if tamper:
        body = body[:-1] + b"\x00"
    return body + sig


class Fake:
    """The manager's Companion, with a target behind its radio."""

    def __init__(self, radio="868.3,125,10,5", freq=(868300, 125000), target_key=TARGET):
        self.radio, self.freq, self.target_key = radio, freq, target_key
        self.q, self.rx = [], mecon_iface.Reassembler()
        self.rf_requests = []       # (args) of every rf.request seen
        self.busy = 0               # answer this many rf.requests busy/duty first
        self.mute = False           # the target never answers
        self.name, self.results, self.xid = "orig", {}, 100
        self.standing, self.report_bytes = set(), report()
        self.report_delay_events = True
        self.reply_xid_offset = 0   # a reply under the wrong xid
        self.other_first = False    # an unrelated reply is heard first
        self.channel_ok = True
        self.ops = []

    # transport
    def send_frame(self, f):
        f = bytes(f)
        if f[0] == mecon_iface.FRAME_CODE:
            m = self.rx.feed(f)
            if m is not None:
                self.iface(json.loads(m))
        elif f[0] == mc.CMD_DEVICE_QUERY:
            self.q.append(bytes([mc.RESP_DEVICE_INFO, 14, 50, 8]) + bytes(4) + bytes(12) + bytes(40) + b"v1".ljust(20, b"\0"))
        elif f[0] == mc.CMD_APP_START:
            self.q.append(self_info(*self.freq))
        else:
            self.q.append(bytes([mc.RESP_ERR, 1]))

    def read_frame(self, timeout):
        return self.q.pop(0) if self.q else None

    def emit(self, obj):
        for fr in mecon_iface.fragment(json.dumps(obj, separators=(",", ":")).encode(), len(self.q) + 1):
            self.q.append(fr)

    def ev(self, data):
        self.emit({"v": 1, "ev": "rf", "data": data})

    # the manager's interface
    def iface(self, env):
        op, rid = env["op"], env["id"]
        if rid in getattr(self, "held_ids", ()):
            self.emit({"v": 1, "id": rid, "status": "invalid", "error": "id-in-use"})
            return
        if op == "hello":
            self.emit({"v": 1, "id": rid, "status": "ok", "result": {"node_key": MGR_KEY}})
        elif op == "config.get":
            self.emit({"v": 1, "id": rid, "status": "ok", "result": {"values": {"radio": self.radio} if self.radio else {}}})
        elif op in ("sub.start", "channel.put"):
            self.emit({"v": 1, "id": rid, "status": "ok", "result": {}})
        elif op == "rf.request":
            self.rf_requests.append(env["args"])
            if self.busy:
                self.busy -= 1
                assert len(self.rf_requests) < 3000, "the busy retry never ends"
                self.emit({"v": 1, "id": rid, "status": "busy", "error": "duty", "result": {"wait_s": 1}})
                return
            self.xid += 1
            self.emit({"v": 1, "id": rid, "status": "ok", "result": {"xid": self.xid, "frames": 2}})
            self.target_hears(env["args"])
        else:
            self.emit({"v": 1, "id": rid, "status": "unknown-op"})

    # the target
    def target_hears(self, args):
        msg = json.loads(args["message"])
        sender = args["to"] if "slot" not in args else args["to"][:16]
        if self.mute:
            return
        if self.other_first:
            self.ev({"from": sender, "xid": self.xid + 7, "message": json.dumps({"status": "ok", "result": {"who": "else"}})})
        if "mecon_auth" not in msg:
            reply = {"v": 1, "id": msg["id"], "status": "refused", "error": "unauthenticated"}
        else:
            body = json.loads(msg["body"])
            job = body["job_id"]
            if job in self.results:
                reply = self.results[job]
            else:
                reply = self.run(body)
                if body["op"] != "config.get":
                    self.results[job] = reply
        self.ev({"from": sender, "xid": self.xid + self.reply_xid_offset, "message": json.dumps(reply)})

    def run(self, body):
        op, args = body["op"], body.get("args") or {}
        self.ops.append(op)
        ok = {"v": 1, "id": body["id"], "op": op, "status": "ok", "job_id": body["job_id"]}
        if op == "config.apply":
            self.name = args["set"]["name"]
            return dict(ok, result={"complete": True})
        if op == "config.get":
            return dict(ok, result={"values": {"name": self.name}})
        if op == "report.now":
            self.ev({"from": self.target_key, "report": __import__("base64").b64encode(self.report_bytes).decode()})
            return dict(ok, result={"duty_held": False, "seq": 1})
        if op == "standing.put":
            self.standing.add(args["id"])
        if op == "standing.remove":
            self.standing.discard(args["id"])
        return dict(ok, result={})


def manager(fake, **kw):
    return lm.LoraManager(mc.Companion(fake.send_frame, fake.read_frame), poll_s=0.001, **kw)


def opened(fake=None, **kw):
    fake = fake or Fake()
    return fake, manager(fake, **kw).open()


# ---- the radio guard ----

def test_request_ids_do_not_reuse_ids_an_earlier_run_left_open_on_the_device():
    fake = Fake()
    fake.held_ids = {"b-%d" % i for i in range(1, 50)}   # an earlier process's ids, still held by the device
    m = manager(fake).open()
    assert m.radio == "868.3,125,10,5"


def test_open_is_asked_again_while_the_board_boots_and_gives_up_after_the_wait():
    class Booting:
        def __init__(self, silent):
            self.silent, self.calls = silent, 0
        def open(self):
            self.calls += 1
            if self.calls <= self.silent:
                raise TimeoutError("no reply to command 22")
            return "info"
    b = Booting(2)
    assert lm.open_when_booted(b, wait_s=5, retry_s=0) == "info" and b.calls == 3
    with pytest.raises(TimeoutError):
        lm.open_when_booted(Booting(10 ** 6), wait_s=0.05, retry_s=0.01)


def test_a_late_answer_from_an_earlier_try_is_dropped_before_the_next():
    class Late:
        def __init__(self):
            self.calls, self.waiting = 0, []
        def open(self):
            self.calls += 1
            if self.calls == 1:
                self.waiting = ["device-info"]      # the earlier try's answer, arriving late
                raise mc.CompanionError("app start answered 13: None")
            assert not self.waiting, "a stale answer was left for the next try"
            return "info"
        def pump(self, t):
            return self.waiting.pop(0) if self.waiting else None
    b = Late()
    assert lm.open_when_booted(b, wait_s=5, retry_s=0) == "info" and b.calls == 2


def test_fresh_ids_moves_a_counting_console_client_past_low_ids():
    import itertools
    class C:
        ids = itertools.count(1)
    c = lm.fresh_ids(C())
    assert next(c.ids) > 1000


@pytest.mark.parametrize("radio,freq", [("869.618,62.5,8,5", (869618, 62500)), ("869.525,250,7,5", (869525, 250000))])
def test_a_public_setting_is_refused_and_nothing_is_sent(radio, freq):
    fake = Fake(radio=radio, freq=freq)
    with pytest.raises(radio_guard.RadioGuardError):
        manager(fake).open()
    assert fake.rf_requests == []


def test_a_self_info_on_a_public_frequency_is_refused_even_if_the_radio_string_reads_private():
    fake = Fake(freq=(869618, 62500))
    with pytest.raises(radio_guard.RadioGuardError):
        manager(fake).open()
    assert fake.rf_requests == []


def test_a_private_band_with_another_sf_or_no_read_back_is_refused():
    with pytest.raises(radio_guard.RadioGuardError):
        manager(Fake(radio="868.3,125,9,5")).open()
    with pytest.raises(radio_guard.RadioGuardError):
        manager(Fake(radio="")).open()


def test_the_guard_holds_at_every_send_and_the_private_radio_sends():
    fake, m = opened()
    assert m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1)).status == "ok"
    fake.radio, fake.freq = "869.618,62.5,8,5", (869618, 62500)   # changed under the run
    fake.q.clear()
    m.c.self_info["freq_khz"] = 869618
    n = len(fake.rf_requests)
    with pytest.raises(radio_guard.RadioGuardError):
        m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 2))
    assert len(fake.rf_requests) == n


# ---- reply matching ----

def test_the_reply_is_matched_by_xid_and_sender():
    fake, m = opened()
    fake.other_first = True
    o = m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1))
    assert o.status == "ok" and o.reply["result"]["values"]["name"] == "orig" and o.xid == fake.xid and o.frames == 2


def test_a_reply_from_another_node_under_the_same_xid_is_not_taken():
    fake, m = opened()
    orig = fake.target_hears

    def stranger(args):
        orig(dict(args, to="ee" * 32))
    fake.target_hears = stranger
    assert m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1), timeout=0.3).status == "timeout"


def test_a_reply_under_another_xid_is_not_taken_and_times_out():
    fake, m = opened()
    fake.reply_xid_offset = 3
    o = m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1), timeout=0.3)
    assert o.status == "timeout" and o.reply is None


def test_a_channel_reply_is_matched_by_the_senders_prefix_and_slot_and_xid_are_passed_on():
    fake, m = opened()
    o = m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1), slot=1, xid=77, timeout=0.5)
    assert o.status == "ok"
    assert fake.rf_requests[-1]["slot"] == 1 and fake.rf_requests[-1]["xid"] == 77


# ---- busy and duty ----

def test_busy_duty_is_retried_until_the_request_goes():
    fake, m = opened()
    fake.busy = 3
    o = m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1))
    assert o.status == "ok" and len(fake.rf_requests) == 4


def test_the_busy_retry_is_bounded():
    fake, m = opened(busy_timeout=0.05)
    fake.busy = 10 ** 6
    o = m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1))
    assert o.status == "busy" and o.xid is None and o.rf == "request-busy"
    assert 2 <= len(fake.rf_requests) < 10 ** 4


def test_rf_busy_from_an_earlier_send_still_going_out_is_retried():
    fake, m = opened()
    orig, left = fake.iface, [3]

    def sending(env):
        if env["op"] == "rf.request" and left[0]:
            left[0] -= 1
            fake.emit({"v": 1, "id": env["id"], "status": "busy", "error": "rf-busy"})
        else:
            orig(env)
    fake.iface = sending
    assert m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1)).status == "ok" and left[0] == 0


def test_only_duty_busy_is_retried():
    fake, m = opened()
    orig = fake.iface

    def other(env):
        if env["op"] == "rf.request":
            fake.rf_requests.append(env["args"])
            fake.emit({"v": 1, "id": env["id"], "status": "busy", "error": "queue-full"})
        else:
            orig(env)
    fake.iface = other
    assert m.send(TARGET, {"v": 1}).status == "busy" and len(fake.rf_requests) == 1


# ---- masking and the output line ----

def test_secret_named_fields_are_masked_at_any_depth():
    d = {"op": "x", "secret": "s", "channel": {"psk": "p", "name": "ok", "list": [{"wifi_pwd": "w", "ssid": "n", "pin": "1", "a": 1}]},
         "node_key": "k", "target_public_key": "t"}
    out = json.dumps(lm.mask(d))
    for leak in ('"s"', '"p"', '"w"', '"n"', '"1"', '"k"', '"t"'):
        assert leak not in out
    assert lm.mask(d)["channel"]["name"] == "ok" and lm.mask(d)["channel"]["list"][0]["a"] == 1


def test_the_result_line_has_only_the_listed_fields_and_hides_secrets():
    fake, m = opened()
    o = m.send(TARGET, lm.sign(TARGET, "config.get", {"keys": ["name"]}, 1))
    o.reply["result"]["values"]["wifi.pwd"] = "hunter2"
    plain = json.loads(lm.result_line("config.get", o))
    assert set(plain) == {"op", "status", "error", "xid", "elapsed_s", "frames"} and plain["frames"] == 2
    shown = lm.result_line("config.get", o, show_result=True)
    assert "hunter2" not in shown and json.loads(shown)["result"]["values"]["name"] == "orig"


# ---- the check sequence ----

def test_the_check_counts_every_step():
    # the report is verified against the target's node key: here the key the fake signs with
    fake_t = TARGET_KEY
    fake, m = opened(Fake(target_key=fake_t))
    lines = []
    c = lm.Check(m, fake_t, say=lines.append, job0=10, timeout=1.0)
    ok = c.run()
    assert ok, lines
    assert lines[-1] == "%d of %d" % (len(c.results), len(c.results)) and len(c.results) == 9
    assert sum(l.startswith("PASS") for l in lines) == 9 and not any(l.startswith("FAIL") for l in lines)
    assert any(l.startswith("SKIP the management channel") for l in lines) and any(l.startswith("SKIP deployment.reset") for l in lines)
    assert fake.ops.count("config.apply") == 1, "the repeat ran nothing: it was the stored result"


def test_the_check_reports_a_failing_step_and_counts_it():
    fake = Fake(target_key=TARGET_KEY)
    fake.report_bytes = report(tamper=True)   # a report whose signature does not verify
    fake, m = opened(fake)
    lines = []
    c = lm.Check(m, TARGET_KEY, say=lines.append, job0=10, timeout=1.0)
    assert c.run() is False
    assert any(l.startswith("FAIL a report arrives with a valid signature") for l in lines)
    assert lines[-1] == "8 of 9"


def test_an_unsigned_request_that_runs_is_a_failed_step():
    fake = Fake(target_key=TARGET_KEY)
    orig = fake.target_hears

    def lax(args):
        msg = json.loads(args["message"])
        if "mecon_auth" not in msg:   # a target that runs what it is sent
            args = dict(args, message=json.dumps(lm.sign(TARGET_KEY, msg["op"], msg.get("args"), 999)))
        orig(args)
    fake.target_hears = lax
    fake, m = opened(fake)
    lines = []
    lm.Check(m, TARGET_KEY, say=lines.append, job0=10, timeout=1.0).run()
    assert any(l.startswith("FAIL an unsigned request is refused") for l in lines)


def test_the_signed_wrapper_carries_the_target_and_verifies():
    w = lm.sign(TARGET, "config.apply", {"set": {"name": "x"}}, 5)
    body = json.loads(w["body"])
    assert body["target_public_key"] == TARGET and body["job_id"] == 5 and w["mecon_auth"] == 1


def test_a_repeat_that_runs_again_is_a_failed_step():
    fake = Fake(target_key=TARGET_KEY)
    fake.run_orig = fake.run
    n = [0]

    def fresh(body):   # a target with no stored result: every repeat is a new run with its own answer
        n[0] += 1
        r = fake.run_orig(body)
        return dict(r, result={"run": n[0]}) if body["op"] == "config.apply" else r
    fake.run = fresh
    fake.results = type("NoStore", (dict,), {"__setitem__": lambda *a: None})()
    fake, m = opened(fake)
    lines = []
    lm.Check(m, TARGET_KEY, say=lines.append, job0=10, timeout=1.0).run()
    assert any(l.startswith("FAIL the same signed bytes return the stored result") for l in lines)


# ---- a Repeater or Room server target on its text console ----

class ConsoleTarget:
    """Lines in, lines out: the `mecon> ` console of a server role, enough for the check's USB steps."""

    def __init__(self, hello_after=0, device=None):
        self.lines, self.seen, self.hello_after = [], [], hello_after
        self.device = device   # the Fake whose target state (its name) this console reads
        self.enrolled, self.slot, self.bound, self.reset_signed = False, None, False, False
        self.reset_ok = True

    def write(self, data):
        text = data.decode().strip()
        assert text.startswith("mecon> "), text
        env = json.loads(text[len("mecon> "):])
        self.lines.append("noise: a log line")   # a console prints other things too
        if "mecon_auth" in env:
            body = json.loads(env["body"])
            self.seen.append(("signed", body["op"]))
            ok = body["op"] == "deployment.reset" and self.reset_ok
            self.reset_signed = self.reset_signed or ok
            if ok:
                self.enrolled = False
            self.reply(body["id"], "ok" if ok else "failed")
            return
        op = env["op"]
        self.seen.append((op, env.get("args")))
        if op == "hello":
            if self.hello_after > 0:
                self.hello_after -= 1
                return
            self.reply(env["id"], "ok", {"node_key": TARGET_KEY})
        elif op in ("channel.put", "mgmt.channel.bind") and self.enrolled:
            self.reply(env["id"], "refused")   # an enrolled device refuses an unsigned write
        elif op == "channel.put":
            self.slot = env["args"]["slot"]
            self.reply(env["id"], "ok" if self.slot == 0 else "invalid")
        elif op == "mgmt.channel.bind":
            self.bound = env["args"]["slot"] == 0
            self.reply(env["id"], "ok" if self.bound else "invalid")
        elif op == "config.get" and self.device is not None:
            self.reply(env["id"], "ok", {"values": {"name": self.device.name}})
        elif op == "deployment.provision":
            self.enrolled = True
            self.reply(env["id"], "ok")
        else:
            self.reply(env["id"], "unknown-op")

    def reply(self, rid, status, result=None):
        self.lines.append("mecon> " + json.dumps({"v": 1, "id": rid, "status": status, "result": result or {}}))

    def read_line(self, timeout):
        return self.lines.pop(0) if self.lines else None


def console_check(tgt, **kw):
    fake, m = opened(Fake(target_key=TARGET_KEY))
    tgt.device = fake
    link = lm.ConsoleLink(mecon_iface.ConsoleClient(tgt.write, tgt.read_line))
    lines = []
    c = lm.Check(m, TARGET_KEY, say=lines.append, job0=10, timeout=1.0, target_i=link, target_slot=0, **kw)
    return c, c.run(), lines, fake


def test_the_check_drives_a_console_target_through_setup_apply_and_reset():
    tgt = ConsoleTarget()
    c, ok, lines, fake = console_check(tgt)
    assert ok, lines
    assert lines[-1] == "14 of 14", lines
    assert [x for x in tgt.seen if x[0] in ("channel.put", "mgmt.channel.bind", "deployment.provision")][0][0] == "channel.put"
    assert tgt.slot == 0 and tgt.bound and any(x[0] == "deployment.provision" for x in tgt.seen)
    assert tgt.reset_signed and tgt.seen[-1] == ("signed", "deployment.reset") and not tgt.enrolled
    assert fake.ops.count("config.apply") == 2, "one point to point, one on the channel"
    assert any(r.get("slot") == 1 for r in fake.rf_requests)


def test_the_channel_secret_for_a_console_target_is_made_at_run_time_and_never_printed():
    tgt = ConsoleTarget()
    c, ok, lines, fake = console_check(tgt)
    key = next(a for op, a in tgt.seen if op == "channel.put")["secret"]
    assert len(key) == 32 and key not in "\n".join(lines)
    tgt2 = ConsoleTarget()
    console_check(tgt2)
    assert next(a for op, a in tgt2.seen if op == "channel.put")["secret"] != key


def test_a_failed_console_reset_is_a_failed_step():
    tgt = ConsoleTarget()
    tgt.reset_ok = False
    c, ok, lines, fake = console_check(tgt)
    assert not ok and any(l.startswith("FAIL signed deployment.reset over USB") for l in lines) and lines[-1] == "13 of 14"


def test_a_target_left_provisioned_by_a_cut_run_is_reset_first_and_the_check_passes():
    tgt = ConsoleTarget()
    tgt.enrolled = True   # the last run was killed before its reset
    c, ok, lines, fake = console_check(tgt)
    assert ok, lines
    assert lines[0] == "start: signed deployment.reset over USB answered ok"
    assert tgt.seen[0] == ("signed", "deployment.reset") and lines[-1] == "14 of 14"


def test_a_run_that_stops_in_setup_still_resets_the_target():
    tgt = ConsoleTarget()
    tgt.enrolled, tgt.reset_ok = True, False   # the start reset fails, so setup is refused
    c, ok, lines, fake = console_check(tgt)
    assert not ok
    assert any(l.startswith("FAIL a run-time channel") for l in lines)
    assert tgt.seen[-1] == ("signed", "deployment.reset") and any(l.startswith("FAIL signed deployment.reset") for l in lines)
    assert lines[-1] == "1 of 3", lines   # provisioning still ran; the channel and the reset failed


def test_a_server_role_target_in_a_slot_other_than_zero_is_refused_before_anything_is_put():
    tgt = ConsoleTarget()
    fake, m = opened(Fake(target_key=TARGET_KEY))
    tgt.device = fake
    link = lm.ConsoleLink(mecon_iface.ConsoleClient(tgt.write, tgt.read_line))
    lines = []
    ok = lm.Check(m, TARGET_KEY, say=lines.append, job0=10, timeout=1.0, target_i=link, target_slot=1).run()
    assert not ok and not any(x[0] == "channel.put" for x in tgt.seen) and fake.rf_requests == []


def test_the_console_hello_wait_retries_until_the_console_answers():
    tgt = ConsoleTarget(hello_after=2)
    client = mecon_iface.ConsoleClient(tgt.write, tgt.read_line)
    assert lm.wait_console(client, wait_s=30.0, ask_s=0.1) and sum(1 for x in tgt.seen if x[0] == "hello") == 3
    assert not lm.wait_console(mecon_iface.ConsoleClient(ConsoleTarget(hello_after=10 ** 6).write, lambda t: None), wait_s=0.3, ask_s=0.1)


def test_the_busy_timeout_flag_reaches_the_manager(monkeypatch):
    seen = {}

    class Stop(Exception):
        pass

    class Spy(lm.LoraManager):
        def __init__(self, comp, **kw):
            seen.update(kw)
            raise Stop()
    monkeypatch.setattr(lm, "LoraManager", Spy)
    with pytest.raises(Stop):
        lm.main(["--port", "x", "--target", TARGET, "--busy-timeout", "1800", "check"],
                opener=lambda port, dtr: (object(), lambda: None))
    assert seen["busy_timeout"] == 1800.0


def test_with_a_target_on_usb_the_read_backs_spend_no_airtime():
    tgt = ConsoleTarget()
    c, ok, lines, fake = console_check(tgt)
    assert ok, lines
    assert "config.get" not in fake.ops, fake.ops   # every read-back went over the target's USB console
    assert sum(1 for x in tgt.seen if x[0] == "config.get") == 3


def test_a_read_back_that_is_refused_says_so_instead_of_reporting_a_failed_change():
    tgt = ConsoleTarget()
    fake, m = opened(Fake(target_key=TARGET_KEY))
    link = lm.ConsoleLink(mecon_iface.ConsoleClient(tgt.write, tgt.read_line))
    lines = []
    c = lm.Check(m, TARGET_KEY, say=lines.append, job0=10, timeout=1.0, target_i=link, target_slot=0)
    assert not c.readback("probe", "x")
    assert lines[-1] == "FAIL probe (read usb unknown-op, name none)", lines
