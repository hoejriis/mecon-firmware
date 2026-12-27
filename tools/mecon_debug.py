#!/usr/bin/env python3
"""Read a device's debug stream over USB, signed with a Deployment member key (docs/contract/DEBUG.md).

    python3 tools/mecon_debug.py <port> --key <file>                    the debug stream, 5 minutes
    python3 tools/mecon_debug.py <port> --key <file> --lifetime 60       the stream for 60 s
    python3 tools/mecon_debug.py <port> --key <file> --list previous     the ring of the boot before, no subscription
    python3 tools/mecon_debug.py <port> --key <file> --scan --fresh      the networks heard, after a fresh scan
    python3 tools/mecon_debug.py <port> --console ...                    a Repeater or Room server console port
    python3 tools/mecon_debug.py <port>                                  unsigned: answered only by a device in no Deployment

The key file is JSON, mode 600, owned by the caller: {"seed_hex": "<64 hex>"} and optionally "instance_id" (32 hex; when
absent it is the first 16 bytes of the SHA-256 of the public key, as a Backend derives it). The seed is read, used to sign
and never printed; the deployment id and authority revision come from the device's own `deployment.get`, and the job
numbers continue above this member's stored mark. `--test-keys` signs with the public test keys (test/fixtures/
deployment_authority_public_v1.json, instance a): test boards only.

**Status.** The debug stream and `debug.list` are in no release yet (the firmware's Issue #127 builds them), and
`diag.wifi.scan` is built with them (Issue #131): a build without them answers `unknown-op`, which the tool prints.

Each event is one line: the device's time (or its uptime), `sub/ev`, `code`, the event's own fields, then `[history]`
for an entry written before the subscription, `[dropped n]` and `[cut]`. A refusal is printed with the device's reason
and the exit code is 2. Opening the port must not reset the board (the ring of the boot before lives in no-init RAM):
the port is opened as serial_lines.py says, and the tool refuses to open a port whose lines it would have to pulse
unless BENCH_LINES says otherwise. Nothing here resets, erases or writes a setting.
"""
import argparse
import base64
import hashlib
import itertools
import json
import os
import stat
import sys
import time
from datetime import datetime, timezone

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "sim"))
import ed25519_ref  # noqa: E402  (pure Python RFC 8032; checked against the vectors by the sim suite)
import mecon_iface  # noqa: E402

DOMAIN = b"MECON-DEVMSG-v1\x00iface\x00"
STREAM = "debug"
DEFAULT_LIFETIME_S = 300
MAX_LIFETIME_S = 3600
JOB_MIN, JOB_MAX = 1, 4294967294
ENTRY_KEYS = ("seq", "up_ms", "ts", "sub", "ev", "code", "history", "dropped", "cut")
TEST_FIXTURE = os.path.join(ROOT, "test", "fixtures", "deployment_authority_public_v1.json")
REFUSED = 2


class DebugError(Exception):
    """A condition the tool stops on; its text is for the user and never carries key material."""


class Key:
    """A Deployment member key: the seed stays private to this object (no repr, not printed)."""

    def __init__(self, seed, instance_id=None):
        if not isinstance(seed, bytes) or len(seed) != 32:
            raise DebugError("the seed is 32 bytes")
        self._seed = seed
        pub = ed25519_ref.public_key(seed)
        self.public_key = bytes(pub).hex()
        self.instance_id = instance_id or hashlib.sha256(bytes(pub)).digest()[:16].hex()

    def sign(self, message):
        return bytes(ed25519_ref.sign(self._seed, message))

    def __repr__(self):
        return "Key(instance_id=%s)" % self.instance_id

    __str__ = __repr__


def _hex(s, n):
    return isinstance(s, str) and len(s) == n and all(c in "0123456789abcdef" for c in s)


def load_key(path):
    """The key from its file: a regular file, owned by the caller, no permission bit outside 0600, JSON with seed_hex."""
    try:
        st = os.lstat(path)
    except OSError as e:
        raise DebugError("key file: %s" % e.strerror)
    if not stat.S_ISREG(st.st_mode):
        raise DebugError("key file: not a regular file")
    if st.st_mode & 0o177:
        raise DebugError("key file: permission bits outside 0600 (chmod 600 it)")
    if st.st_uid != os.getuid():
        raise DebugError("key file: not owned by the running user")
    with open(path) as f:
        try:
            doc = json.load(f)
        except ValueError:
            raise DebugError("key file: not JSON")
    if not isinstance(doc, dict) or not _hex(doc.get("seed_hex"), 64):
        raise DebugError("key file: seed_hex is 64 lowercase hex characters")
    inst = doc.get("instance_id")
    if inst is not None and not _hex(inst, 32):
        raise DebugError("key file: instance_id is 32 lowercase hex characters")
    return Key(bytes.fromhex(doc["seed_hex"]), inst)


def test_key():
    v = json.load(open(TEST_FIXTURE))
    return Key(bytes.fromhex(v["keys"]["instance a"]["seed_hex"]), v["instance_ids"]["a"])


def format_event(d, when=None):
    """One line for one ring entry (DEBUG.md section 3): time, sub/ev, code, the entry's own fields, the marks."""
    ts = d.get("ts")
    if isinstance(ts, int) and not isinstance(ts, bool) and ts > 0:
        head = datetime.fromtimestamp(ts, timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    else:
        up = d.get("up_ms")
        head = "up=%.3fs" % (up / 1000.0) if isinstance(up, (int, float)) and not isinstance(up, bool) else "up=?"
    parts = [head, "%s/%s" % (d.get("sub", "?"), d.get("ev", "?"))]
    if "code" in d:
        parts.append("code=%s" % json.dumps(d["code"]))
    for k in sorted(k for k in d if k not in ENTRY_KEYS):
        parts.append("%s=%s" % (k, json.dumps(d[k], separators=(",", ":"))))
    if d.get("history"):
        parts.append("[history]")
    if d.get("dropped"):
        parts.append("[dropped %s]" % d["dropped"])
    if d.get("cut"):
        parts.append("[cut]")
    return " ".join(parts)


class Debugger:
    """The debug operations on one connected device, through any client with request/send_raw/wait_result/read_message
    and an events list (mecon_iface.IfaceClient or ConsoleClient). `out` takes each printed line."""

    def __init__(self, client, key=None, out=print, clock=time.time):
        self.c, self.key, self.out, self.clock = client, key, out, clock
        self.node_key = self.nonce = self.deployment_id = None
        self.authority_revision = None
        self.next_job = None
        self.capabilities = []
        self.enrolled = None   # None until deployment.get was read; False on a device in no Deployment
        self.ids = itertools.count(1)

    # -- reads ---------------------------------------------------------------------------------------------------------

    def hello(self):
        r = self.c.request("hello", timeout=10)
        if r.get("status") != "ok":
            raise DebugError("hello answered %s" % r.get("status"))
        res = r["result"]
        self.node_key, self.nonce = res.get("node_key"), res.get("channel_nonce")
        self.capabilities = res.get("capabilities") or []
        return res

    def deployment(self):
        """The device's record: the ids this member signs with, and this member's mark, which the job numbers continue
        above (AUTHORITY.md section 6.3)."""
        r = self.c.request("deployment.get", timeout=10)
        if r.get("status") != "ok":
            raise DebugError("deployment.get answered %s" % r.get("status"))
        res = r["result"]
        self.enrolled = res.get("state") == "provisioned"
        if not self.enrolled:
            if self.key is not None:
                self.out("the device holds no Deployment: requests go unsigned (the cable is answered), the key is not used")
            return res
        self.deployment_id = res.get("deployment_id")
        self.authority_revision = res.get("authority_revision")
        if self.key is not None:
            mine = [m for m in res.get("members", []) if m.get("instance_id") == self.key.instance_id]
            if not mine:
                raise DebugError("the key's instance %s is not a member of this Deployment" % self.key.instance_id)
            self.next_job = max(JOB_MIN, int(mine[0].get("mark", 0)) + 1)
        return res

    # -- signing -------------------------------------------------------------------------------------------------------

    def wrap(self, op, args, job=None, nonce=None, rid=None):
        """A signed request (AUTHORITY.md section 3.3): the body's bound fields in the contract's order, the nonce last."""
        if self.key is None:
            raise DebugError("no key to sign with")
        if self.node_key is None or self.deployment_id is None or self.authority_revision is None:
            raise DebugError("hello and deployment.get first")
        body = {"v": 1, "id": rid or "dbg-%d-%d" % (int(self.clock()), next(self.ids)), "op": op, "args": args,
                "issuer": self.key.instance_id, "deployment_id": self.deployment_id,
                "authority_revision": self.authority_revision, "issued_at": int(self.clock()),
                "target_public_key": self.node_key}
        if job is not None:
            if not JOB_MIN <= job <= JOB_MAX:
                raise DebugError("job id out of range")
            body["job_id"] = job
        if nonce is not None:
            body["channel_nonce"] = nonce
        text = json.dumps(body, separators=(",", ":"))
        sig = self.key.sign(DOMAIN + text.encode("utf-8"))
        return {"mecon_auth": 1, "issuer": self.key.instance_id, "sig": base64.b64encode(sig).decode("ascii"),
                "body": text}, body["id"]

    def send_signed(self, op, args, job=None, nonce=None, timeout=10):
        w, rid = self.wrap(op, args, job, nonce)
        self.c.send_raw(json.dumps(w, separators=(",", ":")).encode("utf-8"))
        return self.c.wait_result(rid, timeout)

    def fresh_nonce(self):
        """The link's channel nonce, read anew: a nonce is used once, so a sensitive request reads hello first."""
        r = self.c.request("hello", timeout=10)
        nonce = (r.get("result") or {}).get("channel_nonce") if r.get("status") == "ok" else None
        if not nonce:
            raise DebugError("the device gave no channel_nonce in hello; a signed sensitive request needs one")
        self.nonce = nonce
        return nonce

    def numbered(self, op, args, timeout=10, with_nonce=False):
        """A signed request with a job id: the next number above the mark. A sensitive one (`with_nonce`) also
        carries a fresh channel nonce. On `replay` the mark is read again and the request is signed afresh with a
        higher id, never the same bytes (AUTHORITY.md section 8)."""
        for attempt in range(2):
            if self.next_job is None:
                self.deployment()
            if self.next_job is None:
                raise DebugError("no job number: the device holds no Deployment")
            job, self.next_job = self.next_job, self.next_job + 1
            nonce = self.fresh_nonce() if with_nonce else None
            r = self.send_signed(op, args, job=job, nonce=nonce, timeout=timeout)
            if r.get("status") == "refused" and r.get("error") == "replay" and attempt == 0:
                self.next_job = None
                continue
            return r
        return r

    def plain_or_signed(self, op, args, sensitive, timeout=10):
        """Unsigned without a key (a device in no Deployment answers over the cable); signed otherwise. Per the debug
        contract: `sub.start` of the private stream carries the link's nonce and no job id; `debug.list` and
        `diag.wifi.scan` are sensitive too (their replies are private) and carry a job id plus a fresh nonce;
        `sub.stop` carries a job id alone."""
        if self.key is None or self.enrolled is False:
            return self.c.request(op, args, timeout=timeout)
        if op == "sub.start":
            return self.send_signed(op, args, nonce=self.fresh_nonce(), timeout=timeout)
        return self.numbered(op, args, timeout=timeout, with_nonce=sensitive)

    # -- operations ----------------------------------------------------------------------------------------------------

    def refused(self, r, what):
        """Prints the refusal and returns the exit code."""
        self.out("%s: %s%s" % (what, r.get("status"), (" " + str(r.get("error"))) if r.get("error") else ""))
        return REFUSED

    def stream(self, lifetime_s):
        """Subscribes, prints the history then each new entry until the lifetime ends or the user stops it."""
        if "stream.debug" not in self.capabilities and self.capabilities:
            self.out("this build lists no stream.debug in hello; trying anyway")
        r = self.plain_or_signed("sub.start", {"stream": STREAM, "lifetime_s": lifetime_s}, sensitive=True)
        if r.get("status") != "ok":
            return self.refused(r, "sub.start debug")
        self.out("debug stream started for %d s" % lifetime_s)
        end = self.clock() + lifetime_s
        n = 0
        try:
            while self.clock() < end:
                for e in list(self.c.events):
                    self.c.events.remove(e)
                    n += self._event(e)
                m = self.c.read_message(min(1.0, max(0.05, end - self.clock())))
                if m is not None and "ev" in m:
                    n += self._event(m)
        except KeyboardInterrupt:
            self.out("stopping")
            r = self.plain_or_signed("sub.stop", {"stream": STREAM}, sensitive=False)
            if r.get("status") != "ok":
                self.out("sub.stop: %s %s" % (r.get("status"), r.get("error", "")))
        self.out("%d debug events" % n)
        return 0

    def _event(self, m):
        if m.get("ev") != STREAM:
            return 0
        d = m.get("data")
        if not isinstance(d, dict):
            return 0
        self.out(format_event(d))
        return 1

    def list_ring(self, boot):
        """debug.list, every page (DEBUG.md section 4)."""
        frm, n = 0, 0
        while True:
            r = self.plain_or_signed("debug.list", {"boot": boot, "from": frm}, sensitive=True)
            if r.get("status") != "ok":
                return self.refused(r, "debug.list %s" % boot)
            res = r.get("result") or {}
            for d in res.get("entries") or []:
                self.out(format_event(d))
                n += 1
            nxt = res.get("next")
            if nxt is None or nxt == frm:
                break
            frm = nxt
        self.out("%d entries (boot %s)" % (n, boot))
        return 0

    def scan(self, fresh):
        """diag.wifi.scan, every page: one line per network."""
        frm, n = 0, 0
        while True:
            # a fresh scan is asked for on the first page only: a rescan at page 2 would reorder what page 1 indexed
            # A fresh scan is answered `busy` with `wait_s` until it has ended (the device does not wait inside the
            # request): ask again, within the 6 s the contract promises plus the retries' own time.
            end = time.time() + 20
            while True:
                r = self.plain_or_signed("diag.wifi.scan", {"fresh": bool(fresh) and frm == 0, "from": frm},
                                         sensitive=True, timeout=15)
                wait = (r.get("result") or {}).get("wait_s") if r.get("status") == "busy" else None
                if wait is None or time.time() >= end:
                    break
                time.sleep(max(0.2, min(float(wait), 2.0)))
            if r.get("status") != "ok":
                return self.refused(r, "diag.wifi.scan")
            res = r.get("result") or {}
            if frm == 0 and "age_s" in res:
                self.out("scan age %s s" % res["age_s"])
            for w in res.get("networks") or res.get("heard") or []:
                self.out("%-32s %s ch=%s rssi=%s %s profile=%s" % (
                    json.dumps(w.get("ssid", "")), w.get("bssid"), w.get("channel"), w.get("rssi"), w.get("auth"),
                    w.get("profile")))
                n += 1
            nxt = res.get("next")
            if nxt is None or nxt == frm:
                break
            frm = nxt
        self.out("%d networks" % n)
        return 0


# -- the port ----------------------------------------------------------------------------------------------------------

def connect(port, console=False, wait_s=20):
    """A client on the port, without resetting the board. Companion USB: the 0x7F frames after CMD_APP_START; a
    console: `mecon> ` lines. Returns (client, close)."""
    import serial_lines
    from mecon_iface_hw import console_transport, serial_transport
    if "://" not in port and not serial_lines.leave_lines(port) and os.environ.get("BENCH_LINES") is None \
            and os.environ.get("MECON_SERIAL_DTR") != "1":
        # Not a CP2102: the lines are preset low before open, which a Heltec-style auto-reset pair survives; a board
        # that resets anyway loses the ring of the boot before. Say so, once, before the open.
        sys.stderr.write("note: the port's lines are set low before open; if this board resets at open, "
                         "the entries of the boot before are lost (set BENCH_LINES=untouched to leave them)\n")
    if console:
        write, read_line, close = console_transport(port)
        c = mecon_iface.ConsoleClient(write, read_line, id_prefix="dbg")
        end = time.time() + wait_s
        while time.time() < end:
            try:
                c.request("hello", timeout=3)
                return c, close
            except TimeoutError:
                pass
        close()
        raise DebugError("the console never answered hello")
    send, read, close = serial_transport(port)
    end = time.time() + wait_s
    while time.time() < end:
        send(bytes([1, 3]) + bytes(6) + b"mecondbg")
        f = read(2.0)
        while f is not None and f[:1] != b"\x05":
            f = read(0.5)
        if f is not None:
            return mecon_iface.IfaceClient(send, read, id_prefix="dbg"), close
    close()
    raise DebugError("the board never answered CMD_APP_START")


def main(argv=None):
    p = argparse.ArgumentParser(description="Read a device's debug stream over USB with a Deployment member key.")
    p.add_argument("port")
    p.add_argument("--key", help="JSON key file, mode 600: {\"seed_hex\": ..., \"instance_id\": ...}")
    p.add_argument("--test-keys", action="store_true", help="sign with the public test keys (test boards only)")
    p.add_argument("--console", action="store_true", help="a Repeater or Room server console port")
    p.add_argument("--lifetime", type=int, default=DEFAULT_LIFETIME_S, help="stream lifetime in seconds")
    p.add_argument("--list", choices=("this", "previous"), help="read the ring instead of streaming")
    p.add_argument("--scan", action="store_true", help="the networks heard (Wi-Fi builds)")
    p.add_argument("--fresh", action="store_true", help="with --scan: scan first")
    a = p.parse_args(argv)
    if a.key and a.test_keys:
        p.error("--key and --test-keys exclude each other")
    if not JOB_MIN <= a.lifetime <= MAX_LIFETIME_S:
        p.error("--lifetime is 1 to %d seconds" % MAX_LIFETIME_S)
    try:
        key = test_key() if a.test_keys else (load_key(a.key) if a.key else None)
        if a.test_keys:
            print("signing with the public test keys: test boards only", file=sys.stderr)
        client, close = connect(a.port, a.console)
        try:
            d = Debugger(client, key)
            d.hello()
            rec = d.deployment()
            if key is None and rec.get("state") == "provisioned":
                print("the device holds a Deployment; without a key every debug request is refused", file=sys.stderr)
            if a.list:
                return d.list_ring(a.list)
            if a.scan:
                return d.scan(a.fresh)
            return d.stream(a.lifetime)
        finally:
            close()
    except DebugError as e:
        print("error: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
