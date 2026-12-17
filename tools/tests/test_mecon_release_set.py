"""A release's update set (tools/mecon_release_set.py, docs/contract/UPDATES.md section 3.1): the tool's fixed values match the
firmware's, and its check refuses what was not signed by a published production key."""
import hashlib
import json
import os
import io
import re
import struct
import subprocess
import sys
import zipfile

import pytest

TOOLS = os.path.join(os.path.dirname(__file__), "..")
sys.path.insert(0, TOOLS)
import mecon_release_set as rs  # noqa: E402

ROOT = rs.ROOT
KEY_TOOL = os.path.join(TOOLS, "mecon_release_key.py")


def make_factory(app, app0=0x10000, subtype=0x10):
    """A full-flash image as tools/mecon_factory_image.py writes it: a bootloader at 0, a partition table at 0x8000 naming an
    app slot at app0, and the app there."""
    out = bytearray(b"\xff" * (app0 + len(app)))
    out[0:4] = b"\xe9\x04\x02\x4f"
    entry = b"\xaa\x50" + bytes([0, subtype]) + struct.pack("<II", app0, 0x330000) + b"app0".ljust(16, b"\0") + b"\0" * 4
    out[0x8000:0x8000 + 32] = entry
    out[app0:] = app
    return bytes(out)


def sign_all(seed, manifests, signed):
    """Signs every manifest the tool wrote, as the workflow's sign job does: each <name>.txt to <name>.json."""
    for m in sorted(os.listdir(manifests)):
        if m.endswith(".manifest.txt"):
            subprocess.run([sys.executable, KEY_TOOL, "sign", str(seed), os.path.join(manifests, m),
                            os.path.join(signed, m[:-len(".txt")] + ".json")], check=True, capture_output=True)


def source(path):
    with open(os.path.join(ROOT, path)) as f:
        return f.read()


def test_the_tools_fixed_values_are_the_firmwares():
    h = source("src/helpers/updates/UpdService.h")
    assert "#define MECON_LAYOUT %d " % rs.LAYOUT in h and "#define MECON_DATA_FORMAT %d " % rs.DATA_FORMAT in h
    assert '#define MECON_HARDWARE_REV "%s"' % rs.HARDWARE_REV in h
    assert "#define MECON_SECURITY_VERSION %d " % rs.SECURITY_VERSION in source("src/helpers/updates/UpdFloor.h")
    assert '#define MECON_UPSTREAM_BASE "%s"' % rs.UPSTREAM in source("src/helpers/MeconVersion.h")


def test_every_variant_is_a_build_and_none_overrides_the_fixed_values():
    inis = ""
    for name in ("heltec_v3", "heltec_v4", "wio-tracker-l1", "t1000-e"):
        inis += source("variants/%s/platformio.ini" % name)
    envs = re.findall(r"^\[env:([^\]]+)\]", inis, re.M)
    for v in rs.variants():
        assert v["variant"] in envs, v
        assert v["kind"] == ("bootloader-dfu" if v["variant"].startswith(("t1000e", "WioTracker")) else "app"), v
    assert not re.search(r"MECON_(LAYOUT|DATA_FORMAT|HARDWARE_REV|SECURITY_VERSION)=", inis)


def test_every_hardware_name_is_one_the_board_reports():
    boards = {"Heltec V3": "variants/heltec_v3/HeltecV3Board.h", "Heltec V4 OLED": "variants/heltec_v4/HeltecV4Board.cpp",
              "Seeed Wio Tracker L1": "variants/wio-tracker-l1/WioTrackerL1Board.h", "Seeed Tracker T1000-E": "variants/t1000-e/T1000eBoard.h"}
    assert {v["hardware"] for v in rs.variants()} == set(boards)
    for name, path in boards.items():
        assert name in source(path), name


def test_a_tag_that_is_not_a_plain_version_is_refused():
    for bad in ("0.2.0", "v0.2", "v0.2.0-rc1", "v0.2.x"):
        with pytest.raises(SystemExit):
            rs.version_of(bad)
    assert rs.version_of("v0.2.0") == "v1.19.0-mecon.0.2.0"


@pytest.fixture
def signed_set(tmp_path, monkeypatch):
    """A one-variant set, signed by a key made here, with a key list naming it production."""
    seed = tmp_path / "seed"
    out = subprocess.run([sys.executable, KEY_TOOL, "generate", str(seed)], capture_output=True, text=True, check=True).stdout
    assert seed.read_bytes() and seed.read_bytes().hex() not in out, "the seed is never printed"
    pub = re.search(r"public_key (\w+)", out).group(1)
    kid = re.search(r"key_id +(\w+)", out).group(1)
    monkeypatch.setattr(rs, "variants", lambda: [{"variant": "x", "hardware": "H", "role": "room", "kind": "app"}])
    images, manifests, signed = tmp_path / "images", tmp_path / "manifests", tmp_path / "signed"
    images.mkdir(); signed.mkdir()
    (images / "x.bin").write_bytes(b"image bytes")
    (images / "x.factory.bin").write_bytes(make_factory(b"image bytes"))
    rs.manifests(str(images), "v0.2.0", "c" * 40, kid, 1790000000, str(manifests))
    name = "x-v1.19.0-mecon.0.2.0"
    sign_all(seed, manifests, signed)
    rs.index(str(images), "v0.2.0", str(signed))
    keys = tmp_path / "keys.json"
    keys.write_text(json.dumps({"keys": [{"key_id": kid, "public_key": pub, "use": "production"}]}))
    return signed, name, keys, kid, pub, images, seed, manifests


def test_a_properly_signed_set_passes_and_its_index_is_the_contracts(signed_set):
    signed, name, keys, *_ = signed_set
    rs.verify(str(signed), str(keys))
    idx = json.loads((signed / "update-set.json").read_text())
    assert idx["set"] == 1 and idx["line"] == "public" and idx["version"] == "v1.19.0-mecon.0.2.0"
    e = idx["variants"][0]
    assert sorted(e) == sorted(["variant", "hardware", "role", "kind", "manifest", "image", "image_sha256", "image_size", "manifest_sha256",
                                "deflate_manifest", "deflate_manifest_sha256", "deflate_transfer", "deflate_transfer_sha256",
                                "deflate_transfer_size", "factory", "factory_sha256", "factory_size", "factory_manifest",
                                "factory_manifest_sha256"])
    assert e["image"] == name + ".bin" and e["manifest"] == name + ".manifest.json" and (signed / e["image"]).is_file()


def test_verify_refuses_a_changed_image_a_changed_manifest_and_a_key_not_published_as_production(signed_set):
    signed, name, keys, kid, pub, *_ = signed_set
    original = (signed / (name + ".bin")).read_bytes()
    (signed / (name + ".bin")).write_bytes(b"other bytes")
    with pytest.raises(SystemExit, match="not the one signed"):
        rs.verify(str(signed), str(keys))
    (signed / (name + ".bin")).write_bytes(original)

    path = signed / (name + ".manifest.json")
    good = path.read_text()
    bad = json.loads(good)
    bad["manifest"] = bad["manifest"].replace('"role":"room"', '"role":"repeater"')
    path.write_text(json.dumps(bad))
    with pytest.raises(SystemExit, match="does not verify"):
        rs.verify(str(signed), str(keys))
    path.write_text(good)

    keys.write_text(json.dumps({"keys": [{"key_id": kid, "public_key": pub, "use": "test"}]}))
    with pytest.raises(SystemExit, match="not a production key"):
        rs.verify(str(signed), str(keys))


def test_the_index_refuses_a_signed_manifest_for_another_image(signed_set, tmp_path):
    signed, _, _, _, _, images, *_ = signed_set
    (images / "x.bin").write_bytes(b"different")
    with pytest.raises(SystemExit, match="not for this image"):
        rs.index(str(images), "v0.2.0", str(signed))


def test_the_published_production_keys_match_their_ids_and_three_exist():
    with open(os.path.join(ROOT, "docs", "contract", "release-keys.json")) as f:
        keys = json.load(f)["keys"]
    prod = [k for k in keys if k["use"] == "production"]
    assert len(prod) == 3
    for k in prod:
        assert hashlib.sha256(bytes.fromhex(k["public_key"])).digest()[:8].hex() == k["key_id"], k


# --- the recovery UF2 of an nRF52 (bootloader-dfu) variant ---

APP = bytes((i * 7 + 3) % 251 + 1 for i in range(700))    # ends inside a 256-byte block; no zero bytes
BASE = 0x27000


def make_uf2(data, base=BASE, family=rs.UF2_FAMILY_NRF52840, gap_at=None, pad=b"\xff"):
    data = data + pad * (-len(data) % 256)
    n = len(data) // 256
    out = b""
    for i in range(n):
        addr = base + i * 256 + (4096 if gap_at is not None and i >= gap_at else 0)
        out += struct.pack("<8I", rs.UF2_MAGIC0, rs.UF2_MAGIC1, rs.UF2_FLAG_FAMILY, addr, 256, i, n, family)
        out += data[i * 256:(i + 1) * 256].ljust(476, b"\0") + struct.pack("<I", rs.UF2_MAGIC_END)
    return out


def make_zip(app=APP):
    # A fixed timestamp: the same content is the same bytes, whichever second it is made in.
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w") as z:
        for name, data in (("firmware.bin", app), ("firmware.dat", b"init packet")):
            z.writestr(zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0)), data)
    return b.getvalue()


@pytest.fixture
def dfu_set(tmp_path, monkeypatch):
    """Images and signed manifests of one nRF52 variant and one ESP32 variant; index not yet run."""
    seed = tmp_path / "seed"
    out = subprocess.run([sys.executable, KEY_TOOL, "generate", str(seed)], capture_output=True, text=True, check=True).stdout
    kid = re.search(r"key_id +(\w+)", out).group(1)
    pub = re.search(r"public_key (\w+)", out).group(1)
    monkeypatch.setattr(rs, "variants", lambda: [
        {"variant": "n", "hardware": "N", "role": "companion", "kind": "bootloader-dfu"},
        {"variant": "e", "hardware": "E", "role": "room", "kind": "app"}])
    images, signed = tmp_path / "images", tmp_path / "signed"
    images.mkdir(); signed.mkdir()
    (images / "n.zip").write_bytes(make_zip())
    (images / "n.uf2").write_bytes(make_uf2(APP))
    (images / "e.bin").write_bytes(b"esp image")
    (images / "e.factory.bin").write_bytes(make_factory(b"esp image"))
    rs.manifests(str(images), "v0.2.0", "c" * 40, kid, 1790000000, str(tmp_path / "man"))
    sign_all(seed, tmp_path / "man", signed)
    keys = tmp_path / "keys.json"
    keys.write_text(json.dumps({"keys": [{"key_id": kid, "public_key": pub, "use": "production"}]}))
    return images, signed, keys


def test_a_good_uf2_passes_is_published_and_its_base_recorded(dfu_set):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    rs.verify(str(signed), str(keys))
    idx = {e["variant"]: e for e in json.loads((signed / "update-set.json").read_text())["variants"]}
    n = idx["n"]
    assert n["recovery_uf2"] == "n-v1.19.0-mecon.0.2.0.uf2" and n["recovery_uf2_base"] == "0x27000"
    assert n["recovery_uf2_sha256"] == hashlib.sha256((images / "n.uf2").read_bytes()).hexdigest()
    assert (signed / n["recovery_uf2"]).read_bytes() == (images / "n.uf2").read_bytes()
    assert not any(k.startswith("recovery") for k in idx["e"]) and not (signed / "e-v1.19.0-mecon.0.2.0.uf2").exists()


def test_the_base_is_read_from_the_uf2_not_assumed(dfu_set):
    images, signed, _ = dfu_set
    (images / "n.uf2").write_bytes(make_uf2(APP, base=0x26000))
    rs.index(str(images), "v0.2.0", str(signed))
    assert json.loads((signed / "update-set.json").read_text())["variants"][0]["recovery_uf2_base"] == "0x26000"


def test_a_zero_padded_last_block_is_the_same_image(dfu_set):
    images, signed, _ = dfu_set
    (images / "n.uf2").write_bytes(make_uf2(APP, pad=b"\0"))
    rs.index(str(images), "v0.2.0", str(signed))


@pytest.mark.parametrize("bad,match", [
    ("changed_byte", "not the firmware.bin"),
    ("wrong_family", "family"),
    ("gap", "not contiguous"),
    ("extra_block", "not the firmware.bin"),
    ("padding_that_is_data", "not the firmware.bin"),
    ("bad_magic", "magic"),
    ("truncated", "512-byte"),
])
def test_the_index_refuses_a_uf2_that_is_not_its_zips_application(dfu_set, bad, match):
    images, signed, _ = dfu_set
    u = {"changed_byte": lambda: bytearray(make_uf2(APP)),
         "wrong_family": lambda: make_uf2(APP, family=0xE48BFF56),
         "gap": lambda: make_uf2(APP, gap_at=1),
         "extra_block": lambda: make_uf2(APP + b"\x01" * 256),
         "padding_that_is_data": lambda: make_uf2(APP + b"\x07"),
         "bad_magic": lambda: bytearray(make_uf2(APP)),
         "truncated": lambda: make_uf2(APP)[:-100]}[bad]()
    if bad == "changed_byte":
        u[32 + 5] ^= 1
    if bad == "bad_magic":
        u[0] ^= 1
    (images / "n.uf2").write_bytes(bytes(u))
    with pytest.raises(SystemExit, match=match):
        rs.index(str(images), "v0.2.0", str(signed))


def test_the_index_needs_a_uf2_for_every_bootloader_dfu_variant_and_none_for_an_app(dfu_set):
    images, signed, _ = dfu_set
    (images / "n.uf2").unlink()
    with pytest.raises(SystemExit, match="no recovery UF2 for n"):
        rs.index(str(images), "v0.2.0", str(signed))
    (images / "n.uf2").write_bytes(make_uf2(APP))
    (images / "e.uf2").write_bytes(b"not looked at")      # an ESP32 variant neither needs nor takes one
    rs.index(str(images), "v0.2.0", str(signed))
    assert not (signed / "e-v1.19.0-mecon.0.2.0.uf2").exists()


def test_verify_refuses_a_changed_uf2_a_swapped_uf2_and_an_index_without_one(dfu_set):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    asset = signed / "n-v1.19.0-mecon.0.2.0.uf2"
    good = asset.read_bytes()
    asset.write_bytes(good[:-600] + bytes([good[-600] ^ 1]) + good[-599:])
    with pytest.raises(SystemExit, match="not the one listed"):
        rs.verify(str(signed), str(keys))
    # a UF2 that is internally valid, listed with its own hash, but not the zip's application
    other = make_uf2(APP[:-1] + b"\x09")
    asset.write_bytes(other)
    idx = json.loads((signed / "update-set.json").read_text())
    idx["variants"][0]["recovery_uf2_sha256"] = hashlib.sha256(other).hexdigest()
    (signed / "update-set.json").write_text(json.dumps(idx))
    with pytest.raises(SystemExit, match="not the firmware.bin"):
        rs.verify(str(signed), str(keys))
    del idx["variants"][0]["recovery_uf2"]
    (signed / "update-set.json").write_text(json.dumps(idx))
    with pytest.raises(SystemExit, match="lists no recovery UF2"):
        rs.verify(str(signed), str(keys))


def test_the_real_converter_makes_a_uf2_the_decoder_accepts(tmp_path):
    hexf = tmp_path / "f.hex"
    body = bytes(range(1, 241)) * 3
    lines = [":020000040000FA"]
    for off in range(0, len(body), 16):
        chunk = body[off:off + 16]
        addr = BASE + off
        rec = bytes([len(chunk), (addr >> 8) & 255, addr & 255, 0]) + chunk
        lines.append(":" + rec.hex().upper() + "%02X" % ((-sum(rec)) & 255))
    lines.insert(1, ":02000004%04X%02X" % (BASE >> 16, (-(2 + 4 + (BASE >> 16))) & 255))
    lines.append(":00000001FF")
    hexf.write_text("\n".join(lines) + "\n")
    uf2 = tmp_path / "f.uf2"
    subprocess.run([sys.executable, os.path.join(ROOT, "bin", "uf2conv", "uf2conv.py"), "-c", "-f", "0xADA52840", "-o", str(uf2), str(hexf)],
                   check=True, capture_output=True)
    fam, base, payload = rs.uf2_decode(uf2.read_bytes(), "t")
    assert (fam, base) == (rs.UF2_FAMILY_NRF52840, BASE) and payload[:len(body)] == body


# --- the deflate manifest and transfer of an ESP32 (app) variant: LoRa updates (docs/contract/LORA_UPDATES.md section 6) ---

import mecon_lora_bulk as bulk  # noqa: E402

BIG = b"\xe9" + b"".join(hashlib.sha256(bytes([i % 7, i % 3])).digest() for i in range(5000))   # 160,001 bytes: three pieces


@pytest.fixture
def deflate_set(tmp_path, monkeypatch):
    """One ESP32 and one nRF52 variant, signed and indexed; the ESP32 image is three 64 KB pieces."""
    seed = tmp_path / "seed"
    out = subprocess.run([sys.executable, KEY_TOOL, "generate", str(seed)], capture_output=True, text=True, check=True).stdout
    kid = re.search(r"key_id +(\w+)", out).group(1)
    pub = re.search(r"public_key (\w+)", out).group(1)
    monkeypatch.setattr(rs, "variants", lambda: [
        {"variant": "e", "hardware": "E", "role": "repeater", "kind": "app"},
        {"variant": "n", "hardware": "N", "role": "companion", "kind": "bootloader-dfu"}])
    images, man, signed = tmp_path / "images", tmp_path / "man", tmp_path / "signed"
    images.mkdir(); signed.mkdir()
    (images / "e.bin").write_bytes(BIG)
    (images / "e.factory.bin").write_bytes(make_factory(BIG))
    (images / "n.zip").write_bytes(make_zip())
    (images / "n.uf2").write_bytes(make_uf2(APP))
    rs.manifests(str(images), "v0.2.0", "c" * 40, kid, 1790000000, str(man))
    sign_all(seed, man, signed)
    rs.index(str(images), "v0.2.0", str(signed))
    keys = tmp_path / "keys.json"
    keys.write_text(json.dumps({"keys": [{"key_id": kid, "public_key": pub, "use": "production"}]}))
    return images, man, signed, keys, seed


def entries(signed):
    return {e["variant"]: e for e in json.loads((signed / "update-set.json").read_text())["variants"]}


def manifest_of(signed, asset):
    return json.loads(json.loads((signed / asset).read_text())["manifest"])


def test_an_esp32_variant_gets_a_second_manifest_naming_its_deflate_transfer_and_the_raw_one_is_unchanged(deflate_set):
    images, man, signed, keys, _ = deflate_set
    assert sorted(os.listdir(man)) == ["e-v1.19.0-mecon.0.2.0.deflate.manifest.txt", "e-v1.19.0-mecon.0.2.0.factory.manifest.txt",
                                       "e-v1.19.0-mecon.0.2.0.manifest.txt",
                                       "n-v1.19.0-mecon.0.2.0.manifest.txt"], "no deflate or factory manifest for an nRF52 package"
    rs.verify(str(signed), str(keys))
    e, n = entries(signed)["e"], entries(signed)["n"]
    raw = manifest_of(signed, e["manifest"])
    assert raw["image"] == {"size": len(BIG), "sha256": hashlib.sha256(BIG).hexdigest()}, "the raw manifest an older image stages"
    d = manifest_of(signed, e["deflate_manifest"])
    assert d["image"] == {**raw["image"], "encoding": "deflate", "transfer_size": e["deflate_transfer_size"]}
    assert {**d, "image": raw["image"]} == raw, "nothing else differs"
    assert len(json.dumps(d, separators=(",", ":"))) <= 640
    transfer = (signed / e["deflate_transfer"]).read_bytes()
    assert e["deflate_transfer"] == "e-v1.19.0-mecon.0.2.0.deflate" and e["deflate_manifest"] == "e-v1.19.0-mecon.0.2.0.deflate.manifest.json"
    assert len(transfer) == e["deflate_transfer_size"] < len(BIG) and e["deflate_transfer_sha256"] == hashlib.sha256(transfer).hexdigest()
    assert e["deflate_manifest_sha256"] == hashlib.sha256(json.loads((signed / e["deflate_manifest"]).read_text())["manifest"].encode()).hexdigest()
    out, starts = bulk.inflate_transfer(len(BIG), transfer)
    assert out == BIG and len(starts) == 3 and starts[0] == 0, "three pieces, each on its own frame"
    assert not any(k.startswith("deflate") for k in n) and not any(f.startswith("n-") and ".deflate" in f for f in os.listdir(signed))


def test_the_tools_deflate_manifest_is_one_the_manager_sends(deflate_set):
    """tools/lora_ota_manager.py takes the release's deflate manifest with its transfer, and refuses it with the raw image's bytes."""
    import lora_ota_manager as lom
    _, _, signed, _, _ = deflate_set
    e = entries(signed)["e"]
    dtext = json.loads((signed / e["deflate_manifest"]).read_text())["manifest"]
    transfer = (signed / e["deflate_transfer"]).read_bytes()
    assert lom.transfer_of(dtext, BIG, transfer) == ("deflate", transfer)
    with pytest.raises(lom.ManagerError):
        lom.transfer_of(dtext, BIG, BIG)


def relist(signed, variant, **fields):
    idx = json.loads((signed / "update-set.json").read_text())
    for e in idx["variants"]:
        if e["variant"] == variant:
            for k, v in fields.items():
                if v is None:
                    e.pop(k, None)
                else:
                    e[k] = v
    (signed / "update-set.json").write_text(json.dumps(idx))


def test_verify_refuses_a_transfer_that_does_not_inflate_to_the_images_digest(deflate_set):
    _, _, signed, keys, seed = deflate_set
    e = entries(signed)["e"]
    path = signed / e["deflate_transfer"]
    good = path.read_bytes()
    changed = bytearray(BIG)
    changed[-1] ^= 1
    other = bulk.deflate_transfer(bytes(changed))   # a transfer a target takes, of an image of the right size, another digest
    path.write_bytes(other)
    with pytest.raises(SystemExit, match="not the one listed"):
        rs.verify(str(signed), str(keys))
    relist(signed, "e", deflate_transfer_sha256=hashlib.sha256(other).hexdigest(), deflate_transfer_size=len(other))
    d = manifest_of(signed, e["deflate_manifest"])
    d["image"]["transfer_size"] = len(other)
    relist(signed, "e", deflate_manifest_sha256=resign(seed, signed, e["deflate_manifest"], json.dumps(d, separators=(",", ":"))))
    with pytest.raises(SystemExit, match="does not inflate to the image's digest"):
        rs.verify(str(signed), str(keys))
    broken = good[:-40] + bytes(40)   # the last piece's stream cut short
    path.write_bytes(broken)
    d["image"]["transfer_size"] = len(broken)
    relist(signed, "e", deflate_transfer_sha256=hashlib.sha256(broken).hexdigest(), deflate_transfer_size=len(broken),
           deflate_manifest_sha256=resign(seed, signed, e["deflate_manifest"], json.dumps(d, separators=(",", ":"))))
    with pytest.raises(SystemExit, match="not one a target takes"):
        rs.verify(str(signed), str(keys))


def test_verify_refuses_an_index_without_the_esp32_variants_deflate_entry_or_with_one_for_an_nrf52(deflate_set):
    _, _, signed, keys, _ = deflate_set
    e = entries(signed)["e"]
    relist(signed, "e", deflate_manifest=None, deflate_manifest_sha256=None, deflate_transfer=None, deflate_transfer_sha256=None,
           deflate_transfer_size=None)
    with pytest.raises(SystemExit, match="lists no deflate"):
        rs.verify(str(signed), str(keys))
    relist(signed, "e", **{k: e[k] for k in e if k.startswith("deflate") and k != "deflate_transfer_size"})
    with pytest.raises(SystemExit, match="only in part"):
        rs.verify(str(signed), str(keys))
    relist(signed, "e", deflate_transfer_size=e["deflate_transfer_size"])
    rs.verify(str(signed), str(keys))
    relist(signed, "n", deflate_transfer=e["deflate_transfer"])
    with pytest.raises(SystemExit, match="lists a deflate"):
        rs.verify(str(signed), str(keys))


def resign(seed, signed, asset, text):
    m = signed.parent / "re.manifest.txt"
    m.write_text(text)
    subprocess.run([sys.executable, KEY_TOOL, "sign", str(seed), str(m), str(signed / asset)], check=True, capture_output=True)
    return hashlib.sha256(text.encode()).hexdigest()


def test_a_signed_deflate_manifest_that_differs_from_the_raw_one_or_a_raw_one_that_names_an_encoding_is_refused(deflate_set):
    images, _, signed, keys, seed = deflate_set
    e = entries(signed)["e"]
    dtext = json.loads((signed / e["deflate_manifest"]).read_text())["manifest"]
    # another field changed, properly signed: not the raw manifest's twin
    sha = resign(seed, signed, e["deflate_manifest"], dtext.replace('"role":"repeater"', '"role":"room"'))
    relist(signed, "e", deflate_manifest_sha256=sha)
    with pytest.raises(SystemExit, match="not its raw manifest with a deflate transfer"):
        rs.verify(str(signed), str(keys))
    with pytest.raises(SystemExit, match="not its raw manifest with a deflate transfer"):
        rs.index(str(images), "v0.2.0", str(signed))
    # the transfer_size signed is not the transfer's
    d = json.loads(dtext)
    d["image"]["transfer_size"] += bulk.BULK_DATA
    sha = resign(seed, signed, e["deflate_manifest"], json.dumps(d, separators=(",", ":")))
    relist(signed, "e", deflate_manifest_sha256=sha)
    with pytest.raises(SystemExit, match="not the signed manifest's transfer_size"):
        rs.verify(str(signed), str(keys))
    with pytest.raises(SystemExit, match="not the signed manifest's transfer_size"):
        rs.index(str(images), "v0.2.0", str(signed))
    # the raw manifest is the deflate one: a running image from before image.encoding would refuse it
    sha = resign(seed, signed, e["manifest"], dtext)
    relist(signed, "e", manifest_sha256=sha)
    with pytest.raises(SystemExit, match="names how LoRa carries it"):
        rs.verify(str(signed), str(keys))


def test_the_workflow_signs_every_manifest_the_tool_writes_and_checks_the_set_before_publishing():
    wf = source(".github/workflows/signed-release.yml")
    assert "for m in manifests/*.manifest.txt; do" in wf and 'signed/$(basename "$m" .txt).json' in wf
    assert "python3 tools/mecon_release_set.py verify signed" in wf
    assert "release create \"$GITHUB_REF_NAME\" signed/*" in wf, "every asset the index lists goes out"


def test_only_githubs_sign_job_holds_a_key_and_the_hand_signing_path_signs_and_verifies_the_same_set():
    wf = source(".github/workflows/signed-release.yml")
    jobs = re.split(r"\n  (?=[a-z][\w-]*:\n)", wf.split("\njobs:\n", 1)[1])
    by = {j.split(":", 1)[0].strip(): j for j in jobs}
    assert "if: github.server_url == 'https://github.com'" in by["sign"] and "f1-mecon-sign" in by["sign"]
    assert "if: github.server_url == 'https://github.com'" in by["publish"]
    stage = by["stage-for-hand-signing"]
    assert "if: github.server_url != 'https://github.com'" in stage and "needs: build" in stage
    for name, job in by.items():
        if name != "sign":
            assert "seed" not in job.lower() and "f1-mecon-sign" not in job, name + " must not reach a key"
    sh = source("tools/sign_release_by_hand.sh")
    assert 'for m in "$W"/manifests/*.manifest.txt; do' in sh and 'signed/$(basename "$m" .txt).json' in sh
    assert 'mecon_release_set.py index "$W/images" "$TAG" "$W/signed"' in sh
    assert 'mecon_release_set.py verify "$W/signed"' in sh, "the set is verified before it is attached"
    assert sh.index("verify") < sh.index('-F "attachment=@$f"'), "nothing is attached before the set verifies"


# --- a variant above the nRF52 apply loader: its stage manifest and image ---

STAGE = bytes((i * 13 + 5) % 251 + 1 for i in range(3000))       # main alone
LOADER = bytes((i * 3 + 1) % 251 + 1 for i in range(14000)).ljust(rs.MAIN_BASE - rs.LOADER_BASE, b"\xff")
JOINED = LOADER + STAGE                                            # what the bootloader installs at 0x27000


@pytest.fixture
def loader_set(tmp_path, monkeypatch):
    """Images and signed manifests of one variant with a loader and one ESP32 variant; index not yet run."""
    seed = tmp_path / "seed"
    out = subprocess.run([sys.executable, KEY_TOOL, "generate", str(seed)], capture_output=True, text=True, check=True).stdout
    kid = re.search(r"key_id +(\w+)", out).group(1)
    pub = re.search(r"public_key (\w+)", out).group(1)
    monkeypatch.setattr(rs, "variants", lambda: [
        {"variant": "l", "hardware": "L", "role": "repeater", "kind": "bootloader-dfu", "loader": "l_loader"},
        {"variant": "e", "hardware": "E", "role": "room", "kind": "app"}])
    images, signed = tmp_path / "images", tmp_path / "signed"
    images.mkdir(); signed.mkdir()
    (images / "l.zip").write_bytes(make_zip(JOINED))
    (images / "l.uf2").write_bytes(make_uf2(JOINED))
    (images / "l.stage.bin").write_bytes(STAGE)
    (images / "e.bin").write_bytes(b"esp image")
    (images / "e.factory.bin").write_bytes(make_factory(b"esp image"))
    rs.manifests(str(images), "v0.2.0", "c" * 40, kid, 1790000000, str(tmp_path / "man"))
    sign_all(seed, tmp_path / "man", signed)
    keys = tmp_path / "keys.json"
    keys.write_text(json.dumps({"keys": [{"key_id": kid, "public_key": pub, "use": "production"}]}))
    return images, signed, keys, tmp_path / "man"


def test_a_loader_variant_gets_a_kind_app_stage_manifest_for_main_alone(loader_set):
    images, signed, keys, man = loader_set
    raw = json.loads((man / "l-v1.19.0-mecon.0.2.0.manifest.txt").read_text())
    st = json.loads((man / "l-v1.19.0-mecon.0.2.0.stage.manifest.txt").read_text())
    assert raw["kind"] == "bootloader-dfu" and raw["image"]["sha256"] == hashlib.sha256(make_zip(JOINED)).hexdigest()
    assert st["kind"] == "app" and st["image"] == {"size": len(STAGE), "sha256": hashlib.sha256(STAGE).hexdigest()}
    assert {**st, "kind": None, "image": None} == {**raw, "kind": None, "image": None}, "only the kind and the image differ"
    d = json.loads((man / "l-v1.19.0-mecon.0.2.0.stage.deflate.manifest.txt").read_text())
    assert d["image"]["encoding"] == "deflate" and d["image"]["sha256"] == st["image"]["sha256"]
    assert not (man / "l-v1.19.0-mecon.0.2.0.deflate.manifest.txt").exists(), "the package itself never travels over LoRa"


def test_a_loader_variants_index_lists_its_stage_and_verifies(loader_set):
    images, signed, keys, _ = loader_set
    rs.index(str(images), "v0.2.0", str(signed))
    idx = json.loads((signed / "update-set.json").read_text())
    entry = {e["variant"]: e for e in idx["variants"]}["l"]
    assert entry["kind"] == "bootloader-dfu" and entry["recovery_uf2_base"] == "0x27000"
    st = entry["stage"]
    assert st["image"] == "l-v1.19.0-mecon.0.2.0.stage.bin" and (signed / st["image"]).read_bytes() == STAGE
    assert st["image_sha256"] == hashlib.sha256(STAGE).hexdigest() and st["image_size"] == len(STAGE)
    assert st["manifest"] == "l-v1.19.0-mecon.0.2.0.stage.manifest.json"
    assert st["deflate_transfer"] == "l-v1.19.0-mecon.0.2.0.stage.deflate" and (signed / st["deflate_transfer"]).exists()
    assert "stage" not in {e["variant"]: e for e in idx["variants"]}["e"]
    rs.verify(str(signed), str(keys))


def test_a_stage_image_that_is_not_main_within_the_zip_is_refused(loader_set, tmp_path):
    images, signed, keys, _ = loader_set
    (images / "l.stage.bin").write_bytes(STAGE[:-1] + b"\x07")
    with pytest.raises(SystemExit, match="not main within its signed zip"):
        rs.manifests(str(images), "v0.2.0", "c" * 40, "k" * 16, 1790000000, str(tmp_path / "man2"))
    (images / "l.stage.bin").write_bytes(STAGE[:-4])   # a shorter main: the zip holds more than it
    with pytest.raises(SystemExit, match="not main within its signed zip"):
        rs.index(str(images), "v0.2.0", str(signed))
    (images / "l.stage.bin").unlink()
    with pytest.raises(SystemExit, match="no stage image"):
        rs.index(str(images), "v0.2.0", str(signed))


def test_verify_refuses_a_changed_stage_a_missing_stage_and_a_stage_on_a_variant_without_a_loader(loader_set):
    images, signed, keys, _ = loader_set
    rs.index(str(images), "v0.2.0", str(signed))
    path = signed / "update-set.json"
    good = path.read_text()
    asset = signed / "l-v1.19.0-mecon.0.2.0.stage.bin"
    asset.write_bytes(STAGE[:-1] + b"\x07")
    with pytest.raises(SystemExit, match="stage image of l is not the one signed"):
        rs.verify(str(signed), str(keys))
    asset.write_bytes(STAGE)
    idx = json.loads(good)
    del idx["variants"][0]["stage"]
    path.write_text(json.dumps(idx))
    with pytest.raises(SystemExit, match="l lists no stage"):
        rs.verify(str(signed), str(keys))
    idx = json.loads(good)
    idx["variants"][1]["stage"] = idx["variants"][0]["stage"]
    path.write_text(json.dumps(idx))
    with pytest.raises(SystemExit, match="e lists a stage"):
        rs.verify(str(signed), str(keys))
    idx = json.loads(good)
    idx["variants"][0]["stage"]["manifest"] = idx["variants"][0]["manifest"]   # the package's manifest named as the stage's
    path.write_text(json.dumps(idx))
    with pytest.raises(SystemExit, match="not a plain kind app manifest"):
        rs.verify(str(signed), str(keys))
    path.write_text(good)
    rs.verify(str(signed), str(keys))


# The full-flash (factory) image of an ESP32 variant (UPDATES.md section 3; tools/mecon_factory_image.py)

def test_an_esp32_variant_lists_its_factory_image_and_an_nrf52_variant_none(dfu_set):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    rs.verify(str(signed), str(keys))
    idx = {e["variant"]: e for e in json.load(open(signed / "update-set.json"))["variants"]}
    e = idx["e"]
    factory = (images / "e.factory.bin").read_bytes()
    assert e["factory"] == "e-v1.19.0-mecon.0.2.0.factory.bin" and (signed / e["factory"]).read_bytes() == factory
    assert e["factory_sha256"] == hashlib.sha256(factory).hexdigest() and e["factory_size"] == len(factory)
    assert not any(k.startswith("factory") for k in idx["n"])


def test_app0_is_read_from_the_images_own_partition_table(dfu_set, tmp_path):
    images, signed, keys = dfu_set
    (images / "e.factory.bin").write_bytes(make_factory(b"esp image", app0=0x20000))
    # the factory manifest is signed again for this factory image, as a release would sign it
    kid = json.loads(keys.read_text())["keys"][0]["key_id"]
    rs.manifests(str(images), "v0.2.0", "c" * 40, kid, 1790000000, str(tmp_path / "man2"))
    sign_all(tmp_path / "seed", tmp_path / "man2", signed)
    rs.index(str(images), "v0.2.0", str(signed))
    rs.verify(str(signed), str(keys))


@pytest.mark.parametrize("bad,match", [
    ("missing", "no factory image"),
    ("changed_app_byte", "does not hold the signed app image"),
    ("app_elsewhere", "does not hold the signed app image"),
    ("trailing_bytes", "does not hold the signed app image"),
    ("no_partition_table", "no partition table with an app slot"),
    ("no_bootloader", "does not start with an ESP32 image"),
])
def test_the_index_refuses_a_factory_image_that_is_not_the_signed_app(dfu_set, bad, match):
    images, signed, _ = dfu_set
    f = images / "e.factory.bin"
    good = make_factory(b"esp image")
    if bad == "missing":
        f.unlink()
    elif bad == "changed_app_byte":
        f.write_bytes(good[:-1] + b"X")
    elif bad == "app_elsewhere":   # the table names 0x10000, the app sits 0x1000 later
        b = bytearray(good[:0x10000] + b"\xff" * 0x1000 + b"esp image")
        f.write_bytes(bytes(b))
    elif bad == "trailing_bytes":
        f.write_bytes(good + b"\xff")
    elif bad == "no_partition_table":
        b = bytearray(good); b[0x8000:0x8002] = b"\xff\xff"; f.write_bytes(bytes(b))
    else:
        f.write_bytes(b"\x00" + good[1:])
    with pytest.raises(SystemExit, match=match):
        rs.index(str(images), "v0.2.0", str(signed))


def test_verify_refuses_a_changed_or_unlisted_factory_image(dfu_set):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    asset = signed / "e-v1.19.0-mecon.0.2.0.factory.bin"
    good = asset.read_bytes()
    asset.write_bytes(good[:-1] + b"X")
    with pytest.raises(SystemExit, match="factory image of e is not the one listed"):
        rs.verify(str(signed), str(keys))
    # the same change with the index's hash updated: the app0 check still refuses it
    idx = json.load(open(signed / "update-set.json"))
    e = next(v for v in idx["variants"] if v["variant"] == "e")
    e["factory_sha256"] = hashlib.sha256(asset.read_bytes()).hexdigest()
    json.dump(idx, open(signed / "update-set.json", "w"))
    with pytest.raises(SystemExit, match="does not hold the signed app image"):
        rs.verify(str(signed), str(keys))
    asset.write_bytes(good)
    for k in ("factory", "factory_sha256", "factory_size"):
        del e[k]
    json.dump(idx, open(signed / "update-set.json", "w"))
    with pytest.raises(SystemExit, match="e lists no factory image"):
        rs.verify(str(signed), str(keys))


def test_the_builder_merges_at_the_offsets_and_refuses_an_overlap():
    import mecon_factory_image as fi
    img = fi.merge([(0, b"\xe9boot"), (0x8000, b"table")], b"app", 0x10000)
    assert img[:5] == b"\xe9boot" and img[5:0x8000] == b"\xff" * (0x8000 - 5) and img[0x8000:0x8005] == b"table"
    assert img[0x10000:] == b"app" and len(img) == 0x10003
    with pytest.raises(SystemExit, match="overlap"):
        fi.merge([(0, b"\xe9" * 0x9000), (0x8000, b"table")], b"app", 0x10000)
    with pytest.raises(SystemExit, match="runs past the app"):
        fi.merge([(0x10000, b"x" * 8)], b"", 0x10000)


# --- the signed manifest of a factory image (UPDATES.md section 3.1) ---

FNAME = "e-v1.19.0-mecon.0.2.0"


def factory_listing(signed):
    return next(e for e in json.load(open(signed / "update-set.json"))["variants"] if e["variant"] == "e")


def test_a_factory_manifest_is_the_app_manifest_with_kind_factory_and_the_factory_images_size_and_hash(dfu_set, tmp_path):
    images, signed, keys = dfu_set
    man = tmp_path / "man"
    assert sorted(f for f in os.listdir(man) if "factory" in f) == [FNAME + ".factory.manifest.txt"], "an nRF52 package has none"
    factory = (images / "e.factory.bin").read_bytes()
    f = json.loads((man / (FNAME + ".factory.manifest.txt")).read_text())
    app = json.loads((man / (FNAME + ".manifest.txt")).read_text())
    assert f["kind"] == "factory" and f["image"] == {"size": len(factory), "sha256": hashlib.sha256(factory).hexdigest()}
    assert {**f, "image": None, "kind": None} == {**app, "image": None, "kind": None}, "nothing else differs"
    assert "encoding" not in f["image"] and "transfer_size" not in f["image"]
    assert len(json.dumps(f, separators=(",", ":"))) <= 640


def test_the_index_lists_the_signed_factory_manifest_and_verify_passes(dfu_set):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    rs.verify(str(signed), str(keys))
    e = factory_listing(signed)
    text = json.loads((signed / (FNAME + ".factory.manifest.json")).read_text())["manifest"]
    assert e["factory_manifest"] == FNAME + ".factory.manifest.json"
    assert e["factory_manifest_sha256"] == hashlib.sha256(text.encode()).hexdigest()
    assert not any(k.startswith("factory") for k in next(v for v in json.load(open(signed / "update-set.json"))["variants"] if v["variant"] == "n"))


def test_the_index_refuses_a_factory_image_with_no_signed_manifest(dfu_set):
    images, signed, _ = dfu_set
    (signed / (FNAME + ".factory.manifest.json")).unlink()
    with pytest.raises(SystemExit, match="no signed factory manifest for e"):
        rs.index(str(images), "v0.2.0", str(signed))


def test_a_set_from_before_factory_manifests_still_verifies(dfu_set):
    # a published set from before this lists the factory image with no manifest: it still verifies (a reader then has
    # no signed factory image to serve)
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    idx_path = signed / "update-set.json"
    idx = json.loads(idx_path.read_text())
    for e in idx["variants"]:
        e.pop("factory_manifest", None)
        e.pop("factory_manifest_sha256", None)
    idx_path.write_text(json.dumps(idx))
    (signed / (FNAME + ".factory.manifest.json")).unlink()
    assert "factory_manifest" not in factory_listing(signed)
    rs.verify(str(signed), str(keys))


def test_a_factory_manifest_whose_image_is_not_an_object_is_refused():
    app = json.dumps({"kind": "app", "image": {"size": 1, "sha256": "a"}, "v": 1})
    bad = json.dumps({"kind": "factory", "image": ["sha256", "size"], "v": 1})
    assert rs.same_but_factory(app, bad) is None


def test_the_index_refuses_a_factory_manifest_for_another_factory_image(dfu_set):
    images, signed, _ = dfu_set
    (images / "e.factory.bin").write_bytes(make_factory(b"esp image", app0=0x20000))
    with pytest.raises(SystemExit, match="factory manifest of e is not for its factory image"):
        rs.index(str(images), "v0.2.0", str(signed))


def test_verify_refuses_a_tampered_factory_file_and_a_wrong_hash_in_the_manifest(dfu_set):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    asset = signed / (FNAME + ".factory.bin")
    good = asset.read_bytes()
    # a flipped byte in the factory file (the bootloader region): the listing's hash no longer holds
    asset.write_bytes(b"\xe9" + bytes([good[1] ^ 1]) + good[2:])
    with pytest.raises(SystemExit, match="factory image of e is not the one listed"):
        rs.verify(str(signed), str(keys))
    # the same change relisted by hash and size: the signed factory manifest still refuses it
    idx = json.load(open(signed / "update-set.json"))
    e = next(v for v in idx["variants"] if v["variant"] == "e")
    e["factory_sha256"] = hashlib.sha256(asset.read_bytes()).hexdigest()
    json.dump(idx, open(signed / "update-set.json", "w"))
    with pytest.raises(SystemExit, match="factory manifest of e is not for the factory image"):
        rs.verify(str(signed), str(keys))


@pytest.mark.parametrize("field,value", [("sha", None), ("size", 1)])
def test_verify_refuses_a_signed_factory_manifest_with_a_wrong_hash_or_size(dfu_set, field, value):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    path = signed / (FNAME + ".factory.manifest.json")
    m = json.loads(json.loads(path.read_text())["manifest"])
    if field == "sha":
        m["image"]["sha256"] = "0" * 64
    else:
        m["image"]["size"] = value
    text = json.dumps(m, separators=(",", ":"))
    seed = signed.parent / "seed"
    h = resign(seed, signed, FNAME + ".factory.manifest.json", text)
    idx = json.load(open(signed / "update-set.json"))
    next(v for v in idx["variants"] if v["variant"] == "e")["factory_manifest_sha256"] = h
    json.dump(idx, open(signed / "update-set.json", "w"))
    with pytest.raises(SystemExit, match="factory manifest of e is not for the factory image"):
        rs.verify(str(signed), str(keys))


@pytest.mark.parametrize("change", [{"variant": "other"}, {"issued_at": 1}, {"version": "v1.19.0-mecon.0.2.1"}, {"hardware": "H2"}, {"role": "repeater"},
                                    {"kind": "app"}, {"build": "d" * 40}])
def test_verify_refuses_a_factory_manifest_that_differs_from_the_app_manifest_or_is_not_kind_factory(dfu_set, change):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    path = signed / (FNAME + ".factory.manifest.json")
    m = {**json.loads(json.loads(path.read_text())["manifest"]), **change}
    h = resign(signed.parent / "seed", signed, FNAME + ".factory.manifest.json", json.dumps(m, separators=(",", ":")))
    idx = json.load(open(signed / "update-set.json"))
    next(v for v in idx["variants"] if v["variant"] == "e")["factory_manifest_sha256"] = h
    json.dump(idx, open(signed / "update-set.json", "w"))
    with pytest.raises(SystemExit, match="is not its manifest with kind factory"):
        rs.verify(str(signed), str(keys))


def test_verify_refuses_a_factory_manifest_with_a_bad_signature_or_a_wrong_listed_hash_or_a_half_listing(dfu_set):
    images, signed, keys = dfu_set
    rs.index(str(images), "v0.2.0", str(signed))
    path = signed / (FNAME + ".factory.manifest.json")
    good = path.read_text()
    bad = json.loads(good)
    bad["manifest"] = bad["manifest"].replace('"issued_at":1790000000', '"issued_at":1790000001')
    path.write_text(json.dumps(bad))
    with pytest.raises(SystemExit, match="signature of e \\(factory\\) does not verify"):
        rs.verify(str(signed), str(keys))
    bad = json.loads(good)
    bad["manifest_sig"] = json.loads((signed / (FNAME + ".manifest.json")).read_text())["manifest_sig"]   # another manifest's signature
    path.write_text(json.dumps(bad))
    with pytest.raises(SystemExit, match="does not verify"):
        rs.verify(str(signed), str(keys))
    path.write_text(good)
    idx = json.load(open(signed / "update-set.json"))
    e = next(v for v in idx["variants"] if v["variant"] == "e")
    keep = e["factory_manifest_sha256"]
    e["factory_manifest_sha256"] = "0" * 64
    json.dump(idx, open(signed / "update-set.json", "w"))
    with pytest.raises(SystemExit, match="hash of the factory manifest of e is wrong"):
        rs.verify(str(signed), str(keys))
    del e["factory_manifest_sha256"]
    json.dump(idx, open(signed / "update-set.json", "w"))
    with pytest.raises(SystemExit, match="factory manifest only in part"):
        rs.verify(str(signed), str(keys))
    e["factory_manifest_sha256"] = keep
    json.dump(idx, open(signed / "update-set.json", "w"))
    rs.verify(str(signed), str(keys))
