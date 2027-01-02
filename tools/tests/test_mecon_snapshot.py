"""tools/mecon_snapshot.py against a fake device (Issue #202): the document's sections, unsupported against failed, the
exit code, and that no value of a masked member reaches the document."""
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import mecon_snapshot  # noqa: E402


def setting(name, write_only=False, index=None):
    """One entry of a config.schema page."""
    out = dict(key=name, write_only=write_only)
    if index:
        out["index"] = index
    return out


SCHEMA = [setting("name"),
          setting("wifi.profile.{n}.ssid", index=[0, 1]),
          setting("wifi.profile.{n}.pwd", write_only=True, index=[0, 1]),
          setting("mqtt.profile.{n}.host", index=[0, 9]),
          setting("owner.info")]


class Fake:
    """Answers by operation name. `answers[op]` replaces the answer: a result dict, a whole envelope (it has a
    status) or an exception to raise."""

    def __init__(self, answers=None, streams=("health", "logs")):
        self.events, self.asked, self.streams = [], [], streams
        self.answers = {
            "status.get": {"uptime_s": 5},
            "deployment.get": {"state": "none"},
            "identity.get": {"device_id": "aa", "node_key": "bb"},
            "clock.get": {"epoch": 1},
            "update.status": {"job": None},
            "ble.bonds": {"count": 0, "clear_pending": False},
            "sub.stop": {},
        }
        self.answers.update(answers or {})

    def request(self, op, args=None, timeout=5.0):
        args = args or {}
        self.asked.append((op, args))
        if op in self.answers:
            a = self.answers[op]
            if isinstance(a, BaseException):
                raise a
            return a if "status" in a else {"status": "ok", "result": a}
        return {"status": "ok", "result": getattr(self, "op_" + op.replace(".", "_"))(args)}

    def op_hello(self, args):
        if not args.get("cursor"):
            return {"role": "companion", "capabilities": ["hello"], "next": 1}
        return {"role": "companion", "capabilities": ["stream." + s for s in self.streams]}

    def op_config_schema(self, args):
        at = args["cursor"]
        return {"keys": SCHEMA[at:at + 2], "next": at + 2 if at + 2 < len(SCHEMA) else None}

    def op_config_get(self, args):
        assert 1 <= len(args["keys"]) <= 16
        return {"values": {k: "set" if k.endswith(".pwd") else "v-" + k for k in args["keys"]}}

    def op_channel_list(self, args):
        first = not args
        return {"capacity": 8, "channels": [{"slot": 0 if first else 1}], "next": 1 if first else None}

    def op_debug_list(self, args):
        return {"boot": args["boot"], "entries": [{"seq": 0}], "next": None}

    def op_audit_list(self, args):
        return {"total": 0, "entries": [], "next": None}

    def op_sub_start(self, args):
        periodic = args["stream"] != "logs"
        if periodic:
            self.events.append({"v": 1, "ev": args["stream"], "seq": 1, "data": {"uptime_s": 3}})
        return {"stream": args["stream"], "period_s": 60 if periodic else None}

    def read_message(self, timeout=5.0):
        return None


class Clock:
    def __init__(self):
        self.t = 0.0

    def __call__(self):
        self.t += 0.01
        return self.t


def take(fake, **kw):
    return mecon_snapshot.snapshot(fake, clock=Clock(), sleep=lambda s: None, **kw)


def test_every_section_is_assembled():
    fake = Fake()
    d = take(fake)
    assert d["failed"] == [] and d["unsupported"] == [], d
    assert mecon_snapshot.exit_code(d) == 0
    s = d["sections"]
    assert set(s) == {"hello", "status", "config", "deployment", "identity", "clock", "update", "channels",
                      "ble_bonds", "debug", "audit", "stream.health", "stream.logs"}
    assert s["hello"]["capabilities"] == ["hello", "stream.health", "stream.logs"]
    assert [c["slot"] for c in s["channels"]["channels"]] == [0, 1]
    assert len(s["config"]["values"]) == 1 + 2 + 2 + 10 + 1
    assert s["debug"] == {"this": [{"seq": 0}], "previous": [{"seq": 0}]}
    assert s["stream.health"] == {"seq": 1, "data": {"uptime_s": 3}}
    assert s["stream.logs"] == {"event": None}, "an event stream with nothing to say is not a failure"
    assert [a["stream"] for op, a in fake.asked if op == "sub.stop"] == ["health", "logs"]
    assert d["mac"] is None and d["captured_at"].endswith("Z")


def test_a_read_the_build_does_not_know_is_unsupported_not_failed():
    d = take(Fake({"audit.list": {"status": "unknown-op"}, "ble.bonds": {"status": "failed", "error": "no-ble"}}))
    assert d["unsupported"] == ["ble_bonds", "audit"] and d["failed"] == [], d
    assert mecon_snapshot.exit_code(d) == 0


def test_a_failed_read_is_named_and_fails_the_run():
    d = take(Fake({"clock.get": {"status": "refused", "error": "not-permitted"}, "update.status": TimeoutError("x"),
                   "identity.get": OSError("gone")}))
    assert d["failed"] == ["identity", "clock", "update"], d
    assert d["sections"]["clock"] == {"status": "refused", "error": "not-permitted"}
    assert d["sections"]["audit"]["total"] == 0, "the later reads still ran"
    assert mecon_snapshot.exit_code(d) == 1


def test_a_periodic_stream_without_an_event_fails():
    class Silent(Fake):
        def op_sub_start(self, args):
            return {"stream": args["stream"], "period_s": 60}

    d = take(Silent(streams=("health",)))
    assert d["failed"] == ["stream.health"], d


def test_the_run_is_bounded():
    d = take(Fake(), budget=0.05)
    assert d["failed"] and d["sections"]["audit"] == {"status": "timeout", "error": "run-budget"}, d


def test_no_value_of_a_masked_member_reaches_the_document():
    seeded = []

    def seed():
        seeded.append("seeded-%03d-value" % len(seeded))
        return seeded[-1]

    def every_masked():
        names = sorted(mecon_snapshot.MASKED_KEYS) + ["x" + s for s in mecon_snapshot.MASKED_SUFFIXES]
        out = {n: seed() for n in names + sorted(mecon_snapshot.MASKED_NAMES)}
        out["nested"] = [{"mqtt.profile.1.host": seed(), "ssid": {"deeper": seed()}, "pin": 902817}]
        return out

    class Loaded(Fake):
        def op_config_get(self, args):
            # write-only keys too: one that came back as anything but set/unset must not be passed through
            return {"values": {k: "node" if k == "name" else seed() for k in args["keys"]}}

        def op_sub_start(self, args):
            data = every_masked()
            if args["stream"] == "screen":
                data = {"data": seed()}
            if args["stream"] == "inventory":
                data = {"entries": [{"name": seed()}]}
            self.events.append({"v": 1, "ev": args["stream"], "data": data})
            return {"stream": args["stream"], "period_s": 60}

    answers = {op: every_masked() for op in ("status.get", "deployment.get", "identity.get", "clock.get",
                                             "update.status", "ble.bonds")}
    d = take(Loaded(answers, streams=("connectivity", "screen", "inventory")))
    assert d["failed"] == [], d
    text = json.dumps(d)
    leaked = [s for s in seeded if s in text]
    assert not leaked, "%d of %d leaked, first %s" % (len(leaked), len(seeded), leaked[:3])
    assert "902817" not in text
    assert d["sections"]["config"]["values"]["name"] == "node", "what is not secret is kept"


def test_write_only_keys_keep_set_and_unset():
    values = take(Fake())["sections"]["config"]["values"]
    assert values["wifi.profile.0.pwd"] == "set"
    assert values["wifi.profile.0.ssid"] == "***"


def test_main_writes_the_document_and_returns_the_exit_code(tmp_path):
    out = tmp_path / "snap.json"
    closed = []
    for answers, code in (({}, 0), ({"clock.get": TimeoutError("x")}, 1)):
        rc = mecon_snapshot.main(["port", "--json", str(out)],
                                 connect=lambda port, console, wait_s: (Fake(answers), lambda: closed.append(1)))
        assert rc == code
        assert json.loads(out.read_text())["failed"] == ([] if code == 0 else ["clock"])
    assert len(closed) == 2


def test_the_port_is_opened_the_way_mecon_debug_opens_it(monkeypatch, tmp_path):
    """mecon_debug.connect picks how the serial control lines are treated for the board on the port (tools/serial_lines.py).
    A plain open resets some boards, and the ring of the boot before is lost."""
    import mecon_debug
    opened = []
    monkeypatch.setattr(mecon_debug, "connect", lambda *a, **kw: opened.append((a, kw)) or (Fake({}), lambda: None))
    mecon_snapshot.main(["/dev/ttyX", "--console", "--json", str(tmp_path / "s.json")])
    assert opened == [(("/dev/ttyX", True), {"wait_s": 5})]
