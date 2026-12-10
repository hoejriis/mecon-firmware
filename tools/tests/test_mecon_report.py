"""tools/mecon_report.py decodes the connectivity field (bit 16) as the firmware encodes it (Issue #790)."""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import mecon_report  # noqa: E402


def report(fields, body):
    return bytes([0x1E, 1, fields]) + struct.pack("<III", 1, 2, 3) + body + b"\x00" * 64


def test_connectivity_codes_are_named_as_the_stream_names_them():
    out, _, _ = mecon_report.decode(report(16, bytes([2, 4, 0x34])))
    assert out["connectivity"] == {"mode": "wifi", "wifi": "connected", "mqtt": "connected", "ble_connected": True}


def test_a_part_with_no_source_reads_none():
    out, _, _ = mecon_report.decode(report(16, bytes([0, 0xFF, 0x0F])))
    assert out["connectivity"] == {"mode": "none", "wifi": None, "mqtt": None, "ble_connected": None}


def test_connectivity_follows_the_counters():
    out, signed, _ = mecon_report.decode(report(8 | 16, b"\x00" * 16 + bytes([1, 0, 0x20])))
    assert out["connectivity"]["mode"] == "ble" and out["connectivity"]["ble_connected"] is False
    assert len(signed) == len(mecon_report.DOMAIN) + 15 + 16 + 3
