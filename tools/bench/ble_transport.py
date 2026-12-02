"""BLE frame transport for the MeshCore Companion (Nordic UART service), for a Linux bench host with BlueZ (Issue #679).

Framing, from the firmware (src/helpers/esp32/SerialNimBLEInterface.cpp): the client writes one whole Companion frame to the
RX characteristic and the device notifies one whole frame on TX. There is no length prefix and no '<'/'>' marker, unlike USB:
a frame is exactly one GATT write or one notification (at most MAX_FRAME_SIZE, 176 bytes, in an MTU the device asks for as
MAX_FRAME_SIZE + 3).

    t = BleTransport(name="<advertised name>")        # or address="AA:BB:CC:DD:EE:FF"
    t.connect()
    companion = meshcore_companion.Companion(t.send_frame, t.read_frame)

bleak is imported only when a connection is made, so this module imports (and its pure helpers test) without it.

Pairing. The Companion is display-only with MITM protection: its characteristics need an encrypted, authenticated link, which
means a passkey pairing in which the central enters the device's PIN. A display build with no PIN set shows a random passkey
per boot; a bench Companion has a fixed PIN set first. bleak 's pair() cannot pass a passkey: BlueZ asks a registered agent
for it, and bleak registers none. So the bond is made once, outside bleak, by `pair_with_bluetoothctl()` (or by hand with
bluetoothctl, see README.md), and bleak then connects over the stored bond with no passkey. The PIN is read from a file that
only its owner may read (mode 600), is written to bluetoothctl's standard input, and is never printed or logged.
"""
import asyncio
import os
import queue
import re
import stat
import subprocess
import threading
import time

SERVICE_UUID = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
RX_UUID = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"     # the client writes here
TX_UUID = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"     # the device notifies here
MAX_FRAME_SIZE = 176


class BleError(Exception):
    pass


def read_pin(path):
    """The PIN from a file only its owner can access: 1 to 6 digits. The value is returned, never printed."""
    st = os.stat(path)
    if st.st_mode & (stat.S_IRWXG | stat.S_IRWXO):
        raise BleError("PIN file %s must be mode 600 (no group or other access)" % path)
    pin = open(path).read().strip()
    if not re.fullmatch(r"\d{1,6}", pin):
        raise BleError("PIN file %s must hold 1 to 6 digits" % path)
    return pin


# ---- pairing through bluetoothctl -------------------------------------------------------------------------------------

_ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]|\r")


def classify_bluetoothctl_line(line):
    """What a bluetoothctl output line means for a pairing: "passkey" (it asks for the PIN), "done", "failed", or None."""
    s = _ANSI.sub("", line).lower()
    if "enter passkey" in s or "request passkey" in s:
        return "passkey"
    if "pairing successful" in s or "already paired" in s:
        return "done"
    if "failed to pair" in s or "authentication failed" in s or "not available" in s:
        return "failed"
    return None


def pair_with_bluetoothctl(address, pin_file, timeout=60.0, binary="bluetoothctl"):
    """Pair with ``address`` once, answering the passkey request from the PIN file. Returns True when BlueZ reports success.
    Needs the device in range and advertising, and no other central connected to it. Nothing bluetoothctl prints is returned
    or logged, because a passkey prompt can echo."""
    pin = read_pin(pin_file)
    p = subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
    result = {"v": None}

    def reader():
        for line in p.stdout:
            kind = classify_bluetoothctl_line(line)
            if kind == "passkey":
                p.stdin.write(pin + "\n")
                p.stdin.flush()
            elif kind in ("done", "failed"):
                result["v"] = kind == "done"
                return

    th = threading.Thread(target=reader, daemon=True)
    th.start()
    try:
        for cmd in ("agent KeyboardOnly", "default-agent", "scan on", "pair " + address, "trust " + address):
            p.stdin.write(cmd + "\n")
            p.stdin.flush()
            time.sleep(1.0 if cmd != "scan on" else 6.0)
        th.join(timeout)
    finally:
        try:
            p.stdin.write("scan off\nquit\n")
            p.stdin.flush()
        except OSError:
            pass
        try:
            p.wait(5)
        except subprocess.TimeoutExpired:
            p.kill()
    return result["v"] is True


# ---- the link -------------------------------------------------------------------------------------------------------

class BleTransport:
    """One held BLE link. send_frame(bytes) writes a frame; read_frame(timeout) returns the next notification or None."""

    def __init__(self, name=None, address=None, scan_s=10.0, connect_s=30.0):
        if bool(name) == bool(address):
            raise ValueError("give exactly one of name and address")
        self.name, self.address, self.scan_s, self.connect_s = name, address, scan_s, connect_s
        self._inbox = queue.Queue()
        self._loop = None
        self._client = None
        self._thread = None
        self.mtu = None

    def _run(self, coro, timeout):
        return asyncio.run_coroutine_threadsafe(coro, self._loop).result(timeout)

    def connect(self):
        try:
            from bleak import BleakClient, BleakScanner
        except ImportError as e:
            raise BleError("bleak is not installed: python3 -m venv .venv && .venv/bin/pip install bleak (README.md)") from e
        self._loop = asyncio.new_event_loop()
        self._thread = threading.Thread(target=self._loop.run_forever, daemon=True)
        self._thread.start()

        async def go():
            addr = self.address
            if self.name:
                dev = await BleakScanner.find_device_by_name(self.name, timeout=self.scan_s)
                if dev is None:
                    raise BleError("no device advertising %r in %.0f s (is another central connected to it?)" % (self.name, self.scan_s))
                addr = dev
            self._client = BleakClient(addr, timeout=self.connect_s)
            await self._client.connect()
            self.mtu = getattr(self._client, "mtu_size", None)
            await self._client.start_notify(TX_UUID, lambda _h, data: self._inbox.put(bytes(data)))
        try:
            self._run(go(), self.connect_s + self.scan_s + 5)
        except BleError:
            self.close()
            raise
        except Exception as e:   # bleak's errors differ per backend; the hint is the same
            self.close()
            raise BleError("connect failed (%s: %s). A device that needs its PIN must be paired first: README.md" %
                           (type(e).__name__, e)) from e
        return self

    def send_frame(self, data):
        if len(data) > MAX_FRAME_SIZE:
            raise BleError("frame of %d bytes exceeds %d" % (len(data), MAX_FRAME_SIZE))
        self._run(self._client.write_gatt_char(RX_UUID, bytes(data), response=True), 10)

    def read_frame(self, timeout):
        try:
            return self._inbox.get(timeout=max(0.0, timeout))
        except queue.Empty:
            return None

    def close(self):
        """Disconnect: a link left up stops the board advertising."""
        if self._loop is None:
            return
        try:
            if self._client is not None and self._client.is_connected:
                self._run(self._client.disconnect(), 10)
        except Exception:
            pass
        self._loop.call_soon_threadsafe(self._loop.stop)
        self._thread.join(5)
        self._loop = None
