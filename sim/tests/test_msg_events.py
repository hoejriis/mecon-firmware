"""What the debug ring says of messages (docs/contract/DEBUG.md section 5, `msg`): on simulated nodes in radio range, a
direct message leaves tx and the acknowledgement on the sender, rx and the acknowledgement on the receiver; a channel
message through a Repeater leaves its forward there; one nobody can open is a drop that says why. The ring is read with
debug.list over each node's cable. No entry holds a text, a name or a key."""
import json
import os
import sys
import time

import pytest

from sim.harness import CMD_SEND_LOGIN, RESP_SENT, CliClient, CompanionClient

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "bench"))
import companion_checks  # noqa: E402
import mecon_debug  # noqa: E402
import mecon_iface  # noqa: E402
import meshcore_companion  # noqa: E402
from test_debug_events import of, ring, wait_for  # noqa: E402

RTC = 1760000000
pytestmark = pytest.mark.timescale(10)

CHANNEL_KEY = bytes(range(16))
OTHER_KEY = bytes(range(16, 32))


def companion(nodes, ether, name, seed):
    n = nodes("companion_standalone", name, ether_path=ether.path, seed=seed, rtc=RTC).start()
    c = CompanionClient(n)
    c.device_query()
    c.app_start()
    return c, mecon_iface.IfaceClient(c._send, c._read_frame)


def repeater(nodes, ether, name, seed):
    n = nodes("repeater", name, ether_path=ether.path, seed=seed, rtc=RTC).start()
    cli = CliClient(n)
    cli.command("ver")
    return mecon_iface.ConsoleClient(cli.sock.sendall, mecon_iface.socket_lines(cli.sock))


def msgs(client):
    return of(ring(client.request), "msg")


def having(client, name, **members):
    """The first msg entry of this name with these members, or None."""
    return next((m for n, m in msgs(client) if n == "msg/" + name and all(m.get(k) == v for k, v in members.items())), None)


def test_a_direct_message_leaves_its_trace_on_both_ends(nodes, ether):
    ca, ia = companion(nodes, ether, "ma", 61)
    cb, ib = companion(nodes, ether, "mb", 62)
    assert ether.wait_for_nodes(["ma", "mb"])
    ether.set_link("ma", "mb", rssi=-93.0, snr=6.0)
    assert ca.add_contact(cb.pub_key, "bob-the-contact")[0] == 0
    assert cb.add_contact(ca.pub_key, "alice-the-contact")[0] == 0
    ca.send_direct(cb.pub_key, "text-not-to-be-seen", RTC + 5)

    acked = wait_for(lambda: having(ia, "ack", dir="in"), "the acknowledgement on the sender", 60)
    tx = having(ia, "tx")
    assert tx == {"id": acked["id"], "path": "flood", "hops": 0}, msgs(ia)
    assert acked["ms"] > 0, acked
    got = having(ib, "rx")
    assert got == {"id": tx["id"], "path": "flood", "hops": 0, "rssi": -93, "snr": 6}, msgs(ib)
    assert having(ib, "ack") == {"id": tx["id"], "dir": "out"}, msgs(ib)

    # the path is known now: the next one goes direct, and by the interface's own send its hash starts with the entry's id
    r = ia.request("message.send", {"to": cb.pub_key.hex(), "text": "second-not-to-be-seen"})
    assert r["status"] == "ok", r
    mid = r["result"]["hash"][:8]
    wait_for(lambda: having(ia, "ack", dir="in", id=mid), "the second acknowledgement", 60)
    assert having(ia, "tx", id=mid)["path"] == "direct" and having(ib, "rx", id=mid)["path"] == "direct", msgs(ia)

    for text in (json.dumps(ring(ia.request)), json.dumps(ring(ib.request))):
        for secret in ("not-to-be-seen", "bob-the", "alice-the", ca.pub_key.hex()[:12], cb.pub_key.hex()[:12], r["result"]["ack"]):
            assert secret not in text, secret


def test_a_channel_message_through_a_repeater_shows_the_forward_there(nodes, ether):
    ca, ia = companion(nodes, ether, "ca", 63)
    cb, ib = companion(nodes, ether, "cb", 64)
    ir = repeater(nodes, ether, "cr", 65)
    assert ether.wait_for_nodes(["ca", "cb", "cr"])
    ether.set_link("ca", "cr")
    ether.set_link("cr", "cb")
    for c in (ca, cb):
        assert c.set_channel(1, "ops-channel-name", CHANNEL_KEY)[0] == 0
    assert ca.send_channel(1, "text-not-to-be-seen", RTC + 5)[0] == 0

    got = wait_for(lambda: having(ib, "rx", path="channel"), "the message at the far Companion", 60)
    mid = got["id"]
    assert got["hops"] == 1 and "fwd" not in got, got
    assert having(ia, "tx", id=mid) == {"id": mid, "path": "channel", "hops": 0}, msgs(ia)
    heard, sent = having(ir, "rx", id=mid), having(ir, "tx", id=mid)
    assert heard["fwd"] is True and heard["hops"] == 0, msgs(ir)
    assert sent == {"id": mid, "path": "channel", "hops": 1, "fwd": True}, msgs(ir)
    # the sender hears its own message come back
    assert wait_for(lambda: having(ia, "drop", id=mid), "the repeat at the sender")["why"] == "duplicate"
    for i in (ia, ib, ir):
        text = json.dumps(ring(i.request))
        assert "not-to-be-seen" not in text and "ops-channel" not in text and CHANNEL_KEY.hex() not in text


def test_a_message_no_key_here_opens_is_a_drop_that_says_so(nodes, ether):
    """The most common reason a channel message is not seen: the two ends hold different keys."""
    ca, ia = companion(nodes, ether, "da", 66)
    cb, ib = companion(nodes, ether, "db", 67)
    assert ether.wait_for_nodes(["da", "db"])
    ether.set_link("da", "db", rssi=-101.0)
    assert ca.set_channel(1, "ops", CHANNEL_KEY)[0] == 0
    assert cb.set_channel(1, "ops", OTHER_KEY)[0] == 0
    assert ca.send_channel(1, "hello", RTC + 5)[0] == 0
    drop = wait_for(lambda: having(ib, "drop"), "the drop", 60)
    assert drop == {"id": having(ia, "tx")["id"], "path": "channel", "hops": 0, "why": "filtered", "rssi": -101}, msgs(ib)
    assert having(ib, "rx") is None, msgs(ib)


def test_a_flood_that_empties_the_pool_leaves_room_for_what_the_node_builds_itself(nodes, ether):
    """The Repeater's forwards wait for airtime and fill its packet pool. The forwards have spent the allowance for passing
    traffic, so the frames then heard with no free packet leave no entry; the packet it builds itself still does."""
    n = nodes("repeater", "pr", ether_path=ether.path, seed=70, rtc=RTC).start()
    cli = CliClient(n)
    cli.command("ver")
    ir = mecon_iface.ConsoleClient(cli.sock.sendall, mecon_iface.socket_lines(cli.sock))
    assert ether.wait_for_nodes(["pr"])
    for k in range(70):
        ether.inject("pr", bytes([0x02 << 2 | 0x01, 0]) + k.to_bytes(2, "little") + b"\x5A" * 38)
        time.sleep(0.02)
    wait_for(lambda: having(ir, "rx", fwd=True), "a forward")
    time.sleep(1.0)
    assert having(ir, "drop", why="queue-full") is None, msgs(ir)
    cli.command("advert.zerohop")
    drop = wait_for(lambda: having(ir, "drop", why="queue-full"), "the packet that could not be built")
    assert {k: v for k, v in drop.items() if k != "skipped"} == {"id": None, "why": "queue-full"}, drop


def test_a_login_and_a_message_held_for_airtime_say_so_once_and_then_go_out(nodes, ether):
    """The duty window keeps a node quiet just after boot, as a spent budget does later. The app is told "sent" for both at
    once. The first waits for airtime itself, the second behind it: each has one `hold`, then its `tx`."""
    ca, ia = companion(nodes, ether, "ha", 71)
    cb, _ = companion(nodes, ether, "hb", 72)
    assert ether.wait_for_nodes(["ha", "hb"])
    assert ca.add_contact(cb.pub_key, "bob")[0] == 0
    f = ca.request(bytes([CMD_SEND_LOGIN]) + cb.pub_key + b"password-not-to-be-seen"[:15])
    assert f[0] == RESP_SENT, f
    time.sleep(0.3)   # 3 s of node time: the login's turn came
    r = ia.request("message.send", {"to": cb.pub_key.hex(), "text": "held-text-not-to-be-seen"})
    assert r["status"] == "ok", r
    mid = r["result"]["hash"][:8]

    login = wait_for(lambda: having(ia, "hold", type=7), "the login held")
    dm = wait_for(lambda: having(ia, "hold", id=mid), "the message held")
    assert login["ms"] > 0 and dm["ms"] > 0 and "type" not in dm, (login, dm)
    wait_for(lambda: having(ia, "tx", id=login["id"], type=7), "the login on the air", 90)
    wait_for(lambda: having(ia, "tx", id=mid), "the message on the air", 90)
    seen = [(n, m["id"]) for n, m in msgs(ia)]
    assert seen.count(("msg/hold", login["id"])) == seen.count(("msg/hold", mid)) == 1, seen
    assert "not-to-be-seen" not in json.dumps(ring(ia.request)), seen


def test_a_packet_reused_after_a_forward_is_the_nodes_own_again(nodes, ether):
    """More forwards than the Repeater's pool has packets (32), so that its next own packet is one that carried a forward.
    They are short and fast; then a slow preset makes the advert wait for airtime, and it is told as the node's own."""
    n = nodes("repeater", "ru", ether_path=ether.path, seed=73, rtc=RTC).start()
    cli = CliClient(n)
    ir = mecon_iface.ConsoleClient(cli.sock.sendall, mecon_iface.socket_lines(cli.sock))
    assert ether.wait_for_nodes(["ru"])
    assert cli.command("tempradio 869.525,250,5,5,120").startswith("OK")
    k, end = 0, time.time() + 60   # the first ones wait out the quiet time after a boot
    while len(ether.tx_of("ru")) < 40:
        assert time.time() < end, "%d forwards of %d" % (len(ether.tx_of("ru")), k)
        ether.inject("ru", bytes([0x02 << 2 | 0x01, 0]) + k.to_bytes(2, "little") + b"\x5A" * 14)
        k += 1
        time.sleep(0.1)
    ether.wait_quiet(10.0)
    assert cli.command("tempradio 869.525,62.5,12,8,120").startswith("OK")
    time.sleep(0.3)

    def adverts_held():
        return sum(name == "msg/hold" and m.get("type") == 4 for name, m in msgs(ir))
    before = adverts_held()
    cli.command("advert.zerohop")
    wait_for(lambda: adverts_held() > before, "the advert held")


def test_the_bench_dm_ack_check_finds_its_message_in_the_ring(nodes, ether):
    """tools/bench/companion_checks.py dm-ack --key, against the firmware's own ring. The device is in no Deployment, so the
    ring is read unsigned over the cable; the signed read is held by tools/tests and test_debug_stream.py."""
    ca, _ = companion(nodes, ether, "ba", 68)
    cb, _ = companion(nodes, ether, "bb", 69)
    assert ether.wait_for_nodes(["ba", "bb"])
    ether.set_link("ba", "bb")
    assert ca.add_contact(cb.pub_key, "bob")[0] == 0
    assert cb.add_contact(ca.pub_key, "alice")[0] == 0
    c = meshcore_companion.Companion(ca._send, ca._read_frame)
    c.open()
    ok, ev = companion_checks.with_ring(
        c, mecon_debug.test_key(), lambda: companion_checks.check_dm_ack(c, cb.pub_key[:6].hex(), "bench", 2, wait_s=60),
        lambda es, seen: companion_checks.ring_after_dm_ack(es, companion_checks._sent_hash(seen)))
    assert ok, ev
    assert any("the message went on the air, its acknowledgement arrived" in x for x in ev), ev
