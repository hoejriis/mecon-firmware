"""CompanionClient.request on a socket shared with an IfaceClient (no simulated node needed).

A subscribed stream's events arrive as CMD_MECON (0x7F) frames at any time. A Companion command's answer must not be
taken from one of them, and the IfaceClient reading the same socket must still get them, in order.
"""
import json
import os
import socket
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
from harness import CompanionClient  # noqa: E402
import mecon_iface  # noqa: E402


class FakeSock:
    """Gives back the bytes queued in `rx`, in chunks, then times out; records what is sent."""

    def __init__(self, rx, chunk=7):
        self.rx, self.chunk, self.sent = rx, chunk, b""

    def settimeout(self, t):
        pass

    def sendall(self, b):
        self.sent += b

    def recv(self, n):
        if not self.rx:
            raise socket.timeout()
        out, self.rx = self.rx[:min(n, self.chunk)], self.rx[min(n, self.chunk):]
        return out


def frame(payload):
    return b">" + struct.pack("<H", len(payload)) + payload


def event_frames(ev):
    msg = json.dumps(ev, separators=(",", ":")).encode()
    return list(mecon_iface.fragment(msg, 9))


def test_an_interface_event_before_the_answer_is_kept_for_the_interface_client():
    ev = {"v": 1, "ev": "observations", "seq": 1, "ts": None, "pad": "x" * 300}   # more than one frame
    frames = event_frames(ev)
    assert len(frames) > 1
    answer = bytes([0]) + b"ok"
    push = bytes([0x83, 1])
    rx = b"".join(frame(f) for f in frames[:1]) + frame(push) + b"".join(frame(f) for f in frames[1:]) + frame(answer)
    c = CompanionClient(None, sock=FakeSock(rx))
    assert c.request(bytes([6, 0, 0, 0, 0]), timeout=2.0) == answer
    assert c.pushes == [push]
    i = mecon_iface.IfaceClient(c._send, c._read_frame)
    assert i.read_message(1.0) == ev


def test_a_command_with_no_answer_still_times_out_and_keeps_the_event():
    ev = {"v": 1, "ev": "inbox", "seq": 2, "ts": None}
    c = CompanionClient(None, sock=FakeSock(b"".join(frame(f) for f in event_frames(ev))))
    try:
        c.request(bytes([5]), timeout=0.6)
    except TimeoutError:
        pass
    else:
        raise AssertionError("no answer must time out")
    assert mecon_iface.IfaceClient(c._send, c._read_frame).read_message(1.0) == ev
