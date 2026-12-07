"""bin/mecon_loader.py: joins the nRF52 apply loader and a main image into one image from 0x27000, and the loader layout's
addresses as the header, the linker scripts and the join step each name them."""
import importlib.util
import os
import re
import struct

import pytest

HERE = os.path.dirname(__file__)
ROOT = os.path.join(HERE, "..", "..")
spec = importlib.util.spec_from_file_location("mecon_loader", os.path.join(ROOT, "bin", "mecon_loader.py"))
ml = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ml)
mi = ml.mi


def loader(size=6448, sp=0x20040000, reset=0x283E1):
    img = bytearray((i * 13 + 5) & 0xFF for i in range(size))
    struct.pack_into("<II", img, 0, sp, reset)
    return bytes(img)


def main_image(size=20000):
    img = bytearray((i * 31 + 7) & 0xFF for i in range(size))
    struct.pack_into("<II", img, 0, 0x20040000, 0x2A001)
    struct.pack_into("<II", img, 0x200, mi.IMG_MAGIC, 0xFFFFFFFF)
    return mi.describe(bytes(img), 0xEA000 - 0x29000)


def test_join_puts_the_loader_the_gap_and_main_where_the_layout_says():
    lo, mn = loader(), main_image()
    base, out = ml.join(0x27000, lo, 0x29000, mn)
    assert base == 0x27000
    assert out[:len(lo)] == lo
    assert out[len(lo):0x2000] == b"\xFF" * (0x2000 - len(lo)), "the gap is erased flash"
    assert out[0x2000:] == mn, "main whole, at 0x29000"
    assert len(out) == 0x2000 + len(mn)


def test_join_hex_round_trip():
    lo, mn = loader(), main_image()
    text, lsize, size = ml.join_hex(mi.write_hex(0x27000, lo, []), mi.write_hex(0x29000, mn, []))
    base, out, _ = mi.read_hex(text)
    assert (base, lsize, size) == (0x27000, len(lo), 0x2000 + len(mn))
    assert out == ml.join(0x27000, lo, 0x29000, mn)[1]


def test_a_loader_that_fills_its_room_exactly_joins():
    lo = loader(0x2000)
    assert ml.join(0x27000, lo, 0x29000, main_image())[1][:0x2000] == lo


@pytest.mark.parametrize("size", [0x2001, 0x2004, 0x3000])
def test_a_loader_over_its_room_fails(size):
    with pytest.raises(mi.ImageError, match="over its"):
        ml.join(0x27000, loader(size), 0x29000, main_image())


def test_a_loader_linked_elsewhere_fails():
    with pytest.raises(mi.ImageError, match="loader starts"):
        ml.join(0x26000, loader(), 0x29000, main_image())


@pytest.mark.parametrize("sp", [0x20040002, 0x2003A000, 0x20006000, 0x20040004, 0xFFFFFFFF])
def test_a_loader_stack_outside_its_ram_window_fails(sp):
    with pytest.raises(mi.ImageError, match="stack pointer"):
        ml.join(0x27000, loader(sp=sp), 0x29000, main_image())


@pytest.mark.parametrize("reset", [0x283E0, 0x26001, 0x29001, 0x27000 + 6448 + 1, 0xFFFFFFFF])
def test_a_loader_reset_handler_outside_it_fails(reset):
    with pytest.raises(mi.ImageError, match="reset handler"):
        ml.join(0x27000, loader(reset=reset), 0x29000, main_image())


def test_a_main_linked_for_the_old_layout_fails():
    with pytest.raises(mi.ImageError, match="above the loader"):
        ml.join(0x27000, loader(), 0x27000, main_image())


def test_a_main_that_is_not_self_described_fails():
    img = bytearray(main_image())
    struct.pack_into("<I", img, 0x204, 0xFFFFFFFF)
    with pytest.raises(mi.ImageError, match="not self-described"):
        ml.join(0x27000, loader(), 0x29000, bytes(img))


@pytest.mark.parametrize("at", [0, 0x300, 19999])
def test_a_main_with_any_byte_changed_fails(at):
    img = bytearray(main_image())
    img[at] ^= 0x01
    with pytest.raises(mi.ImageError, match="trailer does not check"):
        ml.join(0x27000, loader(), 0x29000, bytes(img))


def test_a_main_with_bytes_after_its_trailer_fails():
    with pytest.raises(mi.ImageError, match="last 48 bytes"):
        ml.join(0x27000, loader(), 0x29000, main_image() + b"\x00" * 4)


def test_a_main_over_the_record_page_fails():
    room = 0xEA000 - 0x29000
    fits = main_image(room - 48)
    assert ml.join(0x27000, loader(), 0x29000, fits)[1][0x2000:] == fits
    img = bytearray((i * 31 + 7) & 0xFF for i in range(room - 44))
    struct.pack_into("<II", img, 0x200, mi.IMG_MAGIC, 0xFFFFFFFF)
    over = mi.describe(bytes(img), 0x200000)   # described for a larger region: 4 bytes over the record page
    with pytest.raises(mi.ImageError, match="record page"):
        ml.join(0x27000, loader(), 0x29000, over)


# --- One layout, named in four places ---

def _read(*p):
    with open(os.path.join(ROOT, *p)) as f:
        return f.read()


def _header_const(name):
    m = re.search(r"const uint32_t " + name + r" = (0x[0-9A-Fa-f]+);", _read("src", "helpers", "updates", "UpdLoaderBoot.h"))
    return int(m.group(1), 16)


def _region(ld, name):
    text = re.sub(r"/\*.*?\*/", "", _read("boards", ld), flags=re.S)
    m = re.search(name + r"\s*\([^)]*\)\s*:\s*ORIGIN\s*=\s*(0x[0-9A-Fa-f]+)\s*,\s*LENGTH\s*=\s*(0x[0-9A-Fa-f]+)(?:\s*-\s*(0x[0-9A-Fa-f]+))?", text)
    origin, length = int(m.group(1), 16), int(m.group(2), 16)
    if m.group(3):
        length -= int(m.group(3), 16)
    return origin, origin + length


def test_the_header_the_linker_scripts_and_the_join_step_agree():
    assert _header_const("LOADER_START") == ml.LOADER_START == 0x27000
    assert _header_const("LOADER_MAX") == ml.LOADER_MAX == 0x2000
    assert _header_const("RECORD_PAGE") == ml.RECORD_PAGE == 0xEA000
    assert ml.MAIN_START == 0x29000
    assert _region("apply_loader_s140_v7.ld", "FLASH") == (ml.LOADER_START, ml.MAIN_START)
    assert _region("apply_loader_s140_v7.ld", "RAM") == ml.LOADER_RAM
    assert _region("nrf52840_s140_v7_floor_eb_loader.ld", "FLASH") == (ml.MAIN_START, ml.RECORD_PAGE)


def test_the_loader_layout_env_names_the_loader_env_and_the_join_step():
    ini = _read("variants", "wio-tracker-l1", "platformio.ini")
    sect = ini.split("[env:WioTrackerL1_repeater_loader]", 1)[1].split("\n[", 1)[0]
    assert "boards/nrf52840_s140_v7_floor_eb_loader.ld" in sect
    assert "post:bin/mecon_loader.py" in sect
    assert re.search(r"custom_loader_env\s*=\s*WioTrackerL1_loader", sect)
    assert "[env:WioTrackerL1_loader]" in ini
