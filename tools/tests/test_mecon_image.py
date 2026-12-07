"""bin/mecon_image.py: the post-build step that makes an nRF52 release image describe itself (UpdLoader.h, selfDescribed())."""
import hashlib
import importlib.util
import json
import os
import struct

import pytest

HERE = os.path.dirname(__file__)
spec = importlib.util.spec_from_file_location("mecon_image", os.path.join(HERE, "..", "..", "bin", "mecon_image.py"))
mi = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mi)

FIXTURE = os.path.join(HERE, "..", "..", "test", "fixtures", "self_described_image_v1.json")
LD = "MEMORY\n{\n  FLASH (rx)     : ORIGIN = 0x27000, LENGTH = 0xEB000 - 0x27000\n  RAM (rwx) : ORIGIN = 0x20006000, LENGTH = 0x2000\n}\n"


def raw_image(size):
    img = bytearray((i * 31 + 7) & 0xFF for i in range(size))
    struct.pack_into("<II", img, 0x200, mi.IMG_MAGIC, 0xFFFFFFFF)
    return bytes(img)


def crc32_bitwise(p):   # Dep::markerCrc32 (src/helpers/deployment/DepMarkerPage.h), as written there
    c = 0xFFFFFFFF
    for b in p:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ (0xEDB88320 & (0 - (c & 1)))
    return ~c & 0xFFFFFFFF


def test_crc32_is_the_loaders():
    for p in (b"", b"123456789", bytes(range(40))):
        assert mi.crc32(p) == crc32_bitwise(p)


@pytest.mark.parametrize("size", [0x2A0, 0x2A1, 0x2A2, 0x2A3, 5001])
def test_round_trip_a_loader_reads_what_was_written(size):
    out = mi.describe(raw_image(size), 0x200000)
    length = (size + 3) & ~3
    assert len(out) == length + 48
    assert struct.unpack_from("<II", out, 0x200) == (mi.IMG_MAGIC, length)
    t = out[length:]
    assert t[:32] == hashlib.sha256(out[:length]).digest()
    assert struct.unpack_from("<III", t, 32) == (mi.IMG_END_MAGIC, length, crc32_bitwise(t[:40]))
    assert t[44:] == b"\xFF" * 4
    assert out[size:length] == b"\xFF" * (length - size), "padded with erased bytes"
    assert out[:0x200] == raw_image(size)[:0x200] and out[0x208:size] == raw_image(size)[0x208:], "nothing else changes"


def test_a_missing_magic_fails():
    img = bytearray(raw_image(0x300))
    img[0x200] ^= 1
    with pytest.raises(mi.ImageError, match="no image descriptor"):
        mi.describe(bytes(img), 0x200000)
    with pytest.raises(mi.ImageError, match="too short"):
        mi.describe(b"\xFF" * 0x200, 0x200000)


def test_a_described_image_is_not_described_again():
    with pytest.raises(mi.ImageError, match="already written"):
        mi.describe(mi.describe(raw_image(0x300), 0x200000)[:0x300], 0x200000)


def test_the_region_end_is_enforced_for_the_image_and_its_trailer():
    flash = 0xEB000 - 0x27000
    mi.describe(raw_image(flash - 48), flash)                     # fits exactly
    with pytest.raises(mi.ImageError, match="pass the end of flash"):
        mi.describe(raw_image(flash - 47), flash)                 # pads to flash - 44: the trailer no longer fits
    with pytest.raises(mi.ImageError, match="pass the end of flash"):
        mi.describe(raw_image(flash), flash)


def test_the_flash_region_is_read_from_the_linker_script():
    assert mi.flash_region(LD) == (0x27000, 0xEB000)
    assert mi.flash_region("FLASH (rx) : ORIGIN = 0x26000, LENGTH = 0xED000") == (0x26000, 0x113000)
    with pytest.raises(mi.ImageError):
        mi.flash_region("MEMORY { RAM (rwx) : ORIGIN = 0, LENGTH = 1 }")
    boards = os.path.join(HERE, "..", "..", "boards")
    ends = {}
    for name in sorted(os.listdir(boards)):
        if name.startswith("nrf52840_s140_") and name.endswith(".ld"):
            text = open(os.path.join(boards, name), newline="").read()
            ends[name] = mi.flash_region(text)
            assert "ASSERT(mecon_img_desc == ORIGIN(FLASH) + 0x200" in text, name + " does not place the descriptor"
    assert ends["nrf52840_s140_v7_floor_eb.ld"][1] == 0xEB000
    assert ends["nrf52840_s140_v7_extrafs_marker.ld"][1] == 0xD2000
    assert ends["nrf52840_s140_v7_floor_eb_loader.ld"] == (0x29000, 0xEA000), "above the loader, below its record page"


def hex_of(base, image, keep=()):
    return mi.write_hex(base, image, list(keep))


def test_hex_round_trip_and_the_whole_pipeline():
    base = 0x27000
    img = raw_image(0x1203)
    start = bytes([4, 0, 0, 5, 0x00, 0x02, 0x70, 0x00])   # a start-address record, as objcopy writes
    text = hex_of(base, img, [":" + (start + bytes([(-sum(start)) & 0xFF])).hex().upper()])
    assert mi.read_hex(text)[:2] == (base, img)
    out, b, size = mi.describe_hex(text, LD)
    assert b == base and size == len(mi.describe(img, 0xC4000))
    got_base, got, keep = mi.read_hex(out)
    assert got_base == base and got == mi.describe(img, 0xC4000)
    assert len(keep) == 1 and keep[0].startswith(":0400000500"), "the start address record stays"
    assert out.rstrip().endswith(":00000001FF")


def test_a_hex_image_crossing_a_64k_boundary_survives():
    base = 0x27000
    img = raw_image(0x20000)
    assert mi.read_hex(hex_of(base, img))[:2] == (base, img)


def test_a_hex_that_does_not_start_at_the_flash_origin_is_refused():
    with pytest.raises(mi.ImageError, match="FLASH origin"):
        mi.describe_hex(hex_of(0x26000, raw_image(0x300)), LD)


def test_a_corrupt_hex_is_refused():
    text = hex_of(0x27000, raw_image(0x300)).replace(":10", ":11", 1)
    with pytest.raises(mi.ImageError):
        mi.read_hex(text)


def test_the_loader_fixture_is_this_scripts_output():
    """test/test_lora_loader reads this fixture and checks that selfDescribed() accepts it and rejects any byte changed."""
    fx = json.load(open(FIXTURE))
    assert mi.describe(bytes.fromhex(fx["input_hex"]), 0x2000).hex() == fx["image_hex"]
    assert len(fx["image_hex"]) // 2 == fx["length"] + 48


def test_a_segment_addressed_hex_reads_as_the_same_image():
    # objcopy writes extended segment address records (type 02) for some images
    def rec(addr, t, data):
        raw = bytes([len(data), addr >> 8, addr & 0xFF, t]) + data
        return ":" + (raw + bytes([(-sum(raw)) & 0xFF])).hex().upper()
    img = bytes(range(32))
    text = "\n".join([rec(0, 2, b"\x20\x00"), rec(0x7000, 0, img[:16]), rec(0x7010, 0, img[16:]), ":00000001FF"])
    assert mi.read_hex(text)[:2] == (0x27000, img)
