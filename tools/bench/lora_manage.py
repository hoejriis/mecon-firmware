#!/usr/bin/env python3
"""A manager's driver for LoRa management on real boards (docs/contract/LORA_MANAGEMENT.md).

A Companion on USB is the manager's radio: `rf.request` sends signed bytes to a target Repeater, Room server or Companion
over LoRa, point to point by node key or on the management channel by slot, and the reply comes back on the `rf` stream.
It is the committed form of what the simulator's manager (sim/tests/test_lora_management.py) does.

    python3 tools/bench/lora_manage.py --port P [--dtr] --target <node key hex> [--slot N] [--xid N] \\
        (--signed-json '<op json>' | --unsigned-json '<op json>') [--timeout S]
    python3 tools/bench/lora_manage.py --port P [--dtr] --target <node key hex> check [--target-port Q [--target-dtr]]

An op json is {"op": "config.get", "args": {...}, "job": N}. Signing uses the committed PUBLIC test authority
(test/fixtures/deployment_authority_public_v1.json); the target must be enrolled under it. Output is one JSON line per
result with the op, status, error code, xid, elapsed seconds and frame count; fields named like a secret are masked.

The target's radio needs no guard of its own: it only answers a request it heard, and it can hear the manager only on the
manager's exact private setting, so its answers go out on that setting. Its boot adverts are outside this tool.
With `--target-console` the target link is a Repeater or Room server console (`mecon> ` lines), whose one management
channel slot is slot 0.

Radio safety: the manager's radio must read back 868.3 MHz, 125 kHz, SF10, CR5 (radio_guard.TEST_RADIO) before anything is sent;
otherwise the tool refuses. It never sets the radio. Ports are opened by serial_lines (a Heltec V3 is not reset).
"""
import argparse
import base64
import itertools
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, os.path.join(ROOT, "sim"))
import radio_guard  # noqa: E402  (never transmit on a public preset)
import meshcore_companion as mc  # noqa: E402

FIXTURE = os.path.join(ROOT, "test", "fixtures", "deployment_authority_public_v1.json")
SECRET_NAME = re.compile(r"secret|key|psk|pwd|pass|pin|ssid", re.I)
NO_RADIO = "no radio setting was read back from the manager's Companion"


class ManagerError(Exception):
    pass


def mask(value):
    """A copy with every value under a secret-looking field name replaced by '***' (nested, in lists too)."""
    if isinstance(value, dict):
        return {k: ("***" if SECRET_NAME.search(str(k)) else mask(v)) for k, v in value.items()}
    if isinstance(value, list):
        return [mask(v) for v in value]
    return value


def sign(node_key, op, args=None, job=1, nonce=None, issued_at=1790001100):
    """A signed request wrapper (AUTHORITY 3.3) with the public test authority's instance a."""
    import ed25519_ref
    v = json.load(open(FIXTURE))
    inst = v["instance_ids"]["a"]
    seed = bytes.fromhex(v["keys"]["instance a"]["seed_hex"])
    body = {"v": 1, "id": "lm-%s-%s" % (job, op), "op": op}
    if args is not None:
        body["args"] = args
    body.update({"issuer": inst, "deployment_id": v["deployment_id"], "authority_revision": 1, "issued_at": issued_at,
                 "target_public_key": node_key, "job_id": job})
    if nonce:
        body["channel_nonce"] = nonce
    text = json.dumps(body, separators=(",", ":"))
    sig = ed25519_ref.sign(seed, b"MECON-DEVMSG-v1\x00iface\x00" + text.encode())
    return {"mecon_auth": 1, "issuer": inst, "sig": base64.b64encode(sig).decode(), "body": text}


class Reply(dict):
    def __init__(self, raw):
        super().__init__(json.loads(raw))
        self.raw = raw


class Outcome:
    """What one send came to: the reply (a Reply, or None), the xid, the frames the request took, seconds elapsed."""

    def __init__(self, reply, xid, frames, elapsed, rf=None):
        self.reply, self.xid, self.frames, self.elapsed, self.rf = reply, xid, frames, elapsed, rf

    @property
    def status(self):
        return self.reply.get("status") if self.reply else "timeout"

    @property
    def error(self):
        return self.reply.get("error") if self.reply else None


RETRIED_BUSY = ("duty", "rf-busy")   # waits that end by themselves; queue-full and the rest are answers


def open_when_booted(comp, wait_s=60.0, retry_s=2.0):
    """Companion.open, asked again until the board answers. Opening an ESP32-S3's USB port resets it, and the first
    query goes out while it boots."""
    end = time.time() + wait_s
    while True:
        try:
            return comp.open()
        except (TimeoutError, mc.CompanionError):   # silent while booting, or a late answer to an earlier try
            if time.time() >= end:
                raise
            time.sleep(retry_s)
            drain(comp)


def drain(comp, quiet_s=0.5):
    """Read and drop what is waiting: the answers to queries asked while the board booted."""
    pump = getattr(comp, "pump", None)
    while pump is not None and pump(quiet_s) is not None:
        pass


def fresh_ids(link):
    """Start a link's request ids past every earlier run's. A device keeps an id it has not finished with (an open
    rf.request), and a new process counting from 1 again gets "id-in-use" back for it."""
    start = int(time.time() * 10) % 10 ** 9
    if isinstance(getattr(link, "ids", None), int):
        link.ids = start
    elif hasattr(link, "ids"):
        link.ids = itertools.count(start)
    return link


class LoraManager:
    """The manager's Companion (a meshcore_companion.Companion on a USB frame transport)."""

    def __init__(self, comp, poll_s=1.0, busy_timeout=300.0, boot_wait=60.0):
        self.c = comp
        self.boot_wait = boot_wait
        self.poll_s = poll_s
        self.busy_timeout = busy_timeout
        self.node_key = None
        self.sub_until = 0.0
        self.radio = None

    # -- session
    def open(self):
        open_when_booted(self.c, self.boot_wait)
        fresh_ids(self.c)
        self.hello()
        self.check_radio()
        self.subscribe()
        return self

    def hello(self):
        r = self.c.iface_request("hello")
        if r.get("status") != "ok":
            raise ManagerError("hello refused: %s" % r.get("error"))
        self.node_key = r["result"]["node_key"]
        return self.node_key

    def check_radio(self):
        """Refuses (RadioGuardError) unless the radio reads back as the private test setting. Called before every send. A private band with another SF or CR is refused too."""
        radio_guard.require_private_self_info(self.c.self_info)
        r = self.c.iface_request("config.get", {"keys": ["radio"]})
        self.radio = ((r.get("result") or {}).get("values") or {}).get("radio", "")
        if not self.radio:
            raise radio_guard.RadioGuardError("refused: " + NO_RADIO)
        if not radio_guard.same_radio(self.radio, radio_guard.TEST_RADIO):
            raise radio_guard.RadioGuardError("refused: the manager's radio reads %s, not %s" % (self.radio, radio_guard.TEST_RADIO))

    def subscribe(self, lifetime_s=300):
        r = self.c.iface_request("sub.start", {"stream": "rf", "lifetime_s": lifetime_s})
        if r.get("status") != "ok":
            raise ManagerError("sub.start rf refused: %s" % r.get("error"))
        self.sub_until = time.time() + lifetime_s * 0.8

    def _renew(self):
        if time.time() > self.sub_until:
            self.subscribe()

    # -- sending
    def rf_request(self, to, text, slot=None, xid=None):
        """rf.request, tried again while the duty window cannot take the message (busy, error duty) or this Companion is
        still sending an earlier message (busy, error rf-busy), up to busy_timeout. Any other answer, or the last busy
        one, is returned as it is."""
        self.check_radio()
        args = {"to": to, "message": text}
        if slot is not None:
            args["slot"] = slot
        if xid is not None:
            args["xid"] = xid
        end = time.time() + self.busy_timeout
        while True:
            r = self.c.iface_request("rf.request", args)
            if r.get("status") != "busy" or r.get("error") not in RETRIED_BUSY or time.time() > end:
                return r
            time.sleep(self.poll_s)

    def send(self, to, message, slot=None, xid=None, timeout=45.0):
        """Send message (a dict or text) to node key `to` and wait for the reply under its xid."""
        text = message if isinstance(message, str) else json.dumps(message, separators=(",", ":"))
        t0 = time.time()
        r = self.rf_request(to, text, slot, xid)
        if r.get("status") != "ok":
            return Outcome(Reply(json.dumps(r)), None, 0, time.time() - t0, rf="request-" + str(r.get("status")))
        xid, frames = r["result"]["xid"], r["result"].get("frames", 0)
        sender = to if slot is None else to[:16]
        end = time.time() + timeout
        while True:
            for e in list(self.c.events):
                d = e.get("data") or {}
                if e.get("ev") == "rf" and d.get("from") == sender and d.get("xid") == xid:
                    self.c.events.remove(e)
                    if "message" in d:
                        return Outcome(Reply(d["message"]), xid, frames, time.time() - t0)
                    return Outcome(None, xid, frames, time.time() - t0, rf=d.get("error"))
            left = end - time.time()
            if left <= 0:
                return Outcome(None, xid, frames, time.time() - t0)
            self._renew()
            self.c.pump(min(0.5, left))

    def wait_report(self, sender_key, timeout=60.0):
        """The next compact report signed bytes (raw) from the node (or its 8-byte prefix), or None."""
        end = time.time() + timeout
        while True:
            for e in list(self.c.events):
                d = e.get("data") or {}
                if e.get("ev") == "rf" and "report" in d and d.get("from") in (sender_key, sender_key[:16]):
                    self.c.events.remove(e)
                    return base64.b64decode(d["report"])
            left = end - time.time()
            if left <= 0:
                return None
            self._renew()
            self.c.pump(min(0.5, left))


# ---- the output ----------------------------------------------------------------------------------------------------

def result_line(op, out, show_result=False):
    d = {"op": op, "status": out.status, "error": out.error, "xid": out.xid, "elapsed_s": round(out.elapsed, 2),
         "frames": out.frames}
    if out.rf:
        d["rf"] = out.rf
    if show_result and out.reply:
        d["result"] = mask(out.reply.get("result"))
    return json.dumps(d, separators=(",", ":"))


# ---- the check sequence --------------------------------------------------------------------------------------------

class Check:
    def __init__(self, mgr, target, say=print, job0=None, timeout=60.0, target_i=None, mgr_slot=1, target_slot=0, channel_slot=None):
        self.m, self.t, self.say, self.timeout = mgr, target, say, timeout
        self.job = job0 if job0 is not None else int(time.time()) - 1700000000
        self.ti, self.mgr_slot, self.target_slot = target_i, mgr_slot, target_slot
        self.channel_slot = channel_slot if channel_slot is not None else (mgr_slot if target_i is not None else None)
        self.results = []
        self.reset_done = False

    def step(self, name, ok, detail=""):
        self.results.append(bool(ok))
        self.say("%s %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else " " + str(detail)))
        return ok

    def next_job(self):
        self.job += 1
        return self.job

    def req(self, op, args=None, slot=None, job=None, **kw):
        w = sign(self.t, op, args, job or self.next_job())
        return w, self.m.send(self.t, w, slot=slot, timeout=self.timeout, **kw)

    def name(self, slot=None):
        return self.read_name()[0]

    def read_name(self):
        """The target's name and how it was read. Over the target's USB link when one is attached: a read-back over
        LoRa spends the duty budget of the steps it checks, and a refused read looked like a failed change."""
        if self.ti is not None:
            r = self.ti.iface_request("config.get", {"keys": ["name"]})
            values = ((r.get("result") or {}).get("values") or {}) if r.get("status") == "ok" else {}
            return values.get("name"), "usb %s" % r.get("status")
        w, o = self.req("config.get", {"keys": ["name"]}, slot=None)
        return (((o.reply or {}).get("result") or {}).get("values") or {}).get("name"), "lora %s" % o.status

    def readback(self, label, want):
        got, how = self.read_name()
        return self.step(label, got == want, "(read %s, name %s)" % (how, "as expected" if got == want else "differs" if got else "none"))

    def run(self):
        if self.ti is not None:
            # A run cut short (a time limit, a lost port) leaves the target provisioned, and it then refuses the unsigned
            # channel.put of the next run's setup. Start from no Deployment; the answer is only reported.
            r = self.usb_signed("deployment.reset", {})
            self.say("start: signed deployment.reset over USB answered %s" % r.get("status"))
        try:
            return self.steps()
        finally:
            if self.ti is not None and not self.reset_done:
                self.reset_step()
                self.say("%d of %d" % (sum(self.results), len(self.results)))

    def steps(self):
        if self.ti is not None and not self.setup():
            return False
        tag = "lm%d" % (int(time.time()) % 100000)
        w, o = self.req("config.apply", {"set": {"name": tag + "a"}})
        self.step("signed config.apply point to point", o.status == "ok", (o.status, o.error))
        self.readback("the change took effect (read back)", tag + "a")
        again = self.m.send(self.t, w, timeout=self.timeout)
        self.step("the same signed bytes return the stored result",
                  again.status == "ok" and (again.reply or {}).get("result") == (o.reply or {}).get("result"), (again.status, again.error))
        u = self.m.send(self.t, {"v": 1, "id": "lm-unsigned", "op": "config.apply", "args": {"set": {"name": tag + "x"}}},
                        timeout=self.timeout)
        self.step("an unsigned request is refused", u.status == "refused" and u.error == "unauthenticated", (u.status, u.error))
        self.readback("and ran nothing", tag + "a")
        self.channel_steps(tag)
        r = self.m.node_key
        w, o = self.req("report.now", {"fields": ["health"], "to": r})
        ok = o.status == "ok"
        self.step("report.now is accepted", ok, (o.status, o.error))
        self.step("a report arrives with a valid signature", ok and self.report_ok(o), "no valid report")
        w, o = self.req("standing.put", {"id": "lm", "fields": ["health"], "every_s": 3600, "to": r})
        self.step("standing.put over LoRa", o.status == "ok", (o.status, o.error))
        w, o = self.req("standing.remove", {"id": "lm"})
        self.step("standing.remove over LoRa", o.status == "ok", (o.status, o.error))
        self.reset_step()
        n = sum(self.results)
        self.say("%d of %d" % (n, len(self.results)))
        return n == len(self.results)

    def report_ok(self, outcome):
        import ed25519_ref
        import mecon_report
        raw = self.m.wait_report(self.t, 30.0 + float(((outcome.reply or {}).get("result") or {}).get("wait_s") or 0))
        if raw is None:
            return False
        try:
            _, signed, sig = mecon_report.decode(raw)
            return bool(ed25519_ref.verify(bytes.fromhex(self.t), signed, sig))
        except Exception:
            return False

    def usb_signed(self, op, args):
        """A signed request on the target's USB link (the wrapper is sent as it is); the result envelope."""
        return self.ti.send_signed(sign(self.t, op, args, self.next_job()))

    def setup(self):
        """With a target on USB: its run-time channel (the secret is made here and never printed), then its enrolment."""
        if self.ti.server_role and self.target_slot != 0:
            self.say("FAIL a Repeater or Room server holds one channel slot, slot 0 (MANAGEMENT_CHANNEL section 6)")
            self.results.append(False)
            return False
        key = os.urandom(16).hex()
        a = self.ti.iface_request("channel.put", {"slot": self.target_slot, "name": "lmops", "secret": key})
        b = self.m.c.iface_request("channel.put", {"slot": self.mgr_slot, "name": "lmops", "secret": key})
        c = self.ti.iface_request("mgmt.channel.bind", {"slot": self.target_slot})
        ok = a.get("status") == "ok" and b.get("status") == "ok" and c.get("status") == "ok"
        self.step("a run-time channel is put on both sides and bound", ok, (a.get("status"), b.get("status"), c.get("status")))
        v = json.load(open(FIXTURE))
        s1 = v["authority_set_rev1"]
        p = self.ti.iface_request("deployment.provision", {"deployment": {
            "contract_version": 1, "deployment_id": v["deployment_id"], "deployment_name": "LoRa manage check",
            "node_public_key": self.t, "provision_revision": 1, "dak": v["keys"]["dak epoch 1"]["public_key"],
            "authority_epoch": 1, "authority_set": s1["authority_set"], "authority_set_sig": s1["sig"]}})
        self.step("first provisioning over USB", p.get("status") == "ok", p.get("status"))
        return ok and p.get("status") == "ok"

    def channel_steps(self, tag):
        if self.channel_slot is None:
            self.say("SKIP the management channel steps (no --target-port and no --slot)")
            return
        w, o = self.req("config.apply", {"set": {"name": tag + "b"}}, slot=self.channel_slot)
        self.step("a signed change over the management channel", o.status == "ok", (o.status, o.error))
        self.readback("it took effect (read back)", tag + "b")

    def reset_step(self):
        # deployment.reset is not offered over LoRa (LORA_MANAGEMENT section 2): it goes over USB on the target.
        self.reset_done = True
        if self.ti is None:
            self.say("SKIP deployment.reset (not offered over LoRa; needs --target-port)")
            return
        r = self.usb_signed("deployment.reset", {})
        self.step("signed deployment.reset over USB", r.get("status") == "ok", r.get("status"))


# ---- the target's link on USB ---------------------------------------------------------------------------------------

class CompanionLink:
    """A Companion target on its frame link: unsigned requests as envelopes, a signed one as the wrapper itself."""
    server_role = False

    def __init__(self, comp):
        self.c = fresh_ids(comp)

    def iface_request(self, op, args=None, timeout=10.0):
        return self.c.iface_request(op, args, timeout=timeout)

    def send_signed(self, wrapper, timeout=15.0):
        import mecon_iface
        rid = json.loads(wrapper["body"])["id"]
        self.c.ids += 1
        for fr in mecon_iface.fragment(json.dumps(wrapper, separators=(",", ":")).encode(), self.c.ids):
            self.c._send(fr)
        end = time.time() + timeout
        while time.time() < end:
            if rid in self.c.iface_results:
                return self.c.iface_results.pop(rid)
            self.c.pump(0.5)
        return {"status": "timeout"}


class ConsoleLink:
    """A Repeater or Room server on its `mecon> ` text console (a mecon_iface.ConsoleClient). Such a role holds one
    management channel slot, slot 0, and takes it with the same channel.put and mgmt.channel.bind."""
    server_role = True

    def __init__(self, client):
        self.c = fresh_ids(client)

    def iface_request(self, op, args=None, timeout=10.0):
        try:
            return self.c.request(op, args, timeout=timeout)
        except TimeoutError:
            return {"status": "timeout"}

    def send_signed(self, wrapper, timeout=15.0):
        rid = json.loads(wrapper["body"])["id"]
        self.c.send_raw(json.dumps(wrapper, separators=(",", ":")))
        try:
            return self.c.wait_result(rid, timeout)
        except TimeoutError:
            return {"status": "timeout"}


def wait_console(client, wait_s=90.0, ask_s=3.0):
    """Opening the port can reset an ESP32: ask hello until the console answers."""
    end = time.time() + wait_s
    while time.time() < end:
        try:
            client.request("hello", timeout=ask_s)
            return True
        except TimeoutError:
            pass
    return False


# ---- the hardware ---------------------------------------------------------------------------------------------------

def open_companion(port, dtr=False):
    if dtr:
        os.environ["MECON_SERIAL_DTR"] = "1"   # read by mecon_iface_hw at import: an nRF52 board is silent until DTR is up
    import mecon_iface_hw
    send, read, close = mecon_iface_hw.serial_transport(port)
    return mc.Companion(send, read), close


def open_console(port, dtr=False):
    if dtr:
        os.environ["MECON_SERIAL_DTR"] = "1"
    import mecon_iface
    import mecon_iface_hw
    write, read_line, close = mecon_iface_hw.console_transport(port)
    client = mecon_iface.ConsoleClient(write, read_line)
    if not wait_console(client):
        close()
        sys.exit("the target console never answered hello")
    return client, close


def main(argv=None, opener=open_companion, console_opener=open_console):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", required=True)
    ap.add_argument("--dtr", action="store_true", help="assert DTR (an nRF52 board)")
    ap.add_argument("--target", required=True, help="the target's node key, 64 hex digits")
    ap.add_argument("--slot", type=int, help="send on the management channel in this slot of the manager's radio")
    ap.add_argument("--xid", type=int, help="resend under this number")
    ap.add_argument("--signed-json")
    ap.add_argument("--unsigned-json")
    ap.add_argument("--timeout", type=float, default=45.0)
    ap.add_argument("--busy-timeout", type=float, default=300.0,
                    help="seconds to keep asking while the duty window is full (a spent hourly window takes up to 3600)")
    ap.add_argument("--show-result", action="store_true", help="include the result, with secret-named fields masked")
    ap.add_argument("--target-port")
    ap.add_argument("--target-dtr", action="store_true")
    ap.add_argument("--target-console", action="store_true",
                    help="the target port is a Repeater or Room server console (mecon> lines), not a Companion link")
    ap.add_argument("--target-slot", type=int, default=0, help="the target's channel slot (a Companion: 1, slot 0 is public)")
    ap.add_argument("--mgr-slot", type=int, default=1, help="the manager's channel slot for the run's channel")
    ap.add_argument("cmd", nargs="?", choices=["check"])
    a = ap.parse_args(argv)
    if not re.fullmatch(r"[0-9a-f]{64}", a.target):
        sys.exit("--target is a node key: 64 lower-case hex digits")
    if a.cmd != "check" and bool(a.signed_json) == bool(a.unsigned_json):
        sys.exit("give exactly one of --signed-json, --unsigned-json (or the check command)")
    comp, close = opener(a.port, a.dtr)
    try:
        mgr = LoraManager(comp, busy_timeout=a.busy_timeout)
        try:
            mgr.open()
        except radio_guard.RadioGuardError as e:
            print(json.dumps({"refused": str(e)}))
            return 2
        if a.cmd == "check":
            ti = tclose = None
            if a.target_port:
                if a.target_console:
                    client, tclose = console_opener(a.target_port, a.target_dtr)
                    ti = ConsoleLink(client)
                else:
                    tcomp, tclose = opener(a.target_port, a.target_dtr)
                    open_when_booted(tcomp)
                    ti = CompanionLink(tcomp)
            try:
                ok = Check(mgr, a.target, target_i=ti, timeout=a.timeout, mgr_slot=a.mgr_slot, target_slot=a.target_slot,
                           channel_slot=a.slot).run()
            finally:
                if tclose:
                    tclose()
            return 0 if ok else 1
        spec = json.loads(a.signed_json or a.unsigned_json)
        if a.signed_json:
            msg = sign(a.target, spec["op"], spec.get("args"), spec.get("job", int(time.time()) - 1700000000))
        else:
            msg = {"v": 1, "id": "lm-unsigned", "op": spec["op"]}
            if "args" in spec:
                msg["args"] = spec["args"]
        out = mgr.send(a.target, msg, slot=a.slot, xid=a.xid, timeout=a.timeout)
        print(result_line(spec["op"], out, a.show_result))
        return 0 if out.status == "ok" else 1
    finally:
        close()


if __name__ == "__main__":
    sys.exit(main())
