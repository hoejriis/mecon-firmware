"""Node discovery on an enrolled Companion (docs/CLI.md, "Node discovery").

`CMD_SEND_CONTROL_DATA` is raw transmission, a `write` frame, so once a Companion holds a Deployment record an unsigned
caller is refused it. A node-discovery request (control type 0x80 in the upper four bits; what the app's "Discover
Repeaters" and "Discover Sensors" send) stays open to the cable and to a phone paired with the device's own PIN, in Normal
posture, at most one per 10 seconds (`ERR_CODE_BAD_STATE`, 4, when sooner). Every other control type, every other
transport, Hardened and a corrupt record answer `ERR_CODE_NOT_PERMITTED` (7) as before.

The Companion TCP port has no enrolled simulated build (the standalone build's TCP side is inert), and native frames do not
travel over MQTT at all: those callers are covered by the native tests of Cli::discoveryOpen and, for the TCP port of a
device with no record, by test_companion_frame_gate.py. A default-PIN BLE link, the untrusted row those share, is checked
here end to end.

What this does not show: the real BLE stack and a phone running the app. That needs a board and a phone.
"""
import os
import struct
import time

import pytest

from sim import harness
from sim.harness import CompanionClient
from test_deployment_authority import Dev

RTC = 1760000000
PIN = 424242            # a per-device PIN: a paired phone
DEFAULT = 123456        # the published default: authenticates nobody
CMD_SEND_CONTROL_DATA = 55
CMD_SET_ADVERT_NAME = 8
ERR_BAD_STATE = 4
PUSH_CONTROL_DATA = 0x8E
ADV_TYPE_REPEATER = 2
PAYLOAD_TYPE_CONTROL = 0x0B
pytestmark = pytest.mark.timescale(10)


def discover(tag=0x01020304, flags=0x81):
    """A node-discovery request as the app sends it: the type with its flags (bit 0: prefix only), the node-type filter,
    a tag."""
    return bytes([CMD_SEND_CONTROL_DATA, flags, 1 << ADV_TYPE_REPEATER]) + struct.pack("<I", tag)


def ok(f):
    return f[0] == harness.RESP_OK


def refused(f):
    return f[0] == harness.RESP_ERR and f[1] == harness.ERR_NOT_PERMITTED


def too_soon(f):
    return f[0] == harness.RESP_ERR and f[1] == ERR_BAD_STATE


def boot(nodes, name, pin, posture=None, enrol=True, seed=31, **kw):
    """A standalone Companion booted with BLE PIN `pin` (and `posture`), provisioned over the cable unless `enrol` is False.
    Returns the node and its cable client."""
    n = nodes("companion_standalone", name, seed=seed, rtc=RTC, **kw).start()
    c = CompanionClient(n)
    c.app_start()
    assert c.cli("set pin %d" % pin).startswith("> pin is now")
    if posture:
        assert c.cli("set posture %s" % posture) == "OK - posture %s" % posture
    c.close()
    n.restart()
    d = Dev(n)
    if enrol:
        assert d.provision()["status"] == "ok"
    return n, d


def phone(n, pin=PIN):
    b = n.connect_ble(pin)
    b.device_query()
    b.app_start()
    return b


def control_tx(ether, node):
    return [t for t in ether.tx_of(node) if t.data and (t.data[0] >> 2) & 0x0F == PAYLOAD_TYPE_CONTROL]


def wait_discover_response(client, tag, timeout=20.0):
    end = time.time() + timeout
    while time.time() < end:
        f = client._read_frame(0.5)
        if f and f[0] == PUSH_CONTROL_DATA and (f[4] & 0xF0) == 0x90 and struct.unpack_from("<I", f, 6)[0] == tag:
            return f
    return None


def test_a_paired_phone_discovers_a_repeater_on_an_enrolled_companion(ether, nodes):
    n, d = boot(nodes, "dc", PIN, ether_path=ether.path)
    rep = nodes("repeater", "dr", seed=32, rtc=RTC, ether_path=ether.path).start()
    assert ether.wait_for_nodes(["dc", "dr"])
    ether.set_link("dc", "dr")
    b = phone(n)
    assert refused(b.request(bytes([CMD_SET_ADVERT_NAME]) + b"x")), "enrolled: a settings frame is still refused"
    before = len(control_tx(ether, "dc"))
    assert ok(b.request(discover(tag=0x5A5A0001))), "a discovery request from a paired phone"
    f = wait_discover_response(b, 0x5A5A0001)
    assert f is not None, "no discovery response reached the phone"
    assert f[4] == 0x90 | ADV_TYPE_REPEATER
    assert len(control_tx(ether, "dc")) == before + 1, "exactly one request went on the air"
    assert rep.proc.poll() is None


def test_the_cable_discovers_and_requests_are_spaced_ten_seconds_apart(nodes):
    n, d = boot(nodes, "ds", PIN, enrol=False, seed=33)
    # no record: the table decides, as for any write frame, and there is no spacing
    assert ok(d.c.request(discover()))
    assert ok(d.c.request(discover()))
    assert d.provision()["status"] == "ok"
    assert ok(d.c.request(discover())), "enrolled: the cable's discovery request"
    assert too_soon(d.c.request(discover())), "a second one within 10 s"
    b = phone(n)
    assert too_soon(b.request(discover())), "the spacing is the device's, not the link's"
    time.sleep(1.2)                                                  # 12 s of device time at timescale 10
    assert ok(b.request(discover())), "after 10 s a request is let through again"
    assert too_soon(d.c.request(discover()))


@pytest.mark.parametrize("ctl", [0x90, 0x92, 0xA0, 0xF0, 0x00, 0x01], ids=lambda c: "0x%02x" % c)
def test_other_control_types_stay_refused_once_enrolled(nodes, ctl):
    n, d = boot(nodes, "dt%02x" % ctl, PIN, seed=34)
    b = phone(n)
    body = bytes([CMD_SEND_CONTROL_DATA, ctl, 0]) + struct.pack("<I", 7)
    assert refused(b.request(body)), "paired phone, control type 0x%02x" % ctl
    assert refused(d.c.request(body)), "cable, control type 0x%02x" % ctl
    assert ok(b.request(discover())), "the request itself still goes through on the same link"


def test_a_default_pin_phone_is_refused(nodes):
    n, d = boot(nodes, "dd", DEFAULT, seed=35)
    b = phone(n, DEFAULT)
    assert refused(b.request(discover())), "a default PIN authenticates nobody"
    assert ok(d.c.request(discover())), "the cable of the same device may"


def test_hardened_keeps_discovery_refused(nodes):
    n, d = boot(nodes, "dh", PIN, posture="hardened", seed=36)
    b = phone(n)
    assert refused(b.request(discover())), "Hardened: the enrolled table, no unsigned transmission"


def test_a_device_with_no_record_is_unchanged(nodes):
    n, d = boot(nodes, "dn", PIN, posture="hardened", enrol=False, seed=37)
    b = phone(n)
    assert ok(b.request(discover())), "no record: a paired phone may, in Hardened too, as before"
    assert ok(b.request(bytes([CMD_SEND_CONTROL_DATA, 0x90, 0]) + struct.pack("<I", 7))), "and any control type"


def test_a_corrupt_record_keeps_discovery_refused(nodes):
    """A corrupt record keeps its own column (AUTHORITY.md section 9): a paired phone reads only, the cable identifies the
    device and may reset the record. Neither sends a discovery request."""
    n, d = boot(nodes, "dk", PIN, seed=38)
    assert ok(d.c.request(discover())), "intact: the cable may"
    n.stop()
    for f in ("mecon_dep_a", "mecon_dep_b"):
        p = os.path.join(n.dir, f)
        if os.path.exists(p):
            open(p, "wb").write(b"\x00garbage")
    n.start()
    d.attach()
    assert d.i.request("deployment.get")["result"] == {"state": "corrupt"}
    b = phone(n)
    assert refused(b.request(discover())), "corrupt record: a paired phone reads only"
    assert refused(d.c.request(discover())), "corrupt record: the cable identifies and resets, nothing more"
