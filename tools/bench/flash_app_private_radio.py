#!/usr/bin/env python3
"""Write a released app image over an ESP32 bench board without letting it boot on the public radio preset.

A published image's compiled radio default is the public preset. A board keeps its own radio only if it is *saved*; a private
build reports its compiled-in private default from `get radio` even when nothing is saved, so that reading proves nothing.
This script therefore saves the private setting before it writes, and checks the radio again right after boot, before the
boot advert (about 16 s after boot):

  1. the board's MAC must be the one given;
  2. `set radio` saves the private setting with the current firmware: both it and `get radio` must answer, and the reading
     must be private, or nothing is written;
  3. the partition table must hold nvs ending at or before 0xe000, otadata at 0xe000 (0x2000 bytes), app0 as the first OTA
     slot at 0x10000 and no factory app (which would boot instead), and the image must be an ESP32 image (first byte 0xE9)
     that fits in app0. The image goes to app0 and otadata is
     erased, so app0 boots and NVS, with the saved radio, is kept;
  4. from the moment the write starts, whatever happens next (a failed write, erase or reset, a timeout, an exception or an
     interrupt), the radio is read after the board boots. If it reads anything but the private setting, or nothing, it is
     set at once, the board rebooted, and the reading checked again; the script exits 2 so the slip is reported.

Usage (each command on the bench host, the port claimed first):
  flash_app_private_radio.py --port /dev/bench/<board> --mac aa:bb:cc:dd:ee:ff --mode frames|text IMAGE.bin
  --mode frames for a Companion, text for a Repeater or Room server. --esptool and --python name the tools to run.
Exit status: 0 written and private throughout; 1 refused, nothing written; 2 a write started and something went wrong
(the write or erase failed, the board came up on another radio setting, or its radio could not be read): check the board.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
import time

PRIVATE = (868.3, 125.0, 10, 5)
HERE = os.path.dirname(os.path.abspath(__file__))
NVS_END_MAX, OTADATA, APP0 = 0xE000, (0xE000, 0x2000), 0x10000
WATCH_S = 14            # the boot advert goes out about 16 s after boot
SETBACK_S = 30


def run(cmd, timeout=180):
    """(returncode, output); a command that runs past its timeout returns 124, as timeout(1) does."""
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        out = e.stdout or b""
        return 124, (out.decode(errors="replace") if isinstance(out, bytes) else out) + "\n(timed out)"


def radio_ok(text):
    """True for the private setting, False for any other reading, None for no reading."""
    m = re.search(r"(?<![0-9.])([0-9]+\.[0-9]+),([0-9]+(?:\.[0-9]+)?),([0-9]+),([0-9]+)(?![0-9.])", text or "")
    if not m:
        return None
    f, bw, sf, cr = float(m.group(1)), float(m.group(2)), int(m.group(3)), int(m.group(4))
    return abs(f - PRIVATE[0]) < 0.01 and abs(bw - PRIVATE[1]) < 0.01 and sf == PRIVATE[2] and cr == PRIVATE[3]


def last_line(out):
    return out.strip().splitlines()[-1] if out.strip() else ""


def partitions(data):
    """{name: (offset, size, type, subtype)} from a partition table read at 0x8000."""
    found = {}
    for i in range(0, len(data) - 31, 32):
        e = data[i:i + 32]
        if e[:2] != b"\xaa\x50":
            break
        off, size = struct.unpack("<II", e[4:12])
        found[e[12:28].rstrip(b"\0").decode(errors="replace")] = (off, size, e[2], e[3])
    return found


def layout_problem(table, image_size, image_first_byte):
    """None if the image may go to app0 and otadata may be erased; else why not."""
    if image_first_byte != 0xE9:
        return "the image is not an ESP32 app image (first byte %s)" % hex(image_first_byte if image_first_byte is not None else 0)
    app0, ota, nvs = table.get("app0"), table.get("otadata"), table.get("nvs")
    if not app0 or app0[0] != APP0:
        return "app0 is at %s, not 0x10000" % (hex(app0[0]) if app0 else "nowhere")
    if app0[2:] != (0x00, 0x10):
        return "app0 is not the first OTA app slot (type %s, subtype %s)" % (hex(app0[2]), hex(app0[3]))
    # with otadata erased the bootloader starts a factory app if there is one, not app0
    factory = [n for n, e in table.items() if e[2:] == (0x00, 0x00)]
    if factory:
        return "a factory app partition (%s) would boot instead of app0" % factory[0]
    if image_size > app0[1]:
        return "the image (%d bytes) does not fit app0 (%d bytes)" % (image_size, app0[1])
    if not ota or ota[:2] != OTADATA or ota[2:] != (0x01, 0x00):
        return "otadata is %s, not 0x2000 bytes at 0xe000" % (("%s+%s" % (hex(ota[0]), hex(ota[1]))) if ota else "missing")
    if not nvs or nvs[0] + nvs[1] > NVS_END_MAX:
        return "nvs %s overlaps the otadata erase" % (("ends at %s" % hex(nvs[0] + nvs[1])) if nvs else "is missing")
    return None


def watch(cli, set_cmd, sleep=time.sleep, clock=time.time):
    """Read the radio after boot; set it back if it is not private, or if it cannot be read. Returns (exit status, message)."""
    t0, last = clock(), ""
    sleep(3)
    while clock() - t0 < WATCH_S:
        rc, out = run(cli + ["get radio"], timeout=8)
        last = last_line(out)
        ok = radio_ok(last)
        if ok is True:
            return 0, "radio private"
        if ok is False:
            break
        sleep(1)
    what = ("booted on another radio (%s)" % last) if radio_ok(last) is False else \
        ("radio unread for %d s after boot (%s)" % (WATCH_S, last))
    run(cli + [set_cmd], timeout=15)
    run(cli + ["reboot"], timeout=15)
    t1 = clock()
    while clock() - t1 < SETBACK_S:
        sleep(2)
        if radio_ok(last_line(run(cli + ["get radio"], timeout=8)[1])) is True:
            return 2, "SLIP: %s; set to private and rebooted, confirmed private after it. Report it." % what
    return 2, "SLIP: %s; setting it to private did not read back. Check the board NOW." % what


def main(argv=None, sleep=time.sleep, clock=time.time):
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--mac", required=True)
    ap.add_argument("--mode", choices=["frames", "text"], required=True)
    ap.add_argument("--esptool", default="esptool")
    ap.add_argument("--python", default=sys.executable)
    ap.add_argument("image")
    a = ap.parse_args(argv)
    serial_cli = [a.python, os.path.join(HERE, "serial_cli.py"), "--port", a.port]
    cli = serial_cli + ["--timeout", "8", "--idle", "1.5", a.mode]
    set_cmd = "set radio %g,%g,%d,%d" % PRIVATE

    rc, out = run([a.esptool, "--port", a.port, "read-mac"])
    macs = set(m.lower() for m in re.findall(r"MAC:\s+([0-9a-fA-F:]{17})", out))
    if macs != {a.mac.lower()}:
        print("REFUSED: MAC %s, expected %s" % (sorted(macs) or "unread", a.mac.lower())); return 1

    # serial_cli exits non-zero when a command gets no reply: both must answer
    rc, out = run(cli + [set_cmd, "get radio"])
    if rc or "(no reply)" in out or radio_ok(last_line(out)) is not True:
        print("REFUSED: the private radio was not saved and read back:\n" + out[-400:]); return 1

    with open(a.image, "rb") as fh:
        head = fh.read(1)
    with tempfile.TemporaryDirectory() as d:
        pt = os.path.join(d, "pt.bin")
        rc, out = run([a.esptool, "--port", a.port, "read-flash", "0x8000", "0xc00", pt])
        if rc or not os.path.exists(pt):
            print("REFUSED: could not read the partition table:\n" + out[-400:]); return 1
        with open(pt, "rb") as fh:
            problem = layout_problem(partitions(fh.read()), os.path.getsize(a.image), head[0] if head else None)
    if problem:
        print("REFUSED: " + problem); return 1

    # From here the board may boot the new image: the radio is checked whatever happens, even on an interrupt.
    failed, stop = None, None
    try:
        rc, out = run([a.esptool, "--port", a.port, "write-flash", "0x10000", a.image], timeout=600)
        if rc or "Hash of data verified" not in out:
            failed = "write:\n" + out[-400:]
        else:
            rc, out = run([a.esptool, "--port", a.port, "erase-region", "0x%x" % OTADATA[0], "0x%x" % OTADATA[1]])
            if rc:
                failed = "otadata erase:\n" + out[-400:]
        rc, out = run(serial_cli + ["reset"], timeout=30)
        if rc and not failed:
            failed = "reset:\n" + out[-400:]
    except BaseException as e:  # noqa: BLE001 - an interrupt too: the radio check below must still run, then it is re-raised
        failed, stop = "interrupted: %r" % (e,), e
    status, msg = watch(cli, set_cmd, sleep=sleep, clock=clock)
    if failed:
        print("FAILED: %s\nradio after it: %s" % (failed, msg))
        if isinstance(stop, (KeyboardInterrupt, SystemExit)):
            raise stop
        return 2
    if status == 0:
        print("OK: %s; %s" % (last_line(run(cli + ["ver"])[1]) or "version unread", msg)); return 0
    print(msg); return 2

if __name__ == "__main__":
    sys.exit(main())
