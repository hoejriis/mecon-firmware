#!/usr/bin/env python3
"""A release's update set (docs/contract/UPDATES.md section 3.1). Holds no key: mecon_release_key.py signs what this writes.

    mecon_release_set.py manifests <images dir> <tag> <commit> <key_id> <issued_at> <out dir>
        One <variant>-<version>.manifest.txt per variant in ci/release-variants.json, for the image of that name in
        <images dir>: <variant>.bin for kind app, <variant>.zip for kind bootloader-dfu. A missing image is an error.
        A kind app variant (an ESP32 image, which takes an update over LoRa) also gets <variant>-<version>.deflate.manifest.txt:
        the same manifest with image.encoding "deflate" and the transfer_size of the image's deflate transfer
        (docs/contract/LORA_UPDATES.md section 6), made here with tools/mecon_lora_bulk.py and checked to inflate to the image.
        A kind app variant also gets <variant>-<version>.factory.manifest.txt: the same manifest with kind "factory" and the
        image of <images dir>/<variant>.factory.bin (its full-flash image, checked to hold the app image at app0). No encoding
        or transfer_size: a factory image is flashed by cable, never staged or sent over LoRa.
        A variant with a `loader` (the nRF52 apply loader below main) also gets <variant>-<version>.stage.manifest.txt and
        <variant>-<version>.stage.deflate.manifest.txt: kind app, for <images dir>/<variant>.stage.bin, main alone, the image a
        running image stages and the loader programs (LORA_UPDATES.md, "The nRF52 apply loader").

    mecon_release_set.py index <images dir> <tag> <signed dir>
        Writes <signed dir>/update-set.json from the signed manifests there, and copies each image in under its asset name.
        For a kind app variant it makes the deflate transfer again, refuses it unless it is the signed deflate manifest's
        transfer_size and inflates to the image's digest, and writes it as <variant>-<version>.deflate; the entry lists it and
        the deflate manifest beside the raw ones.
        A kind app variant also needs <images dir>/<variant>.factory.bin, its full-flash image (tools/mecon_factory_image.py):
        refused unless the app image at its own partition table's app0 is exactly the variant's image; it is copied in as
        <variant>-<version>.factory.bin and the entry lists its asset, hash and size. If the signed set holds the factory manifest
        (<variant>-<version>.factory.manifest.json) the entry also lists factory_manifest and factory_manifest_sha256, after
        the index checks the manifest is for that factory image.
        A bootloader-dfu variant also needs <images dir>/<variant>.uf2, the same application for the bootloader's USB drive. It
        is decoded and compared with the firmware.bin of that variant's zip, and refused unless they agree; it is copied in as
        <variant>-<version>.uf2 and the entry records its asset, hash and base address.
        A variant with a `loader` gets a `stage` object in its entry: the stage manifest, image and deflate transfer, as a
        kind app entry lists its own; the stage image is refused unless it is main within the zip's firmware.bin.

    mecon_release_set.py verify <signed dir>
        Checks every entry of the index: its signature against a production key in docs/contract/release-keys.json, and its
        image and manifest hashes, a kind app entry's factory image (its hash, and the signed image at its app0), and for a listed recovery UF2 its hash and that it decodes to its zip's firmware.bin. A kind
        app entry must list a deflate manifest and transfer: the manifest's signature, that it is the raw manifest but for
        image.encoding and image.transfer_size, and that the transfer is that size and inflates to the image's digest. A listed factory manifest (optional: older releases have none) must
        verify against a production key, have kind factory, an image of size and sha256 only, the factory image's size and sha256,
        and be the app manifest in every other field but issued_at; an entry listing only one of its two fields is refused.
        A variant with a `loader` must list its stage, checked the same way, and its stage image must be main within the
        zip's firmware.bin, at the offset of main above the loader.
        A test key does not pass.
"""
import hashlib
import json
import os
import shutil
import struct
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mecon_lora_bulk as bulk  # noqa: E402  (standard library only, as this tool is)

UPSTREAM = "v1.19.0"     # MECON_UPSTREAM_BASE (src/helpers/MeconVersion.h)
INTERFACE = "1.0"
# What every image of this release was built with (src/helpers/updates/UpdService.h and UpdFloor.h). A build that changes one
# of these changes it here in the same commit.
LAYOUT, DATA_FORMAT, SECURITY_VERSION, HARDWARE_REV = 1, 1, 1, "1"
MIN_FROM = UPSTREAM + "-mecon.0.0.0"


def fail(msg):
    sys.exit("mecon_release_set: " + msg)


def variants():
    with open(os.path.join(ROOT, "ci", "release-variants.json")) as f:
        return json.load(f)["variants"]


def version_of(tag):
    if not tag.startswith("v") or not all(p.isdigit() for p in tag[1:].split(".")) or len(tag[1:].split(".")) != 3:
        fail("a release tag is vX.Y.Z: %r" % tag)
    return "%s-mecon.%s" % (UPSTREAM, tag[1:])


def image_name(v):
    return v["variant"] + (".zip" if v["kind"] == "bootloader-dfu" else ".bin")


def read_image(images, v):
    path = os.path.join(images, image_name(v))
    if not os.path.isfile(path):
        fail("no image for %s: %s" % (v["variant"], path))
    with open(path, "rb") as f:
        return f.read()


UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30
UF2_FAMILY_NRF52840 = 0xADA52840
UF2_FLAG_FAMILY = 0x2000


def uf2_decode(data, what):
    """(family, base address, payload) of a UF2 file. Refuses a malformed block, a mixed family and a gap or overlap in the addresses."""
    if not data or len(data) % 512:
        fail("%s is not a whole number of 512-byte UF2 blocks" % what)
    family = base = None
    payload = bytearray()
    count = len(data) // 512
    for i in range(count):
        b = data[i * 512:(i + 1) * 512]
        m0, m1, flags, addr, size, no, total, fam = struct.unpack_from("<8I", b, 0)
        if m0 != UF2_MAGIC0 or m1 != UF2_MAGIC1 or struct.unpack_from("<I", b, 508)[0] != UF2_MAGIC_END:
            fail("%s: block %d has bad magic numbers" % (what, i))
        if flags != UF2_FLAG_FAMILY or size == 0 or size > 476 or no != i or total != count:
            fail("%s: block %d has flags, size or numbering that are not a family-tagged sequential UF2" % (what, i))
        if i == 0:
            family, base = fam, addr
        elif fam != family:
            fail("%s: block %d changes the family" % (what, i))
        elif addr != base + len(payload):
            fail("%s: block %d is at 0x%x, not contiguous (expected 0x%x)" % (what, i, addr, base + len(payload)))
        payload += b[32:32 + size]
    return family, base, bytes(payload)


def uf2_checked(uf2, zip_bytes, what):
    """The UF2's base address, once it is shown to be the application of that DFU zip (nrfutil's firmware.bin) for the nRF52840."""
    import io
    family, base, payload = uf2_decode(uf2, what)
    if family != UF2_FAMILY_NRF52840:
        fail("%s has family 0x%08x, not 0x%08x" % (what, family, UF2_FAMILY_NRF52840))
    try:
        with zipfile.ZipFile(io.BytesIO(zip_bytes)) as z:
            fw = z.read("firmware.bin")
    except (zipfile.BadZipFile, KeyError):
        fail("the DFU zip for %s has no firmware.bin" % what)
    # The converter pads the last block to 256 bytes with 0xFF, the erased state of flash (0x00 is accepted too); nothing else may differ.
    pad = payload[len(fw):]
    if payload[:len(fw)] != fw or len(pad) >= 256 or set(pad) not in (set(), {0xFF}, {0x00}):
        fail("%s is not the firmware.bin of its signed zip" % what)
    return base


# Main above the nRF52 apply loader (src/loader/nrf52/LdrLayout.h): its offset in the application the bootloader installs.
LOADER_BASE, MAIN_BASE = 0x27000, 0x2C000


def stage_of(v):
    """The stage variant of a variant with a loader: kind app, over main alone; None for any other variant."""
    return {**v, "kind": "app"} if v.get("loader") else None


def read_stage(images, v):
    path = os.path.join(images, v["variant"] + ".stage.bin")
    if not os.path.isfile(path):
        fail("no stage image for %s: %s" % (v["variant"], path))
    with open(path, "rb") as f:
        return f.read()


def stage_in_zip(stage, zip_bytes, what):
    """Refuses a stage image that is not main within the DFU zip's firmware.bin (the loader and main joined)."""
    import io
    try:
        with zipfile.ZipFile(io.BytesIO(zip_bytes)) as z:
            fw = z.read("firmware.bin")
    except (zipfile.BadZipFile, KeyError):
        fail("the DFU zip for %s has no firmware.bin" % what)
    off = MAIN_BASE - LOADER_BASE
    if not stage or fw[off:off + len(stage)] != stage or len(fw) != off + len(stage):
        fail("the stage image of %s is not main within its signed zip" % what)


# An ESP32 build's full-flash image: the build's bootloader, partition table and boot_app0, with the app at its app0 offset,
# written at 0 for a first flash or an erase-and-flash (UPDATES.md section 3). Not covered by a signature itself: the bytes
# at app0 must be the signed app image, so a check here stands in for one.
PARTITION_TABLE = 0x8000
PART_MAGIC = b"\xaa\x50"


def app0_offset(factory, what):
    """The offset of the first OTA app slot (subtype ota_0, else factory) in the image's own partition table."""
    table, found = factory[PARTITION_TABLE:PARTITION_TABLE + 0xc00], {}
    for i in range(0, len(table), 32):
        e = table[i:i + 32]
        if e[:2] != PART_MAGIC:
            break
        if e[2] == 0:   # type app
            found.setdefault(e[3], struct.unpack_from("<I", e, 4)[0])
    off = found.get(0x10, found.get(0x00))
    if off is None:
        fail("the factory image of %s has no partition table with an app slot at 0x%x" % (what, PARTITION_TABLE))
    return off


def factory_checked(factory, image, what):
    """Refuses a factory image unless it starts with a bootloader and holds exactly the signed app image at app0, with
    nothing after it. Returns the app0 offset."""
    if factory[:1] != b"\xe9":
        fail("the factory image of %s does not start with an ESP32 image" % what)
    off = app0_offset(factory, what)
    if len(factory) != off + len(image) or factory[off:] != image:
        fail("the factory image of %s does not hold the signed app image at app0 (0x%x)" % (what, off))
    return off


def read_factory(images, v):
    path = os.path.join(images, v["variant"] + ".factory.bin")
    if not os.path.isfile(path):
        fail("no factory image for %s: %s" % (v["variant"], path))
    with open(path, "rb") as f:
        return f.read()


def same_but_factory(app_text, factory_text):
    """The factory manifest's fields, once it is shown to be a plain factory manifest (kind "factory", image of size and
    sha256 only) and the app manifest in everything but the image, the kind and the issue time; None otherwise."""
    app, f = json.loads(app_text), json.loads(factory_text)
    if f.get("kind") != "factory" or not isinstance(f.get("image"), dict) or sorted(f["image"]) != ["sha256", "size"]:
        return None
    if {**f, "image": None, "kind": None, "issued_at": None} != {**app, "image": None, "kind": None, "issued_at": None}:
        return None
    return f


def has_deflate(v):
    """An ESP32 image (kind app) takes an update over LoRa (src/helpers/updates/UpdFeatures.h), so its variant gets a deflate
    manifest and transfer too. An nRF52 package (bootloader-dfu) never travels over LoRa."""
    return v["kind"] == "app"


def check_transfer(transfer, image_size, image_sha256, what):
    """Refuses a deflate transfer that a target would not take (LORA_UPDATES.md section 6) or that inflates to another image."""
    try:
        out, _ = bulk.inflate_transfer(image_size, transfer)
    except ValueError as e:
        fail("the deflate transfer of %s is not one a target takes: %s" % (what, e))
    if hashlib.sha256(out).hexdigest() != image_sha256:
        fail("the deflate transfer of %s does not inflate to the image's digest" % what)


def deflate_transfer(image, what):
    """The image's deflate transfer, checked to inflate to it."""
    transfer = bulk.deflate_transfer(image)
    check_transfer(transfer, len(image), hashlib.sha256(image).hexdigest(), what)
    return transfer


def manifest_text(v, image, version, commit, key_id, issued_at, transfer=None, kind=None):
    """The manifest of an image; with `transfer`, the one that names its deflate transfer; with `kind`, one of that kind
    ("factory": the full-flash image, which no running image stages)."""
    m = {"v": 1, "key_id": key_id, "line": "public", "version": version, "build": commit, "upstream": UPSTREAM, "interface": INTERFACE,
         "hardware": v["hardware"], "hardware_rev": [HARDWARE_REV], "role": v["role"], "variant": v["variant"], "layout": LAYOUT,
         "bootloader_min": None, "data_format": DATA_FORMAT, "security_version": SECURITY_VERSION,
         "image": {"size": len(image), "sha256": hashlib.sha256(image).hexdigest()}, "kind": kind or v["kind"], "min_from": MIN_FROM,
         "downgrade": False, "issued_at": issued_at}
    if transfer is not None:
        m["image"].update({"encoding": "deflate", "transfer_size": len(transfer)})
    text = json.dumps(m, separators=(",", ":"))
    if len(text) > 640:
        fail("the manifest of %s is %d bytes, over the 640 of UPDATES.md section 4" % (v["variant"], len(text)))
    return text


def manifests(images, tag, commit, key_id, issued_at, out):
    version = version_of(tag)
    os.makedirs(out, exist_ok=True)
    for v in variants():
        image = read_image(images, v)
        name = "%s-%s" % (v["variant"], version)
        with open(os.path.join(out, name + ".manifest.txt"), "w") as f:
            f.write(manifest_text(v, image, version, commit, key_id, int(issued_at)))
        if has_deflate(v):
            transfer = deflate_transfer(image, v["variant"])
            with open(os.path.join(out, name + ".deflate.manifest.txt"), "w") as f:
                f.write(manifest_text(v, image, version, commit, key_id, int(issued_at), transfer))
        if v["kind"] == "app":
            factory = read_factory(images, v)
            factory_checked(factory, image, v["variant"])
            with open(os.path.join(out, name + ".factory.manifest.txt"), "w") as f:
                f.write(manifest_text(v, factory, version, commit, key_id, int(issued_at), kind="factory"))
        sv = stage_of(v)
        if sv:
            stage = read_stage(images, v)
            stage_in_zip(stage, image, v["variant"])
            transfer = deflate_transfer(stage, v["variant"] + " (stage)")
            with open(os.path.join(out, name + ".stage.manifest.txt"), "w") as f:
                f.write(manifest_text(sv, stage, version, commit, key_id, int(issued_at)))
            with open(os.path.join(out, name + ".stage.deflate.manifest.txt"), "w") as f:
                f.write(manifest_text(sv, stage, version, commit, key_id, int(issued_at), transfer))


def same_but_encoding(raw_text, deflate_text):
    """The deflate manifest's fields, once it is shown to be the raw manifest with only image.encoding "deflate" and
    image.transfer_size added; None otherwise."""
    raw, d = json.loads(raw_text), json.loads(deflate_text)
    img = dict(d.get("image") or {})
    if img.pop("encoding", None) != "deflate" or not isinstance(img.pop("transfer_size", None), int):
        return None
    if {**d, "image": img} != raw:
        return None
    return d


def deflate_listing(signed, name, text, image, what):
    """Checks the signed <name>.deflate.manifest.json against the raw manifest `text`, writes <name>.deflate, and returns
    the index fields that list them."""
    with open(os.path.join(signed, name + ".deflate.manifest.json"), "rb") as f:
        dtext = json.loads(f.read())["manifest"]
    d = same_but_encoding(text, dtext)
    if d is None:
        fail("the signed deflate manifest of %s is not its raw manifest with a deflate transfer" % what)
    transfer = deflate_transfer(image, what)
    if len(transfer) != d["image"]["transfer_size"]:
        fail("the deflate transfer of %s is %d bytes, not the signed manifest's transfer_size %d"
             % (what, len(transfer), d["image"]["transfer_size"]))
    with open(os.path.join(signed, name + ".deflate"), "wb") as f:
        f.write(transfer)
    return {"deflate_manifest": name + ".deflate.manifest.json",
            "deflate_manifest_sha256": hashlib.sha256(dtext.encode()).hexdigest(),
            "deflate_transfer": name + ".deflate", "deflate_transfer_sha256": hashlib.sha256(transfer).hexdigest(),
            "deflate_transfer_size": len(transfer)}


def index(images, tag, signed):
    version = version_of(tag)
    entries = []
    for v in variants():
        image = read_image(images, v)
        name = "%s-%s" % (v["variant"], version)
        with open(os.path.join(signed, name + ".manifest.json"), "rb") as f:
            raw = f.read()
        text = json.loads(raw)["manifest"]
        m = json.loads(text)
        if m["image"]["sha256"] != hashlib.sha256(image).hexdigest() or m["variant"] != v["variant"] or m["version"] != version:
            fail("the signed manifest of %s is not for this image" % v["variant"])
        asset = name + image_name(v)[len(v["variant"]):]
        shutil.copyfile(os.path.join(images, image_name(v)), os.path.join(signed, asset))
        extra = {}
        if v["kind"] == "bootloader-dfu":
            uf2_path = os.path.join(images, v["variant"] + ".uf2")
            if not os.path.isfile(uf2_path):
                fail("no recovery UF2 for %s: %s" % (v["variant"], uf2_path))
            with open(uf2_path, "rb") as f:
                uf2 = f.read()
            base = uf2_checked(uf2, image, v["variant"] + ".uf2")
            uf2_asset = name + ".uf2"
            with open(os.path.join(signed, uf2_asset), "wb") as f:
                f.write(uf2)
            extra = {"recovery_uf2": uf2_asset, "recovery_uf2_sha256": hashlib.sha256(uf2).hexdigest(), "recovery_uf2_base": "0x%x" % base}
        if has_deflate(v):
            extra = deflate_listing(signed, name, text, image, v["variant"])
        if v["kind"] == "app":
            fpath = os.path.join(images, v["variant"] + ".factory.bin")
            if not os.path.isfile(fpath):
                fail("no factory image for %s: %s" % (v["variant"], fpath))
            with open(fpath, "rb") as f:
                factory = f.read()
            factory_checked(factory, image, v["variant"])
            with open(os.path.join(signed, name + ".factory.bin"), "wb") as f:
                f.write(factory)
            extra.update({"factory": name + ".factory.bin", "factory_sha256": hashlib.sha256(factory).hexdigest(),
                          "factory_size": len(factory)})
            fm_path = os.path.join(signed, name + ".factory.manifest.json")
            # a new set signs every factory image: a missing manifest is refused here, so no release ships a factory
            # image without one (a reader treats a set without it, from before this, as having no signed factory image)
            if not os.path.isfile(fm_path):
                fail("no signed factory manifest for %s" % v["variant"])
            with open(fm_path, "rb") as f:
                ftext = json.loads(f.read())["manifest"]
            fm = same_but_factory(text, ftext)
            if (fm is None or fm["image"]["sha256"] != hashlib.sha256(factory).hexdigest()
                    or fm["image"]["size"] != len(factory)):
                fail("the signed factory manifest of %s is not for its factory image" % v["variant"])
            extra.update({"factory_manifest": name + ".factory.manifest.json",
                          "factory_manifest_sha256": hashlib.sha256(ftext.encode()).hexdigest()})
        sv = stage_of(v)
        if sv:
            stage = read_stage(images, v)
            stage_in_zip(stage, image, v["variant"])
            sname = name + ".stage"
            with open(os.path.join(signed, sname + ".manifest.json"), "rb") as f:
                stext = json.loads(f.read())["manifest"]
            sm = json.loads(stext)
            if (sm["image"]["sha256"] != hashlib.sha256(stage).hexdigest() or sm["variant"] != v["variant"]
                    or sm["version"] != version or sm["kind"] != "app"):
                fail("the signed stage manifest of %s is not for its stage image" % v["variant"])
            shutil.copyfile(os.path.join(images, v["variant"] + ".stage.bin"), os.path.join(signed, sname + ".bin"))
            extra["stage"] = {"manifest": sname + ".manifest.json", "manifest_sha256": hashlib.sha256(stext.encode()).hexdigest(),
                              "image": sname + ".bin", "image_sha256": sm["image"]["sha256"], "image_size": len(stage),
                              **deflate_listing(signed, sname, stext, stage, v["variant"] + " (stage)")}
        entries.append({"variant": v["variant"], "hardware": v["hardware"], "role": v["role"], "kind": v["kind"], "manifest": name + ".manifest.json",
                        "image": asset, "image_sha256": m["image"]["sha256"], "image_size": len(image),
                        "manifest_sha256": hashlib.sha256(text.encode()).hexdigest(), **extra})
    with open(os.path.join(signed, "update-set.json"), "w") as f:
        json.dump({"set": 1, "line": "public", "version": version, "variants": entries}, f, indent=1)


def verify(signed, keys_file=os.path.join(ROOT, "docs", "contract", "release-keys.json")):
    # Here, not at the top: the other commands run where only the signing tool's own dependencies are promised.
    import base64
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
    with open(keys_file) as f:
        keys = {k["key_id"]: k for k in json.load(f)["keys"] if k["use"] == "production"}
    with open(os.path.join(signed, "update-set.json")) as f:
        entries = json.load(f)["variants"]
    if len(entries) != len(variants()):
        fail("the index lists %d variants, not %d" % (len(entries), len(variants())))

    def signed_text(path, what):
        with open(os.path.join(signed, path)) as f:
            asset = json.load(f)
        text = asset["manifest"].encode()
        kid = json.loads(text)["key_id"]
        if kid not in keys:
            fail("%s is signed by %s, not a production key" % (what, kid))
        try:
            Ed25519PublicKey.from_public_bytes(bytes.fromhex(keys[kid]["public_key"])).verify(
                base64.b64decode(asset["manifest_sig"]), b"MECON-RELEASE-v1\x00" + text)
        except InvalidSignature:
            fail("the signature of %s does not verify" % what)
        return text

    def check_deflate(e, text, what):
        """A listing's deflate manifest and transfer (the entry's own, or its stage's) against its raw manifest `text`."""
        if not all(k in e for k in deflate_keys):
            fail("%s lists its deflate transfer only in part" % what)
        dtext = signed_text(e["deflate_manifest"], what + " (deflate)")
        if hashlib.sha256(dtext).hexdigest() != e["deflate_manifest_sha256"]:
            fail("the index's hash of the deflate manifest of %s is wrong" % what)
        d = same_but_encoding(text.decode(), dtext.decode())
        if d is None:
            fail("the deflate manifest of %s is not its raw manifest with a deflate transfer" % what)
        with open(os.path.join(signed, e["deflate_transfer"]), "rb") as f:
            transfer = f.read()
        if hashlib.sha256(transfer).hexdigest() != e["deflate_transfer_sha256"]:
            fail("the deflate transfer of %s is not the one listed" % what)
        if not len(transfer) == e["deflate_transfer_size"] == d["image"]["transfer_size"]:
            fail("the deflate transfer of %s is not the signed manifest's transfer_size" % what)
        check_transfer(transfer, d["image"]["size"], d["image"]["sha256"], what)

    deflate_keys = ("deflate_manifest", "deflate_manifest_sha256", "deflate_transfer", "deflate_transfer_sha256", "deflate_transfer_size")
    by_variant = {v["variant"]: v for v in variants()}
    deflated = factory_manifests = 0
    for e in entries:
        text = signed_text(e["manifest"], e["variant"])
        if sorted(json.loads(text)["image"]) != ["sha256", "size"]:
            fail("the manifest of %s names how LoRa carries it: a running image before image.encoding refuses it" % e["variant"])
        with open(os.path.join(signed, e["image"]), "rb") as f:
            image = f.read()
        if hashlib.sha256(image).hexdigest() != e["image_sha256"] or json.loads(text)["image"]["sha256"] != e["image_sha256"]:
            fail("the image of %s is not the one signed" % e["variant"])
        if hashlib.sha256(text).hexdigest() != e["manifest_sha256"]:
            fail("the index's hash of the manifest of %s is wrong" % e["variant"])
        if (e["kind"] == "app") != any(k in e for k in deflate_keys):
            fail("%s lists %s deflate manifest and transfer" % (e["variant"], "no" if e["kind"] == "app" else "a"))
        if e["kind"] == "app":
            check_deflate(e, text, e["variant"])
            deflated += 1
        loader = bool(by_variant.get(e["variant"], {}).get("loader"))
        if loader != ("stage" in e):
            fail("%s lists %s stage" % (e["variant"], "no" if loader else "a"))
        if loader:
            st = e["stage"]
            what = e["variant"] + " (stage)"
            stext = signed_text(st["manifest"], what)
            sm = json.loads(stext)
            if sorted(sm["image"]) != ["sha256", "size"] or sm["kind"] != "app" or sm["variant"] != e["variant"]:
                fail("the stage manifest of %s is not a plain kind app manifest of the variant" % e["variant"])
            if {**sm, "image": None, "kind": None, "issued_at": None} != {**json.loads(text), "image": None, "kind": None, "issued_at": None}:
                fail("the stage manifest of %s differs from its manifest in more than the image and the kind" % e["variant"])
            if hashlib.sha256(stext).hexdigest() != st["manifest_sha256"]:
                fail("the index's hash of the stage manifest of %s is wrong" % e["variant"])
            with open(os.path.join(signed, st["image"]), "rb") as f:
                stage = f.read()
            if not hashlib.sha256(stage).hexdigest() == st["image_sha256"] == sm["image"]["sha256"] or len(stage) != st["image_size"]:
                fail("the stage image of %s is not the one signed" % e["variant"])
            stage_in_zip(stage, image, e["variant"])
            check_deflate(st, stext, what)
            deflated += 1
        if (e["kind"] == "app") != ("factory" in e):
            fail("%s lists %s factory image" % (e["variant"], "no" if e["kind"] == "app" else "a"))
        if "factory" in e:
            with open(os.path.join(signed, e["factory"]), "rb") as f:
                factory = f.read()
            if hashlib.sha256(factory).hexdigest() != e["factory_sha256"] or len(factory) != e["factory_size"]:
                fail("the factory image of %s is not the one listed" % e["variant"])
            factory_checked(factory, image, e["variant"])
            if ("factory_manifest" in e) != ("factory_manifest_sha256" in e):
                fail("%s lists its factory manifest only in part" % e["variant"])
            if "factory_manifest" in e:
                ftext = signed_text(e["factory_manifest"], e["variant"] + " (factory)")
                if hashlib.sha256(ftext).hexdigest() != e["factory_manifest_sha256"]:
                    fail("the index's hash of the factory manifest of %s is wrong" % e["variant"])
                fm = same_but_factory(text.decode(), ftext.decode())
                if fm is None:
                    fail("the factory manifest of %s is not its manifest with kind factory and the factory image" % e["variant"])
                if fm["image"]["sha256"] != hashlib.sha256(factory).hexdigest() or fm["image"]["size"] != len(factory):
                    fail("the factory manifest of %s is not for the factory image" % e["variant"])
                factory_manifests += 1
        if e["kind"] == "bootloader-dfu" and "recovery_uf2" not in e:
            fail("%s lists no recovery UF2" % e["variant"])
        if "recovery_uf2" in e:
            with open(os.path.join(signed, e["recovery_uf2"]), "rb") as f:
                uf2 = f.read()
            if hashlib.sha256(uf2).hexdigest() != e["recovery_uf2_sha256"]:
                fail("the recovery UF2 of %s is not the one listed" % e["variant"])
            if "0x%x" % uf2_checked(uf2, image, e["recovery_uf2"]) != e["recovery_uf2_base"]:
                fail("the recovery UF2 of %s is at another address than listed" % e["variant"])
    print("%d variants verified, %d with a deflate transfer, %d with a factory manifest" % (len(entries), deflated, factory_manifests))


def main(argv):
    if len(argv) == 8 and argv[1] == "manifests":
        manifests(*argv[2:])
    elif len(argv) == 5 and argv[1] == "index":
        index(*argv[2:])
    elif len(argv) == 3 and argv[1] == "verify":
        verify(argv[2])
    else:
        fail(__doc__)


if __name__ == "__main__":
    main(sys.argv)
