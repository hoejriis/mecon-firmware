#!/usr/bin/env python3
"""report.now and the duty window on a real standalone Companion over its USB frames (docs/contract/OPERATIONS.md, report.now;
docs/TELEMETRY.md, report_now_expired).

    python3 tools/mecon_reportnow_hw.py /dev/ttyUSB0

Opening the port resets an ESP32, and a boot starts with the hour's duty window full. So:
- a report.now at once is held for airtime: `duty_held` true with `wait_s`, no sequence number, and standing.list shows it held;
- a second report.now while one is held is refused `busy`/`held`;
- within the 600 s bound the held report goes: no longer held, nothing expired;
- after the 30 s gap, the next report.now is sent with its sequence number or, as the first used the band's room, held again,
  and it goes within the bound too.

The reports are datagrams to a made-up key (nobody on the mesh holds it), sent on a private 1 % test band: the board's radio is
set to 868.3 MHz, 125 kHz, SF10 for the check and put back after it, with a reboot each way (the reboot also starts the full
window). The board must start with no Deployment record (an enrolled board takes report.now only signed).
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "bench"))
import mecon_iface        # noqa: E402
import radio_guard        # noqa: E402  (tools/bench/radio_guard.py: never on a public preset)
from mecon_iface_hw import serial_transport   # noqa: E402

TO = "ab" * 32
TEST_RADIO = radio_guard.TEST_RADIO   # a private 1 % band (36 s an hour): a boot's full window holds a SF10 report for minutes
results = []


def check(name, ok, detail=""):
    results.append(ok)
    print("%s %s %s" % ("PASS" if ok else "FAIL", name, detail if not ok else ""), flush=True)


def connect(port):
    send, read, close = serial_transport(port)
    end = time.time() + 90
    while time.time() < end:
        send(bytes([1, 3]) + bytes(6) + b"hwtest")
        f = read(2.0)
        while f is not None and f[:1] != b"\x05":
            f = read(0.5)
        if f is not None:
            return mecon_iface.IfaceClient(send, read), close
    sys.exit("the board never answered CMD_APP_START")


def main():
    port = sys.argv[1]
    i, close = connect(port)
    if "deployment" in i.request("status.get")["result"]:
        close()
        sys.exit("the board holds a Deployment record: report.now would need a signature")
    radio = i.request("config.get", {"keys": ["radio"]}).get("result", {}).get("values", {}).get("radio", "")
    print("radio (freq,bw,sf,cr) before: %s" % radio, flush=True)
    if not radio:
        close()
        sys.exit("could not read the radio setting, so it could not be put back: nothing sent")
    i, close = set_radio_and_reboot(i, close, port, TEST_RADIO)
    t0 = time.time()
    now = i.request("config.get", {"keys": ["radio"]}).get("result", {}).get("values", {}).get("radio", "")
    try:
        if not radio_guard.same_radio(now, TEST_RADIO):
            raise radio_guard.RadioGuardError("the test radio did not take (%s)" % now)
        radio_guard.require_private(now)   # the board's own read-back, in whole kHz, before anything is sent
    except radio_guard.RadioGuardError as e:
        i, close = set_radio_and_reboot(i, close, port, radio)
        close()
        sys.exit("%s: put back, nothing sent" % e)
    try:
        run_checks(i, t0)
    finally:
        i, close = set_radio_and_reboot(i, close, port, radio)
        back = i.request("config.get", {"keys": ["radio"]}).get("result", {}).get("values", {}).get("radio", "")
        check("the radio is put back", back == radio, back)
        close()
    print("%d of %d passed" % (sum(results), len(results)))
    return 0 if all(results) else 1


def set_radio_and_reboot(i, close, port, value):
    r = i.request("config.apply", {"set": {"radio": value}})
    if r.get("status") != "ok":
        print("config.apply radio %s: %s" % (value, r), flush=True)
    i.request("device.reboot")
    close()
    time.sleep(3)
    return connect(port)


def run_checks(i, t0):
    r = i.request("report.now", {"fields": ["health"], "to": TO})
    res = r.get("result", {})
    print("first report.now %.1f s after the reboot: %s" % (time.time() - t0, r), flush=True)
    check("report.now right after a boot is held, not a plain OK",
          r.get("status") == "ok" and res.get("duty_held") is True and "seq" not in res, r)
    wait_s = res.get("wait_s", 0)
    check("it says how long: 1 to 600 s", 1 <= wait_s <= 600, res)
    listed = i.request("standing.list").get("result", {})
    check("standing.list shows it held, none expired",
          listed.get("report_now_held") is True and listed.get("report_now_expired") == 0, listed)
    r2 = i.request("report.now", {"fields": ["health"], "to": TO})
    check("a second one while held is refused busy", r2.get("status") == "busy", r2)

    held_from = time.time()
    while time.time() - held_from < 640:
        listed = i.request("standing.list").get("result", {})
        if not listed.get("report_now_held"):
            break
        time.sleep(5)
    went = time.time() - held_from
    print("held for %.0f s (estimate %d s)" % (went, wait_s), flush=True)
    check("it went within the bound: not held, none expired",
          listed.get("report_now_held") is False and listed.get("report_now_expired") == 0, listed)

    # On a 1 % band the report that went used the window's room, so the next one is held again: it must say so (never a
    # plain OK with its report stuck in the radio queue), and go within the bound too.
    time.sleep(31)   # report.now's gap
    r3 = i.request("report.now", {"fields": ["health"], "to": TO})
    res3 = r3.get("result", {})
    print("the next report.now: %s" % r3, flush=True)
    check("the next report.now is answered by the window: sent with its seq, or held with a wait",
          r3.get("status") == "ok" and ((res3.get("duty_held") is False and res3.get("seq", 0) >= 1)
                                        or (res3.get("duty_held") is True and "seq" not in res3
                                            and 1 <= res3.get("wait_s", 0) <= 600)), r3)
    held_from = time.time()
    while time.time() - held_from < 640:
        listed = i.request("standing.list").get("result", {})
        if not listed.get("report_now_held"):
            break
        time.sleep(5)
    print("the next one was held for %.0f s" % (time.time() - held_from), flush=True)
    check("it went too: not held, none expired",
          listed.get("report_now_held") is False and listed.get("report_now_expired") == 0, listed)

if __name__ == "__main__":
    sys.exit(main())
