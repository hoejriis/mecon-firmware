"""tools/mecon_loader_image.py: the nRF52 apply loader and main joined into one image for a USB install."""
import importlib.util
import os
import struct

import pytest

HERE = os.path.dirname(__file__)
spec = importlib.util.spec_from_file_location("mecon_loader_image", os.path.join(HERE, "..", "mecon_loader_image.py"))
li = importlib.util.module_from_spec(spec)
spec.loader.exec_module(li)
mi = li.mi

MAIN_LD = "MEMORY\n{\n  FLASH (rx)     : ORIGIN = 0x2C000, LENGTH = 0xEA000 - 0x2C000\n}\n"


def loader_hex(size=0x3000, base=li.LOADER_BASE):
    return mi.write_hex(base, bytes((i * 7 + 1) & 0xFF for i in range(size)), [])


def main_image(size=0x2000):
    img = bytearray((i * 31 + 7) & 0xFF for i in range(size))
    struct.pack_into("<II", img, mi.IMG_DESC_OFF, mi.IMG_MAGIC, mi.LENGTH_UNSET)
    return bytes(img)


def main_hex(size=0x2000, base=li.MAIN_BASE):
    text, _, _ = mi.describe_hex(mi.write_hex(base, main_image(size), []), MAIN_LD.replace("0x2C000", "0x%X" % base))
    return text


def test_join_places_both_and_fills_the_gap():
    text, (ln, mn) = li.join(loader_hex(), main_hex())
    base, img, _ = mi.read_hex(text)
    assert base == li.LOADER_BASE and ln == 0x3000
    assert img[:ln] == mi.read_hex(loader_hex())[1]
    assert img[ln:li.MAIN_BASE - li.LOADER_BASE] == b"\xFF" * (li.MAIN_BASE - li.LOADER_BASE - ln)
    main = img[li.MAIN_BASE - li.LOADER_BASE:]
    assert len(main) == mn and li.self_described(main)


def test_a_loader_that_fills_its_space_joins():
    text, (ln, _) = li.join(loader_hex(li.MAIN_BASE - li.LOADER_BASE), main_hex())
    assert ln == li.MAIN_BASE - li.LOADER_BASE
    assert mi.read_hex(text)[0] == li.LOADER_BASE


def test_a_loader_one_byte_too_long_is_refused():
    with pytest.raises(li.JoinError, match="past 0x2c000"):
        li.join(loader_hex(li.MAIN_BASE - li.LOADER_BASE + 1), main_hex())


def test_a_loader_elsewhere_is_refused():
    with pytest.raises(li.JoinError, match="loader starts"):
        li.join(loader_hex(base=0x26000), main_hex())


def test_main_linked_at_the_application_base_is_refused():
    with pytest.raises(li.JoinError, match="main starts"):
        li.join(loader_hex(), main_hex(base=0x27000))


def test_main_into_the_record_page_is_refused():
    size = li.RECORD_PAGE - li.MAIN_BASE + 4
    img = bytearray(main_image(size))
    struct.pack_into("<I", img, mi.IMG_DESC_OFF + 4, size)
    with pytest.raises(li.JoinError, match="record page"):
        li.join(loader_hex(), mi.write_hex(li.MAIN_BASE, bytes(img), []))


def test_main_ending_at_the_record_page_joins():
    # the largest main: its image and trailer end exactly at the record page
    size = li.RECORD_PAGE - li.MAIN_BASE - mi.IMG_TRAILER_LEN
    text, (_, mn) = li.join(loader_hex(), main_hex(size))
    assert li.MAIN_BASE + mn == li.RECORD_PAGE


def test_main_without_its_trailer_is_refused():
    with pytest.raises(li.JoinError, match="self-described"):
        li.join(loader_hex(), mi.write_hex(li.MAIN_BASE, main_image(), []))


def test_main_with_a_changed_byte_is_refused():
    base, img, keep = mi.read_hex(main_hex())
    img = bytearray(img)
    img[0x400] ^= 1
    with pytest.raises(li.JoinError, match="self-described"):
        li.join(loader_hex(), mi.write_hex(base, bytes(img), keep))


def test_cli_writes_nothing_on_a_refusal(tmp_path):
    lp, mp, out = tmp_path / "l.hex", tmp_path / "m.hex", tmp_path / "out.hex"
    lp.write_text(loader_hex())
    mp.write_text(mi.write_hex(li.MAIN_BASE, main_image(), []))
    assert li.main(["x", "join", str(lp), str(mp), str(out)]) == 1
    assert not out.exists()
    mp.write_text(main_hex())
    assert li.main(["x", "join", str(lp), str(mp), str(out)]) == 0
    assert li.self_described(mi.read_hex(out.read_text())[1][li.MAIN_BASE - li.LOADER_BASE:])


def test_the_layout_agrees_with_the_loader_and_the_linker_scripts():
    root = os.path.join(HERE, "..", "..")
    layout = open(os.path.join(root, "src", "loader", "nrf52", "LdrLayout.h")).read()

    def const(name):
        import re
        return int(re.search(r"const uint32_t %s = (0x[0-9A-Fa-f]+);" % name, layout).group(1), 16)

    assert const("LOADER_BASE") == li.LOADER_BASE
    assert const("LOADER_BASE") + const("LOADER_SIZE") == li.MAIN_BASE
    assert const("RECORD_PAGE") == li.RECORD_PAGE
    loader_ld = open(os.path.join(root, "boards", "loader_nrf52840_s140_v7.ld")).read()
    main_ld = open(os.path.join(root, "boards", "nrf52840_s140_v7_loader_main.ld")).read()
    assert mi.flash_region(loader_ld) == (li.LOADER_BASE, li.MAIN_BASE)
    assert mi.flash_region(main_ld) == (li.MAIN_BASE, li.RECORD_PAGE)


def _has_nrfutil():
    try:
        li.nrfutil()
        return True
    except li.JoinError:
        return False


@pytest.mark.skipif(not _has_nrfutil(), reason="needs PlatformIO's adafruit-nrfutil (any nRF52 build installs it)")
def test_package_makes_the_joined_zip_uf2_and_main_alone(tmp_path):
    import importlib.util as iu
    import zipfile
    rs_spec = iu.spec_from_file_location("mecon_release_set", os.path.join(HERE, "..", "mecon_release_set.py"))
    rs = iu.module_from_spec(rs_spec)
    rs_spec.loader.exec_module(rs)
    lh, mh = loader_hex(), main_hex()
    out = li.package(lh, mh, str(tmp_path / "v"))
    joined = mi.read_hex(li.join(lh, mh)[0])[1]
    with zipfile.ZipFile(out[".zip"]) as z:
        assert z.read("firmware.bin") == joined, "the package installs the loader and main joined, from 0x27000"
    zip_bytes = open(out[".zip"], "rb").read()
    assert rs.uf2_checked(open(out[".uf2"], "rb").read(), zip_bytes, "v.uf2") == li.LOADER_BASE
    stage = open(out[".stage.bin"], "rb").read()
    assert stage == mi.read_hex(mh)[1] and li.self_described(stage)
    rs.stage_in_zip(stage, zip_bytes, "v")   # what the release index checks


def test_package_writes_nothing_on_a_refusal(tmp_path):
    with pytest.raises(li.JoinError):
        li.package(loader_hex(), main_hex(base=li.LOADER_BASE), str(tmp_path / "v"))
    assert not list(tmp_path.iterdir())
