#!/usr/bin/env python3
"""Bench assertions over a MeshCore Companion link (Issue #679): the protocol parts of Bluetooth checks.

    companion_checks.py --name <advertised name> --pin-file <file> delegates --sender-prefix <12 hex> ...
    companion_checks.py --address AA:BB:CC:DD:EE:FF ping --slot 2 --name <device name> --expect <device name> ...
    companion_checks.py --name <advertised name> dm-ack --to <12 hex prefix or 64 hex key> --streams 12
    companion_checks.py --name <advertised name> repeater --repeater <name or key prefix>   (password: MECON_REPEATER_PASSWORD)

With --key <file> (a Deployment member's key, as tools/mecon_debug.py takes it) ping and dm-ack also read the Companion's
debug ring before and after, and need the message events the check should have left (docs/contract/DEBUG.md section 5).

Each command prints one line, PASS or FAIL, then its evidence, and exits 0 only on PASS. Nothing secret is printed: no PIN, no
key beyond a 6-byte contact prefix. Read tools/bench/README.md first: these commands transmit on the radio.

The checks are functions of a Companion session (meshcore_companion.Companion), so tests run them against a fake device.
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import meshcore_companion as mc  # noqa: E402  (puts tools/ on the path)
import mecon_debug  # noqa: E402
import mecon_iface  # noqa: E402
import radio_guard  # noqa: E402

# ---- 1. delegated receive identities (docs/contract/AUTHORITY.md section 10b) --------------------------------------------


def check_delegates(c, sender_prefix, sender_name, plain_text, channel_text, slot, timeout=60.0, refusal=True):
    """After the sender's two DMs: the delegate with no channel gives a contact message from the sender, the one bound to
    ``slot`` gives a channel message "<sender name>: <text>" there, and a channel text sent into ``slot`` is refused with
    ERR_CODE_NOT_PERMITTED (MyMesh.cpp, localOnly()). Returns (ok, evidence lines)."""
    ev, ok = [], True
    want_line = "%s: %s" % (sender_name, channel_text)
    pre = bytes.fromhex(sender_prefix)

    def have(msgs):
        return _find_direct(msgs, pre, plain_text) is not None and _find_channel(msgs, slot, want_line) is not None
    msgs = c.poll_messages(timeout, want=have)
    ev.append("synced %d message(s)" % len(msgs))
    d = _find_direct(msgs, pre, plain_text)
    ev.append("no-channel delegate: %s" % ("contact message from %s, text matches" % pre.hex() if d else
                                           "NO contact message from %s with the expected text" % pre.hex()))
    ok &= d is not None
    ch = _find_channel(msgs, slot, want_line)
    on_slot = [m for m in msgs if m["kind"] == "channel" and m["channel"] == slot]
    ev.append("channel-bound delegate: %s" % ("channel message on slot %d reads 'sender: text'" % slot if ch else
                                              "NO channel message on slot %d reading 'sender: text' (%d other on that slot)"
                                              % (slot, len(on_slot))))
    ok &= ch is not None
    stray_direct = [m for m in msgs if m["kind"] == "direct" and m["text"] == channel_text]
    if stray_direct:
        ok = False
        ev.append("the channel-bound delegate's DM ALSO arrived as a contact message (%d)" % len(stray_direct))
    if refusal:
        if ch is None:
            ev.append("refusal check skipped: slot %d has not shown a delegate message, so a send there might go on the air" % slot)
            ok = False
        else:
            r = c.send_channel(slot, "bench refusal probe")
            refused = (not r["ok"]) and r["err"] == mc.ERR_NOT_PERMITTED
            ev.append("send into slot %d: %s" % (slot, "refused, not-permitted (7)" if refused else
                                                 "NOT refused (ok=%s err=%s)" % (r["ok"], mc.ERR_NAMES.get(r["err"], r["err"]))))
            ok &= refused
    else:
        ev.append("refusal check not run (--no-refusal-check)")
    return ok, ev


def _find_direct(msgs, prefix, text):
    for m in msgs:
        if m["kind"] == "direct" and m["from"][:len(prefix)] == prefix[:6] and m["text"] == text:
            return m
    return None


def _find_channel(msgs, slot, line):
    for m in msgs:
        if m["kind"] == "channel" and m["channel"] == slot and m["text"] == line:
            return m
    return None


# ---- 2. management-channel ping (docs/contract/MANAGEMENT_CHANNEL.md section 7, src/helpers/iface/FmcPing.h) ----------------

PONG = re.compile(
    r"^(?P<name>.+?): pong(?: (?P<ver>v\S+))?"
    r"(?: up (?P<up>\d+d\d+h|\d+h\d+m|\d+m\d+s|\d+s))?"
    r"(?: bat (?P<bat>\d+\.\d\dV))?"
    r"(?: temp (?P<temp>-?\d+\.\dC))?"
    r"(?: rx (?P<rx>\d+) tx (?P<tx>\d+) (?P<state>ok|err \d+))?$")


def parse_pong(text):
    """The reply text "<device name>: pong <version> up <uptime> bat <V> temp <C> rx <n> tx <n> ok", or None."""
    m = PONG.match(text)
    return m.groupdict() if m else None


def _pongs(msgs, slot):
    return [(m, parse_pong(m["text"])) for m in msgs if m["kind"] == "channel" and m["channel"] == slot and ": pong" in m["text"]]


def _one_each(pongs, expect):
    """(problems, per-name counts) for replies against the expected device names (compared without regard to case)."""
    names = [p["name"].strip().lower() if p else None for _, p in pongs]
    problems = []
    for e in expect:
        n = names.count(e.strip().lower())
        if n != 1:
            problems.append("%s: %d replies, expected 1" % (e, n))
    if any(p is None for _, p in pongs):
        problems.append("a reply does not match the documented format: %r" % [m["text"] for m, p in pongs if p is None][0])
    return problems


def check_ping(c, slot, name, expect, collect_s=35.0, target_s=8.0, repeat=True, clock=None):
    """`ping` on the slot: one reply per expected device. `ping <name>`: one reply, from that device. A second `ping` within
    5 minutes of the first: no reply. A broadcast reply waits a random 0 to 30 s, a named one 0 to 2 s."""
    ev, ok = [], True
    clock = clock or time.time
    c.sync_messages()   # whatever was already queued is not an answer
    c.send_channel(slot, "ping")
    t1 = clock()
    msgs = c.poll_messages(collect_s, want=lambda ms: not _one_each(_pongs(ms, slot), expect) and len(_pongs(ms, slot)) >= len(expect))
    p = _pongs(msgs, slot)
    pr = _one_each(p, expect)
    other = sorted({q["name"] for _, q in p if q and q["name"].strip().lower() not in [e.strip().lower() for e in expect]})
    ev.append("ping: %d reply(ies) %s%s" % (len(p), [q["name"] for _, q in p if q],
                                          "; others heard (not asserted): %s" % other if other else ""))
    for _, q in p[:3]:
        if q:
            ev.append("  format ok: %s" % _fmt(q))
    ev += ["  " + x for x in pr]
    ok &= not pr
    c.send_channel(slot, "ping " + name)
    msgs = c.poll_messages(target_s, want=lambda ms: len(_pongs(ms, slot)) >= 1)
    p = _pongs(msgs, slot)
    named = [q["name"] for _, q in p if q]
    good = len(p) == 1 and named and named[0].strip().lower() == name.strip().lower() and parse_pong(p[0][0]["text"])
    ev.append("ping %s: %s" % (name, "one reply from %s" % name if good else "replies %s, expected exactly one from %s" % (named, name)))
    ok &= bool(good)
    if repeat:
        if clock() - t1 >= 300:
            ev.append("second broadcast not asserted: more than 5 minutes after the first (%.0f s)" % (clock() - t1))
            ok = False
        else:
            c.send_channel(slot, "ping")
            msgs = c.poll_messages(collect_s)
            p = _pongs(msgs, slot)
            ev.append("second ping %.0f s after the first: %s" % (clock() - t1, "no reply" if not p else
                                                                  "UNEXPECTED replies %s" % [q["name"] for _, q in p if q]))
            ok &= not p
    else:
        ev.append("second-broadcast check not run (--no-repeat)")
    return ok, ev


def _fmt(q):
    return " ".join("%s=%s" % (k, v) for k, v in q.items() if v)


# ---- 3. DM outcome and ACK (docs/contract/OPERATIONS.md section 6) -------------------------------------------------------

# Read-class streams first; a private stream a default-PIN link may not read is refused and skipped.
STREAMS = [("health", 5), ("radio", 5), ("runtime", 60), ("connectivity", 10), ("power", 30), ("environment", 30),
           ("observations", None), ("logs", None), ("inventory", 300), ("location", 30), ("rf", None), ("screen", 60)]


def subscribe_streams(c, n, lifetime_s=300):
    """sub.start on up to n streams; returns (accepted names, refused as {name: reason})."""
    ok, no = [], {}
    for name, period in STREAMS:
        if len(ok) >= n:
            break
        args = {"stream": name, "lifetime_s": lifetime_s}
        if period:
            args["period_s"] = max(period, 30) if name in ("health", "radio") else period
        r = c.iface_request("sub.start", args, timeout=10)
        if r.get("status") == "ok":
            ok.append(name)
        else:
            no[name] = "%s/%s" % (r.get("status"), r.get("error"))
    return ok, no


def check_dm_ack(c, to, text, streams, wait_s=90.0, native=False):
    """Subscribe ``streams`` interface streams first, send one DM, and record the send answer, the ACK push and the interface
    `message` events. PASS needs `transmitted` and `acked` events and no ACK push: the stock app on the sender is not told of a
    message it did not send (docs/contract/OPERATIONS.md, message.send), so an ACK push for this send is a FAIL. With
    ``native`` the DM goes by CMD_SEND_TXT_MSG instead, which has no `message` events: PASS then needs RESP_CODE_SENT and the
    ACK push whose code matches the send's."""
    ev, ok = [], True
    contacts = c.get_contacts()
    raw = bytes.fromhex(to)
    hits = [k for k in contacts if k["key"][:len(raw)] == raw]
    if len(hits) != 1:
        return False, ["recipient %s: %d matching contact(s), need exactly 1" % (to[:12], len(hits))]
    key = hits[0]["key"]
    subs, refused = subscribe_streams(c, streams)
    ev.append("streams subscribed: %d of %d asked %s%s" % (len(subs), streams, subs,
                                                           "; refused/unknown %s" % refused if refused else ""))
    c.pushes.clear()
    if native:
        sent = c.send_dm(key[:6], text)
        ack = sent["ack"]
        ev.append("RESP_CODE_SENT: route=%s ack=%s timeout=%d ms" % ("flood" if sent["flood"] else "direct", ack.hex(), sent["timeout_ms"]))
        if not any(ack):
            return False, ev + ["no ACK expected by the device (ack 0): nothing to wait for"]
        t0 = time.time()
        pushed = c.wait_push(mc.PUSH_SEND_CONFIRMED, wait_s, match=lambda f: _ack_matches(f, ack))
        if pushed:
            ev.append("PUSH_CODE_SEND_CONFIRMED: ack matches, trip %d ms (%.1f s after send)" % (mc.parse_confirmed(pushed)["trip_ms"], time.time() - t0))
        else:
            ev.append("PUSH_CODE_SEND_CONFIRMED: none matching in %.0f s" % wait_s)
        ok &= pushed is not None
    else:
        msg_id = "dmack-%d" % int(time.time() % 100000)
        r = c.iface_request("message.send", {"to": key.hex(), "text": text}, rid=msg_id, timeout=15)
        res = r.get("result") or {}
        if r.get("status") != "ok":
            return False, ev + ["message.send answered %s/%s" % (r.get("status"), r.get("error"))]
        if not res.get("ack") or not any(bytes.fromhex(res["ack"])):
            return False, ev + ["message.send gave no ACK code (%r): an ACK cannot be told apart" % res.get("ack")]
        ack = bytes.fromhex(res["ack"])
        ev.append("message.send: state=%s route=%s ack=%s est_ms=%s hash=%s" % (res.get("state"), res.get("route"), res.get("ack"),
                                                                              res.get("est_ms"), res.get("hash")))
        t0 = time.time()
        evs = c.wait_events("message", wait_s, match=lambda e: (e.get("data") or {}).get("message") == msg_id,
                            until=lambda g: {(x["data"] or {}).get("state") for x in g} >= {"transmitted", "acked"})
        states = [(e.get("data") or {}).get("state") for e in evs]
        ev.append("message events: %s (%.1f s after send)" % (states, time.time() - t0))
        ok &= "transmitted" in states and "acked" in states
        end = time.time() + 1.0   # let a push that came with the ACK arrive before looking (pump files it, takes nothing)
        while time.time() < end:
            c.pump(0.2)
        stray = [p for p in c.pushes if p[0] == mc.PUSH_SEND_CONFIRMED and _ack_matches(p, ack)]
        ev.append("PUSH_CODE_SEND_CONFIRMED for this send: %s" % ("none, as the contract says" if not stray else
                                                                 "%d (the stock app was told of a send it did not make)" % len(stray)))
        ok &= not stray
    counts = {}
    for e in c.events:
        counts[e.get("ev")] = counts.get(e.get("ev"), 0) + 1
    ev.append("other events seen during the run: %s" % counts)
    return ok, ev


# ---- the debug ring after a check (docs/contract/DEBUG.md section 5, `msg`) ----------------------------------------------

class _Link:
    """What mecon_debug.Debugger asks of a client, over a Companion session."""

    def __init__(self, c):
        self.c = c

    def request(self, op, args=None, timeout=10):
        return self.c.iface_request(op, args, timeout=timeout)

    def send_raw(self, data):
        self.c.ids += 1
        for fr in mecon_iface.fragment(data, self.c.ids):
            self.c._send(fr)

    def wait_result(self, rid, timeout=10):
        end = time.time() + timeout
        while rid not in self.c.iface_results:
            left = end - time.time()
            if left <= 0:
                raise TimeoutError("no result for %s" % rid)
            self.c.pump(min(0.5, left))
        return self.c.iface_results.pop(rid)


class Ring:
    """The Companion's debug ring around one check: made before it, so that events() is what the check left."""

    def __init__(self, c, key):
        self.notes = []
        self.d = mecon_debug.Debugger(_Link(c), key, out=self.notes.append)
        self.d.hello()
        self.d.deployment()
        self.start = max([e["seq"] for e in self._read()], default=-1) + 1

    def _read(self):
        out = []
        for entries, refusal in self.d.pages("this"):
            if refusal is not None:
                raise mecon_debug.DebugError("debug.list: %s %s" % (refusal.get("status"), refusal.get("error")))
            out += entries
        return out

    def events(self):
        return [e for e in self._read() if e["seq"] >= self.start and e.get("sub") == "msg"]


def _show(events):
    return ["  " + mecon_debug.format_event(e) for e in events]


def ring_after_ping(events):
    """Each `ping` sent is a tx on a channel that this node did not merely send on, and a pong is an rx on one."""
    tx = [e for e in events if e["ev"] == "tx" and e.get("path") == "channel" and not e.get("fwd")]
    rx = [e for e in events if e["ev"] == "rx" and e.get("path") == "channel" and not e.get("fwd")]
    return bool(tx and rx), ["debug ring: %d channel message(s) sent, %d opened" % (len(tx), len(rx))] + _show(events)


def ring_after_dm_ack(events, sent_hash=None):
    """The DM is a tx, and the same id has its acknowledgement. sent_hash: the send's own hash, when it gave one."""
    tx = [e["id"] for e in events if e["ev"] == "tx" and e.get("path") in ("direct", "flood") and not e.get("fwd")]
    if sent_hash:
        tx = [i for i in tx if i == sent_hash[:8]]
    acked = [e for e in events if e["ev"] == "ack" and e.get("dir") == "in" and e["id"] in tx]
    return bool(acked), ["debug ring: the message %s, its acknowledgement %s" % (
        "went on the air" if tx else "has no tx", "arrived after %d ms" % acked[0]["ms"] if acked else "is missing")] + _show(events)


def with_ring(c, key, check, judge):
    """Runs a check, then judges the entries it left. A ring that cannot be read is a FAIL: --key asked for it."""
    if key is None:
        return check()
    try:
        ring = Ring(c, key)
        ok, ev = check()
        good, seen = judge(ring.events(), ev)
    except (mecon_debug.DebugError, TimeoutError) as e:
        return False, ["debug ring not read: %s" % e]
    return ok and good, ev + seen


def _sent_hash(ev):
    m = next((re.search(r" hash=([0-9a-f]{8,})", x) for x in ev if x.startswith("message.send:")), None)
    return m.group(1) if m else None


def _ack_matches(frame, ack):
    """The ack in a push is the 4 bytes the device holds; message.send prints the same bytes as hex, either order."""
    got = bytes(frame[1:5])
    return got == ack or got == ack[::-1]


# ---- 4. a Repeater, as the phone app uses it: login, status, a read-only command line (docs/BENCH.md) -----------------------

ADV_TYPE_REPEATER = 2
PASSWORD_ENV = "MECON_REPEATER_PASSWORD"
USB_BOOT_S = 20.0   # an ESP32-S3 Companion answers about 8 s after the reset an open can cause
USB_TIMEOUT_S, USB_CLI_TIMEOUT_S = 180.0, 240.0   # after that reset the duty window starts full: see main()
VER_REPLY = re.compile(r"^\S.* \(Build: [^)]+\)$")   # `ver`: "<version> (Build: <date>)" (src/helpers/CommonCLI.cpp)


def find_contact(contacts, who):
    """The contacts ``who`` names: by name (without regard to case), else by public-key prefix in hex."""
    want = who.strip().lower()
    hits = [k for k in contacts if k["name"].strip().lower() == want]
    if not hits and re.match(r"^[0-9a-f]+$", want):
        hits = [k for k in contacts if k["key"].hex().startswith(want)]
    return hits


def check_repeater(c, who, password, timeout=30.0, cli_timeout=60.0):
    """Log in to the Repeater ``who``, read its status and run `ver` over a DM. One PASS or FAIL line per step, with what
    was decoded; PASS needs all of them. The password is in no line. Returns (ok, evidence lines)."""
    ev, results = [], []

    def step(name, good, text):
        results.append(good)
        ev.append("%s %s: %s" % ("PASS" if good else "FAIL", name, text))

    def ask(name, fn):
        """(answered, value): a refusal or a broken link is this step's FAIL line, not a traceback."""
        try:
            return True, fn()
        except (mc.CompanionError, TimeoutError) as e:
            step(name, False, str(e))
            return False, None

    hits = find_contact(c.get_contacts(), who)
    if len(hits) != 1:
        step("contact", False, "%r: %d matching contact(s), need exactly 1" % (who, len(hits)))
        return False, ev
    if hits[0]["type"] != ADV_TYPE_REPEATER:
        step("contact", False, "%r is not a Repeater (contact type %d)" % (hits[0]["name"], hits[0]["type"]))
        return False, ev
    key = hits[0]["key"]
    step("contact", True, "%r %s" % (hits[0]["name"], key[:6].hex()))

    answered, r = ask("login", lambda: c.login(key, password, timeout))
    logged_in = bool(r and r["ok"])
    if answered:
        if r is None:
            step("login", False, "no answer in %.0f s (a Repeater does not answer a wrong password)" % timeout)
        elif not r["ok"]:
            step("login", False, "refused by the server")
        else:
            step("login", True, " ".join("%s=%s" % (k, r[k]) for k in ("is_admin", "permissions", "fw_ver_level", "server_time")
                                         if k in r))
    if not logged_in:
        ev.append("status and ver not run: not logged in")
        return False, ev

    answered, s = ask("status", lambda: c.status(key, timeout))
    if answered:
        step("status", s is not None, "no answer in %.0f s" % timeout if s is None else
             " ".join("%s=%s" % (k, s[k]) for k in mc.REPEATER_STATS_FIELDS))

    answered, reply = ask("ver", lambda: c.run_cli(key, "ver", cli_timeout))
    if answered:
        if reply is None:
            step("ver", False, "no reply in %.0f s%s" % (cli_timeout, "" if r["is_admin"] else
                                                         " (this login is not an administrator's, so no command runs)"))
        else:
            step("ver", VER_REPLY.match(reply) is not None, repr(reply))
    return all(results), ev


# ---- command line ------------------------------------------------------------------------------------------------------

class _UsbTransport:
    """A Companion's USB port: the same frames, '<' + length + frame on the wire (tools/mecon_iface_hw.py)."""

    def __init__(self, port):
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
        from mecon_iface_hw import serial_transport
        self.send_frame, self.read_frame, self.close = serial_transport(port)


def _open(a):
    if a.port:
        t = _UsbTransport(a.port)
    else:
        import ble_transport
        t = ble_transport.BleTransport(name=a.name, address=a.address, scan_s=a.scan_s)
        t.connect()
    c = mc.Companion(t.send_frame, t.read_frame)
    # Opening a USB port can reset the board (an ESP32's auto-reset lines): ask again until it has booted.
    end = time.time() + (USB_BOOT_S if a.port else 0)
    while True:
        try:
            c.open()
            return t, c
        except (TimeoutError, mc.CompanionError):
            if time.time() >= end:
                t.close()
                raise
            # a reply that came after its wait would be taken for the next command's: drop it first
            while t.read_frame(0.5) is not None:
                pass



def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port", help="the Companion's USB port, instead of BLE")
    p.add_argument("--name", help="advertised BLE name of the Companion")
    p.add_argument("--address", help="BLE address (BlueZ: AA:BB:CC:DD:EE:FF)")
    p.add_argument("--scan-s", type=float, default=10.0)
    sub = p.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("delegates", help="delegated receive identities")
    d.add_argument("--sender-prefix", required=True, help="the sender's 12-hex key prefix (6 bytes)")
    d.add_argument("--sender-name", required=True, help="the sender's name as the Companion stores it")
    d.add_argument("--plain-text", required=True, help="the text of the DM to the delegate with no channel")
    d.add_argument("--channel-text", required=True, help="the text of the DM to the channel-bound delegate")
    d.add_argument("--slot", type=int, required=True, help="the channel slot the delegate is bound to")
    d.add_argument("--sender-note", default="", help="free text naming this run, printed with the result")
    d.add_argument("--timeout-s", type=float, default=90.0)
    d.add_argument("--no-refusal-check", action="store_true", help="do not send into the slot")
    g = sub.add_parser("ping", help="management-channel ping")
    g.add_argument("--slot", type=int, required=True)
    g.add_argument("--name", dest="ping_name", required=True, help="a device name for `ping <name>`")
    g.add_argument("--expect", action="append", help="device name expected to answer a broadcast (repeat; default: --name)")
    g.add_argument("--collect-s", type=float, default=35.0)
    g.add_argument("--no-repeat", action="store_true", help="skip the second broadcast")
    m = sub.add_parser("dm-ack", help="DM outcome and ACK")
    m.add_argument("--to", required=True, help="recipient contact: key prefix (hex) or full key, resolved from the contact list")
    m.add_argument("--streams", type=int, default=12)
    m.add_argument("--text", default="bench dm-ack")
    m.add_argument("--wait-s", type=float, default=90.0)
    m.add_argument("--native", action="store_true", help="send with CMD_SEND_TXT_MSG (no message events)")
    rp = sub.add_parser("repeater", help="log in to a Repeater, read its status, run `ver`")
    rp.add_argument("--repeater", required=True, help="the Repeater contact: its name, or a public-key prefix (hex)")
    rp.add_argument("--password", help="the Repeater's password; better set %s, which no process list shows" % PASSWORD_ENV)
    rp.add_argument("--timeout-s", type=float, default=None,
                    help="wait for the login and the status answer (default 30 s, or %.0f s with --port)" % USB_TIMEOUT_S)
    rp.add_argument("--cli-timeout-s", type=float, default=None,
                    help="wait for the `ver` reply (default 60 s, or %.0f s with --port)" % USB_CLI_TIMEOUT_S)
    for x in (g, m):
        x.add_argument("--key", help="a Deployment member's key file: also check the message events in the debug ring")
    a = p.parse_args(argv)
    if a.cmd == "repeater":
        # Opening the USB port resets the board, and a booted board's duty window starts full (src/helpers/DutyWindow.h):
        # its first packets wait about a minute for airtime, so the answers come later than over BLE.
        if a.timeout_s is None:
            a.timeout_s = USB_TIMEOUT_S if a.port else 30.0
        if a.cli_timeout_s is None:
            a.cli_timeout_s = USB_CLI_TIMEOUT_S if a.port else 60.0
    if a.cmd == "repeater" and a.password is None:
        a.password = os.environ.get(PASSWORD_ENV)
        if a.password is None:
            p.error("give --password or set %s" % PASSWORD_ENV)
    if sum(1 for x in (a.port, a.name, a.address) if x) != 1:
        p.error("give exactly one of --port, --name and --address")
    try:
        key = mecon_debug.load_key(a.key) if getattr(a, "key", None) else None
    except mecon_debug.DebugError as e:
        p.error(str(e))
    try:
        t, c = _open(a)
    except Exception as e:   # not found, not paired, no bleak: a clean FAIL line with the hint, not a traceback
        if type(e).__name__ != "BleError" and not isinstance(e, (OSError, ImportError)):
            raise
        print("FAIL %s" % a.cmd)
        print("  could not open the Companion over %s: %s" % ("USB" if a.port else "BLE", e))
        return 2
    try:   # every command here transmits: never on a public preset
        radio_guard.require_private_self_info(c.self_info)
    except radio_guard.RadioGuardError as e:
        t.close()
        print("FAIL %s" % a.cmd)
        print("  %s" % e)
        return 2
    try:
        if a.cmd == "delegates":
            ok, ev = check_delegates(c, a.sender_prefix, a.sender_name, a.plain_text, a.channel_text, a.slot, a.timeout_s,
                                     refusal=not a.no_refusal_check)
            title = "delegates" + (" (%s)" % a.sender_note if a.sender_note else "")
        elif a.cmd == "ping":
            ok, ev = with_ring(c, key, lambda: check_ping(c, a.slot, a.ping_name, a.expect or [a.ping_name], a.collect_s,
                                                          repeat=not a.no_repeat), lambda es, _: ring_after_ping(es))
            title = "ping"
        elif a.cmd == "repeater":
            ok, ev = check_repeater(c, a.repeater, a.password, a.timeout_s, a.cli_timeout_s)
            title = "repeater"
        else:
            ok, ev = with_ring(c, key, lambda: check_dm_ack(c, a.to, a.text, a.streams, a.wait_s, a.native),
                               lambda es, ev: ring_after_dm_ack(es, _sent_hash(ev)))
            title = "dm-ack"
    finally:
        t.close()
    print("%s %s" % ("PASS" if ok else "FAIL", title))
    for line in ev:
        print("  " + line)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
