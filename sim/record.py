"""What a run of the simulated-board suite proved, written down for docs/CONFORMANCE_MATRIX.md (Issue #201).

    python3 -m pytest sim/tests --record <file>     (the option is sim/tests/conftest.py's)

The file is JSON, one entry for each test that ran, by its id relative to sim/tests ("test_x.py::test_y[param]"):

    outcome   "passed", "failed" or "skipped"; a failed setup or teardown is "failed"
    kinds     the simulated builds it started ("companion_standalone", "repeater", ...)
    ops       {role: [device-interface operations that role answered with status ok]}
    offers    {role: [operations that role's hello listed]}

ci/matrix_check.py reads it: a row of the matrix holds only when its test passed and started the row's role, and an
operation counts as exercised only when a device answered it ok in a test that passed. An operation's name in a test's
source is no evidence.

Operations are read off the clients of tools/mecon_iface.py, which carry every request over the cable, BLE and a console.
A request sent another way (a broker or a radio frame built by the test) is not seen, so `ops` may be short, never long."""
import json
import os


def role_of(kind):
    """The role a simulated build plays ("companion_wifi_usb" -> "companion")."""
    return next((r for r in ("companion", "repeater", "room_server") if kind.startswith(r)), kind)


def request_of(msg):
    """(id, operation) of a request, plain or in a signed wrapper; None when it is not one (the tests send broken ones)."""
    try:
        m = json.loads(msg)
        if "mecon_auth" in m:
            m = json.loads(m["body"])
        return (m["id"], m["op"]) if isinstance(m["id"], str) and isinstance(m["op"], str) else None
    except (ValueError, KeyError, TypeError):
        return None


class Recorder:
    def __init__(self, path):
        self.path = path
        self.tests = {}
        self.current = None

    # ---- the test

    def begin(self, test_id):
        self.current = self.tests.setdefault(test_id, {"outcome": "passed", "kinds": [], "ops": {}, "offers": {}})

    def report(self, test_id, rep):
        t = self.tests.setdefault(test_id, {"outcome": "passed", "kinds": [], "ops": {}, "offers": {}})
        if rep.failed:
            t["outcome"] = "failed"
        elif rep.skipped and t["outcome"] == "passed":
            t["outcome"] = "skipped"

    def end(self):
        self.current = None

    # ---- what it did

    def started(self, kind):
        if self.current is not None and kind not in self.current["kinds"]:
            self.current["kinds"].append(kind)

    def _add(self, what, role, names):
        have = self.current[what].setdefault(role, [])
        have += [n for n in names if n not in have]

    def server(self):
        """The role behind a server console: the one server role this test started, or None when it started both."""
        roles = {role_of(k) for k in self.current["kinds"]} & {"repeater", "room_server"}
        return roles.pop() if len(roles) == 1 else None

    def watch(self, iface):
        """Reads requests and results off tools/mecon_iface.py's two clients."""
        def attach(cls, role):
            send_raw, read_message = cls.send_raw, cls.read_message

            def sending(client, msg):
                op = request_of(msg)
                if op:
                    client.__dict__.setdefault("_asked", {})[op[0]] = op[1]
                return send_raw(client, msg)

            def reading(client, *a, **k):
                m = read_message(client, *a, **k)
                if self.current is not None and m and m.get("status") == "ok":
                    op, who = client.__dict__.get("_asked", {}).get(m.get("id")), role or self.server()
                    if op and who:
                        self._add("ops", who, [op])
                        if op == "hello":
                            self._add("offers", who, [c for c in m["result"].get("capabilities", []) if not c.startswith("stream.")])
                return m
            cls.send_raw, cls.read_message = sending, reading
        attach(iface.IfaceClient, "companion")
        attach(iface.ConsoleClient, None)

    def write(self):
        for t in self.tests.values():
            t["kinds"].sort()
            for what in ("ops", "offers"):
                t[what] = {k: sorted(v) for k, v in sorted(t[what].items())}
        d = os.path.dirname(os.path.abspath(self.path))
        os.makedirs(d, exist_ok=True)
        with open(self.path, "w") as f:
            json.dump({"tests": self.tests}, f, indent=1, sort_keys=True)
            f.write("\n")
