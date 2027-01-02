"""The operations the Companion and the servers share (src/helpers/iface/SharedOps.h, Issue #173), run once per transport: the
Companion's frames, and the console of the Repeater and the Room server. Every entry of the shared table has a row here, with
what an unsigned caller on the cable gets for the bare operation, on a standalone device and on an enrolled one; it is the same
on every transport. A new shared operation without a row fails."""
import os
import re
import sys

import pytest

sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_schema  # noqa: E402
from test_lora_management import target  # noqa: E402

SHARED = os.path.join(os.path.dirname(__file__), "..", "..", "src", "helpers", "iface", "SharedOps.h")
KINDS = ["companion_standalone", "repeater_wifi", "room_server"]   # the Companion's frames, and the console of each server

OK = ("ok", None)
INVALID = ("invalid", None)
BAD = ("invalid", "bad-args")
UNSIGNED = ("refused", "unauthenticated")
READ = (OK, OK)
READ_ARGS = (INVALID, INVALID)      # a read that needs arguments
WRITE = (INVALID, UNSIGNED)         # a write: its arguments are read on a standalone device, and never once it is enrolled
# operation: (standalone, enrolled), each (status, error). None: not sent here, for the reason beside it.
ROWS = {
    "hello": READ, "status.get": READ, "config.schema": READ, "config.get": READ_ARGS, "config.apply": WRITE,
    "sub.start": READ_ARGS, "sub.stop": READ_ARGS, "posture.set": WRITE,
    "rf.request": (None, UNSIGNED),   # standalone, each role's own relay answers (test_rf_relay.py, test_lora_management.py)
    "report.now": WRITE, "standing.put": WRITE, "standing.list": READ, "standing.remove": WRITE, "report.list": READ,
    "report.ack": WRITE,
    "deployment.get": READ, "deployment.provision": (BAD, BAD),
    "deployment.authority_update": (("refused", "untrusted_authority_key"), BAD),
    "deployment.reset": (("refused", "not_enrolled"), UNSIGNED), "deployment.set_unlock": (("refused", "not_enrolled"), UNSIGNED),
    "deployment.continuity.put": (("refused", "not_enrolled"), UNSIGNED),
    "deployment.continuity.export": (("failed", "no_continuity"), ("failed", "no_continuity")),
    "deployment.unlock_challenge": (("refused", "no_unlock_secret"), ("refused", "no_unlock_secret")),
    "deployment.unlock": (("refused", "no_unlock_secret"), ("refused", "no_unlock_secret")),
    "identity.rotate": (("refused", "not_enrolled"), UNSIGNED),
    "identity.rotation": READ, "identity.get": READ, "clock.get": READ, "clock.set": WRITE, "advert.send": (OK, UNSIGNED),
    "device.reboot": (None, None),     # it ends the device: test_device_ops.py runs it on every kind
    "device.reset": (("invalid", "bad-scope"), ("invalid", "bad-scope")),
    "identity.key.export": (OK, ("refused", "signed-only")),
    "job.get": (BAD, BAD), "job.list": READ, "job.ack": (BAD, UNSIGNED), "job.cancel": (BAD, UNSIGNED), "job.confirm": (BAD, UNSIGNED),
    "update.manifest": (BAD, BAD), "update.manifest.part": (BAD, BAD), "update.status": READ, "update.offer": (BAD, UNSIGNED),
    "update.chunk": (BAD, BAD), "update.floor.recover": (("refused", "signature-required"), UNSIGNED),
    "channel.list": READ, "channel.get": READ_ARGS, "channel.put": WRITE, "channel.remove": WRITE,
    "mgmt.channel.get": READ, "mgmt.channel.bind": WRITE, "mgmt.channel.rotate": WRITE, "mgmt.channel.unbind": (OK, UNSIGNED),
    "audit.list": READ, "debug.list": (OK, ("refused", "enrolled-unsigned")), "cli.run": WRITE,
    "net.profile.clear": WRITE, "net.restart": (None, None),   # it cuts the links: test_net_profile_ops.py
    "mqtt.profile.anchor": WRITE,
    "diag.wifi.scan": (OK, ("refused", "enrolled-unsigned")),   # as debug.list, with the private class
}
NETWORK = {"net.profile.clear", "net.restart", "mqtt.profile.anchor"}   # on a build with a network only
WIFI = {"diag.wifi.scan"}   # on a build with Wi-Fi only
NOT_OFFERED = {"room_server": {"rf.request"} | NETWORK | WIFI}


def table():
    ops = re.findall(r'^      \{"([a-z0-9_.]+)", \w+, PRIV_\w+, (?:true|false)', open(SHARED).read(), re.M)
    assert len(ops) == len(set(ops)), "an operation is in the table twice"
    return ops


def capabilities(d):
    caps, cursor = [], 0
    while True:
        r = d.i.request("hello", {"cursor": cursor} if cursor else None)["result"]
        caps += r["capabilities"]
        if "next" not in r:
            return caps
        cursor = r["next"]


def test_every_shared_operation_has_a_row_and_no_transport_repeats_one():
    ops = table()
    assert ops[0] == "hello" and len(ops) > 50, ops
    assert sorted(ROWS) == sorted(ops), "SharedOps.h and the rows above differ"
    root = os.path.join(os.path.dirname(SHARED), "..", "..", "..")
    for f in ("src/helpers/iface/ConsoleIface.cpp", "examples/companion_radio/MeconIface.cpp"):
        own = re.findall(r'^  \{"([a-z0-9_.]+)", \w+, PRIV_\w+, (?:true|false)', open(os.path.join(root, f)).read(), re.M)
        assert len(own) > 20, own
        assert not set(own) & set(ops), "%s defines a shared operation again: %s" % (f, sorted(set(own) & set(ops)))


@pytest.mark.parametrize("enrolled", [False, True], ids=["standalone", "enrolled"])
@pytest.mark.parametrize("kind", KINDS)
def test_the_shared_table_answers_alike_on_every_transport(ether, nodes, kind, enrolled):
    d = target(nodes, ether, kind, "so" + kind[:2] + str(int(enrolled)))
    if enrolled:
        assert d.provision()["status"] == "ok"
    hidden = NOT_OFFERED.get(kind, set())
    caps = capabilities(d)
    assert [op for op in table() if op not in hidden] == [c for c in caps if c in ROWS], "hello offers the table, in its order"
    assert "update.lora.frame" not in caps, "an OFFER_NEVER operation is served and not listed"
    own = "contact.list" if kind == "companion_standalone" else "board.get"
    assert own in caps and d.i.request(own)["status"] == "ok", "the transport's own table is searched after the shared one"
    wrong = {}
    for op, row in ROWS.items():
        want = row[enrolled]
        if want is None:
            continue
        r = d.i.request(op)
        got = (r["status"], r.get("error"))
        if kind == "room_server" and op in NETWORK | WIFI:
            want = ("unknown-op", None)
        if got != want:
            wrong[op] = (want, got)
        elif got[0] == "ok":
            problems = mecon_schema.check(r["result"], mecon_schema.load(op + ".result.json"))
            if problems:
                wrong[op] = problems
    assert not wrong, wrong
