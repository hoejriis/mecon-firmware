"""MeshCore native Companion protocol over any frame transport (Issue #679).

A transport is two callables: ``send_frame(bytes)`` writes one whole Companion frame, ``read_frame(timeout)`` returns the
next whole frame the device sent, or None on timeout. Framing is the transport's business: BLE carries one frame per GATT
write and per notification with no length prefix (tools/bench/ble_transport.py); USB wraps a frame in '<'/'>' and a
little-endian length (sim/harness.py, tools/mecon_iface_hw.py). This module only encodes and decodes the frames
(examples/companion_radio/MyMesh.cpp), so the simulator and the bench speak through one decoder: sim/harness.py's
CompanionClient.parse_message calls parse_message() here.

Interface frames (code 0x7F, tools/mecon_iface.py) ride the same link. They are fed to a reassembler as they arrive and
their events are kept, so a native command and a device-interface request can share one held link.
"""
import json
import os
import struct
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import mecon_iface  # noqa: E402

# ---- command codes (MyMesh.cpp, #define CMD_*)
CMD_APP_START, CMD_SEND_TXT_MSG, CMD_SEND_CHANNEL_TXT_MSG, CMD_GET_CONTACTS = 1, 2, 3, 4
CMD_SYNC_NEXT_MESSAGE, CMD_DEVICE_QUERY, CMD_GET_CHANNEL = 10, 22, 31
CMD_SEND_LOGIN, CMD_SEND_STATUS_REQ = 26, 27

# ---- response codes (< 0x80, one per command)
RESP_OK, RESP_ERR, RESP_CONTACTS_START, RESP_CONTACT, RESP_END_OF_CONTACTS = 0, 1, 2, 3, 4
RESP_SELF_INFO, RESP_SENT = 5, 6
RESP_CONTACT_MSG_RECV, RESP_CHANNEL_MSG_RECV = 7, 8
RESP_NO_MORE_MESSAGES, RESP_DEVICE_INFO = 10, 13
RESP_CONTACT_MSG_RECV_V3, RESP_CHANNEL_MSG_RECV_V3, RESP_CHANNEL_INFO = 16, 17, 18

# ---- push codes (>= 0x80, sent at any time)
PUSH_SEND_CONFIRMED, PUSH_MSG_WAITING = 0x82, 0x83
PUSH_LOGIN_SUCCESS, PUSH_LOGIN_FAIL, PUSH_STATUS_RESPONSE = 0x85, 0x86, 0x87

# ---- error codes (the byte after RESP_ERR)
ERR_UNSUPPORTED_CMD, ERR_NOT_FOUND, ERR_TABLE_FULL, ERR_BAD_STATE, ERR_FILE_IO, ERR_ILLEGAL_ARG, ERR_NOT_PERMITTED = range(1, 8)
ERR_NAMES = {1: "unsupported-cmd", 2: "not-found", 3: "table-full", 4: "bad-state", 5: "file-io", 6: "illegal-arg",
             7: "not-permitted"}

TXT_TYPE_PLAIN, TXT_TYPE_CLI_DATA, TXT_TYPE_SIGNED_PLAIN = 0, 1, 2
MAX_FRAME_SIZE = 176          # src/helpers/BaseSerialInterface.h
PROTOCOL_VER = 3              # DEVICE_QUERY app version: 3 asks for the V3 message frames (SNR in the frame)

# A Repeater's status, struct RepeaterStats (examples/simple_repeater/MyMesh.h), little-endian with no padding
REPEATER_STATS = struct.Struct("<HHhhIIIIIIIIHhHHII")
REPEATER_STATS_FIELDS = ("batt_mv", "tx_queue_len", "noise_floor", "last_rssi", "packets_recv", "packets_sent", "air_time_s",
                         "up_time_s", "sent_flood", "sent_direct", "recv_flood", "recv_direct", "err_events", "last_snr",
                         "direct_dups", "flood_dups", "rx_air_time_s", "recv_errors")


class CompanionError(Exception):
    """The device answered RESP_ERR (or something the caller cannot use)."""

    def __init__(self, what, code=None):
        super().__init__("%s: %s" % (what, ERR_NAMES.get(code, code)))
        self.code = code


# ---- pure codec -----------------------------------------------------------------------------------------------------

def parse_message(f):
    """One reply to CMD_SYNC_NEXT_MESSAGE as a dict. kind is "direct" or "channel"; "from" is the 6-byte key prefix."""
    c = f[0]
    if c == RESP_CONTACT_MSG_RECV_V3:     # snr, 2 reserved, pubkey6, path_len, txt_type, ts, [signer4,] text
        snr, rest = struct.unpack_from("b", f, 1)[0] / 4.0, 4
    elif c == RESP_CONTACT_MSG_RECV:      # pubkey6, path_len, txt_type, ts, [signer4,] text (an app that did not ask for V3)
        snr, rest = 0.0, 1
    elif c == RESP_CHANNEL_MSG_RECV_V3:   # snr, 2 reserved, chan_idx, path_len, txt_type, ts, text
        return {"kind": "channel", "snr": struct.unpack_from("b", f, 1)[0] / 4.0, "channel": f[4], "path_len": f[5],
                "txt_type": f[6], "ts": struct.unpack_from("<I", f, 7)[0], "text": f[11:].decode(errors="replace")}
    elif c == RESP_CHANNEL_MSG_RECV:      # chan_idx, path_len, txt_type, ts, text
        return {"kind": "channel", "snr": 0.0, "channel": f[1], "path_len": f[2], "txt_type": f[3],
                "ts": struct.unpack_from("<I", f, 4)[0], "text": f[8:].decode(errors="replace")}
    else:
        raise AssertionError("unexpected message frame %r" % bytes(f[:20]))
    m = {"kind": "direct", "snr": snr, "from": bytes(f[rest:rest + 6]), "path_len": f[rest + 6], "txt_type": f[rest + 7],
         "ts": struct.unpack_from("<I", f, rest + 8)[0]}
    text = rest + 12
    if m["txt_type"] == TXT_TYPE_SIGNED_PLAIN:   # a 4-byte signer prefix comes before the text
        m["signer"] = bytes(f[text:text + 4])
        text += 4
    m["text"] = f[text:].decode(errors="replace")
    return m


def parse_sent(f):
    """RESP_CODE_SENT: flood flag, the expected ACK code (4 bytes, 0 when none is expected) and the timeout estimate (ms)."""
    if len(f) < 10 or f[0] != RESP_SENT:
        raise CompanionError("not a sent frame %r" % bytes(f[:12]))
    return {"flood": bool(f[1]), "ack": bytes(f[2:6]), "timeout_ms": struct.unpack_from("<I", f, 6)[0]}


def parse_confirmed(f):
    """PUSH_CODE_SEND_CONFIRMED: the ACK code and the round trip in ms."""
    return {"ack": bytes(f[1:5]), "trip_ms": struct.unpack_from("<I", f, 5)[0]}


def parse_contact(f):
    return {"key": bytes(f[1:33]), "type": f[33], "flags": f[34], "path_len": f[35],
            "name": bytes(f[100:132]).split(b"\0")[0].decode(errors="replace")}


def encode_app_start(app=b"mecon-bench"):
    return bytes([CMD_APP_START]) + b"\0" * 7 + app


def encode_device_query(ver=PROTOCOL_VER):
    return bytes([CMD_DEVICE_QUERY, ver])


def encode_send_dm(prefix, text, ts, txt_type=TXT_TYPE_PLAIN, attempt=0):
    if len(prefix) < 6:
        raise ValueError("a recipient needs at least a 6-byte key prefix")
    return bytes([CMD_SEND_TXT_MSG, txt_type, attempt]) + struct.pack("<I", ts) + bytes(prefix[:6]) + text.encode()


def encode_send_cli(prefix, text, ts=0):
    """A command line for a logged-in server, as CLI data. The Companion stamps it with its own clock and expects no ACK."""
    return encode_send_dm(prefix, text, ts, TXT_TYPE_CLI_DATA)


def _full_key(pub_key):
    if len(pub_key) != 32:
        raise ValueError("login and status need the full 32-byte public key")
    return bytes(pub_key)


def encode_login(pub_key, password):
    """CMD_SEND_LOGIN: the server's key, then the password with no terminator (the radio carries at most 15 bytes of it)."""
    return bytes([CMD_SEND_LOGIN]) + _full_key(pub_key) + password.encode()


def encode_status_req(pub_key):
    return bytes([CMD_SEND_STATUS_REQ]) + _full_key(pub_key)


def parse_login(f):
    """PUSH_CODE_LOGIN_SUCCESS or LOGIN_FAIL: a flag byte, then the server's 6-byte key prefix. A success from current server
    firmware goes on with its time, the ACL permissions and its firmware level; the legacy "OK" answer stops at the prefix."""
    if len(f) < 8 or f[0] not in (PUSH_LOGIN_SUCCESS, PUSH_LOGIN_FAIL):
        raise CompanionError("not a login push %r" % bytes(f[:16]))
    r = {"ok": f[0] == PUSH_LOGIN_SUCCESS, "prefix": bytes(f[2:8])}
    if r["ok"]:
        r["is_admin"] = bool(f[1])
        if len(f) >= 14:
            r["server_time"] = struct.unpack_from("<I", f, 8)[0]
            r["permissions"], r["fw_ver_level"] = f[12], f[13]
    return r


def parse_status(f):
    """PUSH_CODE_STATUS_RESPONSE from a Repeater: a reserved byte, the 6-byte key prefix, then RepeaterStats. Bytes after
    the struct are the radio's block padding. A Room server answers with another struct, which this does not decode."""
    if len(f) < 8 + REPEATER_STATS.size or f[0] != PUSH_STATUS_RESPONSE:
        raise CompanionError("not a Repeater status push (%d bytes)" % len(f))
    r = dict(zip(REPEATER_STATS_FIELDS, REPEATER_STATS.unpack_from(f, 8)))
    r["last_snr"] /= 4.0
    r["prefix"] = bytes(f[2:8])
    return r


def encode_send_channel(slot, text, ts):
    return bytes([CMD_SEND_CHANNEL_TXT_MSG, TXT_TYPE_PLAIN, slot]) + struct.pack("<I", ts) + text.encode()


# ---- the session ----------------------------------------------------------------------------------------------------

class Companion:
    """A native Companion session over a frame transport. Not thread-safe: one caller at a time."""

    def __init__(self, send_frame, read_frame):
        self._send = send_frame
        self._read = read_frame
        self.pushes = []            # unclaimed pushes (>= 0x80), oldest first
        self.events = []            # interface events, as dicts with "ev"
        self.iface_results = {}     # interface results by request id
        self.native_stray = []      # native replies that arrived with nobody waiting
        self.rx = mecon_iface.Reassembler()
        self.ids = 0
        self.self_info = None
        self.device_info = None

    # -- framing level
    def pump(self, timeout):
        """Read one frame. Pushes, interface frames and stray replies are filed; a native reply is returned, else None."""
        f = self._read(timeout)
        if not f:
            return None
        f = bytes(f)
        if f[0] >= 0x80:
            self.pushes.append(f)
            return None
        if f[0] == mecon_iface.FRAME_CODE:
            try:
                msg = self.rx.feed(f)
            except ValueError:
                return None
            if msg is not None:
                try:
                    m = json.loads(msg.decode("utf-8"))
                except ValueError:
                    return None
                if "ev" in m:
                    self.events.append(m)
                else:
                    self.iface_results[m.get("id")] = m
            return None
        return f

    def request(self, payload, timeout=5.0):
        """Send one command and return the first native reply."""
        self._send(bytes(payload))
        end = time.time() + timeout
        while time.time() < end:
            f = self.pump(min(0.5, max(0.05, end - time.time())))
            if f is not None:
                return f
        raise TimeoutError("no reply to command %d" % payload[0])

    def request_ok(self, payload, timeout=5.0):
        f = self.request(payload, timeout)
        if f[0] == RESP_ERR:
            raise CompanionError("command %d" % payload[0], f[1] if len(f) > 1 else None)
        return f

    # -- session
    def device_query(self):
        f = self.request_ok(encode_device_query())
        if f[0] != RESP_DEVICE_INFO:
            raise CompanionError("device query answered %d" % f[0])
        self.device_info = {"fw_ver_code": f[1], "version": bytes(f[60:80]).split(b"\0")[0].decode(errors="replace")
                            if len(f) >= 80 else ""}
        return self.device_info

    def app_start(self, app=b"mecon-bench"):
        f = self.request_ok(encode_app_start(app))
        if f[0] != RESP_SELF_INFO:
            raise CompanionError("app start answered %d" % f[0])
        self.self_info = {"pub_key": bytes(f[4:36])}
        if len(f) >= 58:   # the radio, as examples/companion_radio/MyMesh.cpp writes it: freq in kHz, bandwidth in Hz
            self.self_info["freq_khz"], self.self_info["bw_hz"] = struct.unpack_from("<II", f, 48)
        return self.self_info

    def open(self):
        """The order the stock app uses: DEVICE_QUERY (asks for V3 frames), then APP_START."""
        self.device_query()
        return self.app_start()

    # -- messages
    def sync_messages(self, max_messages=200):
        """CMD_SYNC_NEXT_MESSAGE until RESP_CODE_NO_MORE_MESSAGES; the decoded messages, oldest first."""
        out = []
        for _ in range(max_messages):
            f = self.request_ok(bytes([CMD_SYNC_NEXT_MESSAGE]))
            if f[0] == RESP_NO_MORE_MESSAGES:
                return out
            out.append(parse_message(f))
        raise CompanionError("sync did not end in %d messages" % max_messages)

    def poll_messages(self, duration, want=None, interval=2.0):
        """Sync now and whenever MSG_WAITING arrives (or every ``interval`` s) for ``duration`` s, or until want(msgs) is true."""
        out, end = [], time.time() + duration
        while True:
            out += self.sync_messages()
            if want is not None and want(out):
                return out
            left = end - time.time()
            if left <= 0:
                return out
            stop = time.time() + min(interval, left)
            while time.time() < stop:   # idle until a push says there is something, or the interval ends
                self.pump(min(0.3, max(0.05, stop - time.time())))
                if any(p[0] == PUSH_MSG_WAITING for p in self.pushes):
                    self.pushes = [p for p in self.pushes if p[0] != PUSH_MSG_WAITING]
                    break

    def send_dm(self, prefix, text, ts=None):
        """CMD_SEND_TXT_MSG; the RESP_CODE_SENT fields, or CompanionError (not-found: no such contact)."""
        f = self.request_ok(encode_send_dm(prefix, text, ts or int(time.time())))
        return parse_sent(f)

    def send_channel(self, slot, text, ts=None):
        """CMD_SEND_CHANNEL_TXT_MSG. Returns {"ok": bool, "err": code or None}: a refusal is an answer, not an exception."""
        f = self.request(encode_send_channel(slot, text, ts or int(time.time())))
        if f[0] == RESP_OK:
            return {"ok": True, "err": None}
        if f[0] == RESP_ERR:
            return {"ok": False, "err": f[1] if len(f) > 1 else None}
        raise CompanionError("channel send answered %d" % f[0])

    def get_contacts(self, idle_s=10.0):
        """Every contact, in the device's order. A stall timeout, not a total one: a long list over BLE takes a while (525
        contacts took 36 s on a Heltec V3), so the wait only ends early when no frame came for ``idle_s``."""
        f = self.request_ok(bytes([CMD_GET_CONTACTS]))
        if f[0] != RESP_CONTACTS_START:
            raise CompanionError("contacts answered %d" % f[0])
        out, last = [], time.time()
        while time.time() - last < idle_s:
            fr = self.pump(0.5)
            if fr is None:
                continue
            last = time.time()
            if fr[0] == RESP_END_OF_CONTACTS:
                return out
            if fr[0] == RESP_CONTACT:
                out.append(parse_contact(fr))
        raise TimeoutError("contacts stalled: no frame for %.0f s after %d contacts" % (idle_s, len(out)))

    # -- pushes
    def take_push(self, code):
        for i, p in enumerate(self.pushes):
            if p[0] == code:
                return self.pushes.pop(i)
        return None

    def wait_push(self, code, timeout, match=None):
        """The first push with this code, or one of a tuple of codes (and match(frame) true), or None after ``timeout`` s."""
        codes = code if isinstance(code, tuple) else (code,)
        end = time.time() + timeout
        while True:
            for i, p in enumerate(self.pushes):
                if p[0] in codes and (match is None or match(p)):
                    return self.pushes.pop(i)
            left = end - time.time()
            if left <= 0:
                return None
            self.pump(min(0.5, left))

    # -- a server (Repeater) as an app uses it
    def _ask_server(self, payload, pub_key, codes, timeout):
        """Send a login or a status request and return this server's push, or None. An earlier push from it is dropped."""
        def mine(p):
            return p[2:8] == bytes(pub_key[:6])
        self.pushes = [p for p in self.pushes if not (p[0] in codes and mine(p))]
        parse_sent(self.request_ok(payload))
        return self.wait_push(codes, timeout, match=mine)

    def login(self, pub_key, password, timeout=30.0):
        """The decoded login push, or None when the server does not answer (a Repeater is silent on a wrong password)."""
        f = self._ask_server(encode_login(pub_key, password), pub_key, (PUSH_LOGIN_SUCCESS, PUSH_LOGIN_FAIL), timeout)
        return None if f is None else parse_login(f)

    def status(self, pub_key, timeout=30.0):
        """A Repeater's decoded status, or None when it does not answer."""
        f = self._ask_server(encode_status_req(pub_key), pub_key, (PUSH_STATUS_RESPONSE,), timeout)
        return None if f is None else parse_status(f)

    def run_cli(self, pub_key, command, timeout=60.0):
        """Send a command line to a logged-in server; its reply text, or None. Queued messages are read off the device
        before the send (so an earlier reply is not taken for this one) and while waiting; they are not handed back."""
        self.sync_messages()
        parse_sent(self.request_ok(encode_send_cli(pub_key[:6], command)))

        def replies(msgs):
            return [m["text"] for m in msgs if m["kind"] == "direct" and m["txt_type"] == TXT_TYPE_CLI_DATA
                    and m["from"] == bytes(pub_key[:6])]
        got = replies(self.poll_messages(timeout, want=replies))
        return got[0] if got else None

    # -- device interface over the same link
    def iface_request(self, op, args=None, timeout=10.0, rid=None):
        self.ids += 1
        rid = rid or "b-%d" % self.ids
        env = {"v": 1, "id": rid, "op": op}
        if args is not None:
            env["args"] = args
        for fr in mecon_iface.fragment(json.dumps(env, separators=(",", ":")).encode(), self.ids):
            self._send(fr)
        end = time.time() + timeout
        while time.time() < end:
            if rid in self.iface_results:
                return self.iface_results.pop(rid)
            self.pump(min(0.5, max(0.05, end - time.time())))
        if rid in self.iface_results:
            return self.iface_results.pop(rid)
        raise TimeoutError("no result for %s" % op)

    def wait_events(self, ev, timeout, match=None, until=None):
        """Collect interface events named ``ev`` that match, until ``until(collected)`` is true or ``timeout`` s pass."""
        got, end = [], time.time() + timeout
        while True:
            keep = []
            for e in self.events:
                if e.get("ev") == ev and (match is None or match(e)):
                    got.append(e)
                else:
                    keep.append(e)
            self.events = keep
            if until is not None and until(got):
                return got
            left = end - time.time()
            if left <= 0:
                return got
            self.pump(min(0.5, left))
