"""Receive-side bounds taken from upstream MeshCore's dev branch after v1.19.0 (Issue #164). The packets here are
encrypted as a real peer would send them (X25519 of the Ed25519 keys, AES-128 ECB and a 2-byte HMAC-SHA256, as
src/Utils.cpp does), so each check is reached through the normal receive path."""
import hashlib
import hmac
import os
import struct
import sys
import time

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import mecon_kx  # noqa: E402
from ed25519_ref import public_key  # noqa: E402
from sim.harness import CliClient, CompanionClient  # noqa: E402

RTC = 1760000000
ROUTE_DIRECT = 0x02
TYPE_RESPONSE = 0x01
TYPE_PATH = 0x08
TYPE_ANON_REQ = 0x07
ANON_REQ_TYPE_REGIONS = 0x01
CMD_SEND_STATUS_REQ = 27
PUSH_STATUS_RESPONSE = 0x87
PUSH_PATH_UPDATED = 0x81
SEED = bytes(range(1, 33))           # a peer that is not a node of the sim: its packets are built here


def encrypt_then_mac(secret, plain):
    """Utils::encryptThenMAC: zero-padded AES-128 ECB blocks under secret[:16], then the first 2 bytes of
    HMAC-SHA256(secret, ciphertext)."""
    plain = plain + b"\0" * (-len(plain) % 16)
    ct = b"".join(mecon_kx.aes128_encrypt_block(secret[:16], plain[i:i + 16]) for i in range(0, len(plain), 16))
    return hmac.new(secret, ct, hashlib.sha256).digest()[:2] + ct


def direct(ptype, payload):
    return bytes([(ptype << 2) | ROUTE_DIRECT, 0]) + payload   # no path: the packet is for the node that hears it


def anon_req(node_pub, plain):
    secret = mecon_kx.shared_secret(SEED, node_pub)
    return direct(TYPE_ANON_REQ, node_pub[:1] + public_key(SEED) + encrypt_then_mac(secret, plain))


def sent_by(ether, src, since, ptype):
    return [t for t in ether.tx_log[since:] if t.src == src and (t.data[0] >> 2) & 0x0F == ptype]


@pytest.mark.lockstep()
def test_an_anonymous_request_whose_reply_path_overruns_its_data_gets_no_reply(ether, nodes):
    """upstream e7c410b5: the regions request's reply path must fit the decrypted data. A 16-byte block leaves 11
    bytes after the type; a path that claims 20 hops of 1 byte was copied from past them and answered along it."""
    n = nodes("repeater", "rp", seed=3, rtc=RTC, ether_path=ether.path).start()
    assert ether.wait_for_nodes(["rp"])
    pub = bytes.fromhex(CliClient(n).command("get public.key").lstrip("> ").strip())

    def ask(ts, path_len, path=b""):
        before = len(ether.tx_log)
        ether.inject("rp", anon_req(pub, struct.pack("<I", ts) + bytes([ANON_REQ_TYPE_REGIONS, path_len]) + path))
        ether.wait_until_us(ether.now_us() + 8e6, timeout=20)
        return sent_by(ether, "rp", before, TYPE_RESPONSE)

    assert ask(RTC + 1, 0), "a well-formed regions request (no reply path) is answered"
    time.sleep(0.2)
    assert not ask(RTC + 2, 20), "a reply path longer than the request's data is refused, not read past it"
    assert n.proc.poll() is None


@pytest.mark.lockstep()
def test_a_status_response_of_the_largest_size_reaches_the_app_clamped(ether, nodes):
    """upstream ba63c383: onContactResponse clamps len to MAX_FRAME_SIZE - 4. The largest response (176 decrypted
    bytes) made an 8 + 172 = 180-byte frame, over the 176-byte frame limit: written past out_frame and never sent."""
    n = nodes("companion", "co", seed=3, rtc=RTC, ether_path=ether.path).start()
    assert ether.wait_for_nodes(["co"])
    c = CompanionClient(n)
    c.device_query(); c.app_start()
    peer = public_key(SEED)
    c.add_contact(peer, "peer")
    f = c.request(bytes([CMD_SEND_STATUS_REQ]) + peer)
    assert f[0] != 1, f                               # not an error: the request went out, pending_status is set
    secret = mecon_kx.shared_secret(SEED, c.pub_key)
    body = struct.pack("<I", RTC) + bytes(range(172))   # tag + 172 bytes: the most a RESPONSE carries (11 blocks)
    ether.inject("co", direct(TYPE_RESPONSE, c.pub_key[:1] + peer[:1] + encrypt_then_mac(secret, body)))
    push = c.wait_push(PUSH_STATUS_RESPONSE, timeout=15)
    assert push is not None, "the largest status response reaches the app"
    assert len(push) == 176 and push[8:] == bytes(range(168)), "clamped to the frame limit, never past it"
    assert n.proc.poll() is None


@pytest.mark.lockstep()
def test_a_returned_path_longer_than_its_data_is_dropped(ether, nodes):
    """upstream a557c2fd: a PATH payload's path_len must fit the decrypted data, with its extra_type byte. One 16-byte
    block holding a path that claims 20 hops was stored as the contact's route, made of bytes it never carried."""
    n = nodes("companion", "co", seed=3, rtc=RTC, ether_path=ether.path).start()
    assert ether.wait_for_nodes(["co"])
    c = CompanionClient(n)
    c.device_query(); c.app_start()
    peer = public_key(SEED)
    c.add_contact(peer, "peer")
    secret = mecon_kx.shared_secret(SEED, c.pub_key)

    def path(plain):
        ether.inject("co", direct(TYPE_PATH, c.pub_key[:1] + peer[:1] + encrypt_then_mac(secret, plain)))
        return c.wait_push(PUSH_PATH_UPDATED, timeout=8)

    assert path(bytes([1, 0xAB, 0x0F]) + b"one hop"), "a well-formed returned path updates the contact"
    assert path(bytes([20]) + bytes(range(0x40, 0x4F))) is None, "a path past the end of the data is refused"
    assert n.proc.poll() is None
