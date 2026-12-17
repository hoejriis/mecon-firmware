import os
import struct
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "bench"))
import flash_app_private_radio as f  # noqa: E402

PRIV = "get radio => > 868.2999877,125,10,5"
PUB = "get radio => > 869.6179809,62.5,8,5"


def test_the_private_setting_reads_as_private_whatever_the_float_rounding():
    assert f.radio_ok(PRIV) is True
    assert f.radio_ok("get radio =>   -> > 868.3,125.0,10,5") is True
    assert f.radio_ok("> 868.305,125,10,5") is True          # inside the 0.01 tolerance


def test_the_public_preset_and_any_other_setting_are_not_private():
    # 869.618 is stored as 869.6179809: a text match on "869.618" would miss it, a number compare does not
    assert f.radio_ok(PUB) is False
    assert f.radio_ok("> 869.6179809,125,10,5") is False    # the public frequency alone
    assert f.radio_ok("> 868.2999877,62.5,10,5") is False   # right frequency, wrong bandwidth
    assert f.radio_ok("> 868.2999877,125,8,5") is False
    assert f.radio_ok("> 868.2999877,125,10,8") is False
    assert f.radio_ok("> 868.2999877,125,10,50") is False   # a longer coding rate is not 5
    assert f.radio_ok("> 868.32,125,10,5") is False         # just outside the tolerance
    assert f.radio_ok("> 1868.3,125,10,5") is False         # 868.3 inside a longer number is not 868.3


def test_no_reading_is_neither_private_nor_public():
    assert f.radio_ok("get radio => (no reply)") is None
    assert f.radio_ok("") is None
    assert f.radio_ok("v1.19.0-mecon.0.4.18") is None


def entry(name, off, size, typ=0, sub=0):
    return b"\xaa\x50" + bytes([typ, sub]) + struct.pack("<II", off, size) + name.encode().ljust(16, b"\0") + b"\0" * 4


TABLE = entry("nvs", 0x9000, 0x5000, 1, 2) + entry("otadata", 0xE000, 0x2000, 1, 0) + \
    entry("app0", 0x10000, 0x300000, 0, 0x10) + entry("app1", 0x310000, 0x300000, 0, 0x11) + b"\xeb\xeb" + b"\xff" * 30


def test_the_usual_layout_takes_an_image_that_fits():
    t = f.partitions(TABLE)
    assert t["app0"] == (0x10000, 0x300000, 0, 0x10) and t["otadata"] == (0xE000, 0x2000, 1, 0)
    assert f.layout_problem(t, 1_900_000, 0xE9) is None


@pytest.mark.parametrize("table,size,first,why", [
    (TABLE, 1_900_000, 0x00, "not an ESP32 app image"),
    (TABLE, 0x300001, 0xE9, "does not fit app0"),
    (TABLE.replace(struct.pack("<II", 0x10000, 0x300000), struct.pack("<II", 0x20000, 0x300000)), 1000, 0xE9, "app0 is at 0x20000"),
    (TABLE.replace(struct.pack("<II", 0xE000, 0x2000), struct.pack("<II", 0xD000, 0x2000)), 1000, 0xE9, "otadata is"),
    (TABLE.replace(struct.pack("<II", 0x9000, 0x5000), struct.pack("<II", 0x9000, 0x6000)), 1000, 0xE9, "overlaps"),
    (TABLE.replace(b"\xaa\x50\x00\x10" + struct.pack("<II", 0x10000, 0x300000), b"\xaa\x50\x00\x11" + struct.pack("<II", 0x10000, 0x300000)),
     1000, 0xE9, "not the first OTA app slot"),
    (entry("factory", 0x310000, 0x100000, 0, 0) + TABLE, 1000, 0xE9, "factory app partition"),
])
def test_a_layout_the_erase_or_write_would_damage_is_refused(table, size, first, why):
    assert why in f.layout_problem(f.partitions(table), size, first)


class Bench:
    """A fake bench: answers each command from a script of replies, records every command."""

    def __init__(self, tmp_path, mac="aa:bb:cc:dd:ee:ff", pre=PRIV, boots=(PRIV,), write_rc=0, after=(PRIV,), table=TABLE,
                 read_rc=0, hash_ok=True, erase_rc=0, reset_rc=0, write_raises=None):
        self.cmds, self.boots, self.after, self.tmp = [], list(boots), list(after), tmp_path
        self.mac, self.pre, self.write_rc, self.set_back = mac, pre, write_rc, False
        self.table, self.read_rc, self.hash_ok, self.erase_rc, self.reset_rc = table, read_rc, hash_ok, erase_rc, reset_rc
        self.write_raises = write_raises

    def __call__(self, cmd, timeout=180):
        self.cmds.append(cmd)
        if "read-mac" in cmd:
            return 0, "MAC:                %s\n" % self.mac
        if "read-flash" in cmd:
            if self.read_rc:
                return self.read_rc, "A fatal error occurred"
            open(cmd[-1], "wb").write(self.table)
            return 0, ""
        if "write-flash" in cmd:
            if self.write_raises:
                raise self.write_raises
            return self.write_rc, "Hash of data verified." if self.hash_ok and not self.write_rc else "written"
        if "erase-region" in cmd:
            return self.erase_rc, "erased"
        if "reset" in cmd:
            return self.reset_rc, "reset"
        if "reboot" in cmd or "ver" in cmd:
            return 0, "ok"
        if cmd[-2:] == ["set radio 868.3,125,10,5", "get radio"]:
            return 0, "set radio => OK\n" + self.pre
        if cmd[-1] == "set radio 868.3,125,10,5":
            self.set_back = True
            return 0, "OK"
        if cmd[-1] == "get radio":
            src = self.after if self.set_back else self.boots
            return 0, (src.pop(0) if len(src) > 1 else src[0])
        raise AssertionError(cmd)

    def wrote(self):
        return any("write-flash" in c for c in self.cmds)

    def watched(self):
        return any(c[-1] == "get radio" for c in self.cmds[self.cmds.index(next(c for c in self.cmds if "write-flash" in c)):])


def go(tmp_path, monkeypatch, bench):
    img = tmp_path / "app.bin"
    img.write_bytes(b"\xe9" + b"\0" * 1000)
    monkeypatch.setattr(f, "run", bench)
    t = [0.0]

    def sleep(s):
        t[0] += s
    return f.main(["--port", "/dev/x", "--mac", "AA:BB:CC:DD:EE:FF", "--mode", "text", str(img)],
                  sleep=sleep, clock=lambda: t[0])


def test_a_clean_run_writes_and_exits_0(tmp_path, monkeypatch):
    b = Bench(tmp_path)
    assert go(tmp_path, monkeypatch, b) == 0 and b.wrote()


def test_another_board_is_never_written(tmp_path, monkeypatch):
    b = Bench(tmp_path, mac="11:22:33:44:55:66")
    assert go(tmp_path, monkeypatch, b) == 1 and not b.wrote()


@pytest.mark.parametrize("pre", [PUB, "get radio => (no reply)", ""])
def test_no_write_unless_the_private_radio_reads_back(tmp_path, monkeypatch, pre):
    b = Bench(tmp_path, pre=pre)
    assert go(tmp_path, monkeypatch, b) == 1 and not b.wrote()


def test_a_public_boot_is_set_back_and_confirmed(tmp_path, monkeypatch, capsys):
    b = Bench(tmp_path, boots=(PUB,), after=(PRIV,))
    assert go(tmp_path, monkeypatch, b) == 2 and b.set_back
    assert "confirmed" in capsys.readouterr().out


def test_a_set_back_that_does_not_hold_says_so(tmp_path, monkeypatch, capsys):
    b = Bench(tmp_path, boots=(PUB,), after=(PUB,))
    assert go(tmp_path, monkeypatch, b) == 2
    assert "did not read back" in capsys.readouterr().out


def test_a_failed_write_still_checks_the_radio(tmp_path, monkeypatch):
    b = Bench(tmp_path, write_rc=2, boots=(PUB,), after=(PRIV,))
    assert go(tmp_path, monkeypatch, b) == 2 and b.set_back


def test_a_timeout_is_a_failure_not_a_crash(monkeypatch):
    assert f.run([sys.executable, "-c", "import time; time.sleep(5)"], timeout=0.2)[0] == 124


@pytest.mark.parametrize("kw", [
    {"table": entry("factory", 0x310000, 0x100000, 0, 0) + TABLE},   # the layout is checked in main, not only in the helper
    {"read_rc": 2},                                                  # an unreadable partition table
])
def test_no_write_when_the_layout_is_unproven(tmp_path, monkeypatch, kw):
    b = Bench(tmp_path, **kw)
    assert go(tmp_path, monkeypatch, b) == 1 and not b.wrote()


@pytest.mark.parametrize("kw", [
    {"hash_ok": False},                          # written, but the hash was not verified
    {"erase_rc": 2},                             # otadata not erased
    {"reset_rc": 1},                             # the reset failed
    {"write_raises": RuntimeError("usb gone")},  # an exception during the write
])
def test_every_failure_after_the_write_starts_exits_2_and_still_checks_the_radio(tmp_path, monkeypatch, kw):
    b = Bench(tmp_path, **kw)
    assert go(tmp_path, monkeypatch, b) == 2 and b.watched()


def test_an_interrupt_during_the_write_still_checks_the_radio_then_stops(tmp_path, monkeypatch):
    b = Bench(tmp_path, write_raises=KeyboardInterrupt())
    with pytest.raises(KeyboardInterrupt):
        go(tmp_path, monkeypatch, b)
    assert b.watched()


def test_a_radio_that_stays_unread_is_set_to_private_anyway(tmp_path, monkeypatch, capsys):
    b = Bench(tmp_path, boots=("get radio => (no reply)",), after=(PRIV,))
    assert go(tmp_path, monkeypatch, b) == 2 and b.set_back
    assert "unread" in capsys.readouterr().out
