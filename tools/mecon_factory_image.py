#!/usr/bin/env python3
"""An ESP32 build's full-flash ("factory") image: one file to write at offset 0 for a first flash or an erase-and-flash.

    mecon_factory_image.py <pio env> <out file>

Takes the env's flash images from PlatformIO (`pio project metadata`: the bootloader, the partition table, boot_app0, each
at its offset) and the app, .pio/build/<env>/firmware.bin, at the app0 offset of that build's partition table. Gaps are
0xFF, as erased flash reads. It ends with the app: the file system partition after it is not written, so a board's saved
settings survive a write that does not erase. The result is checked as the release index checks it
(tools/mecon_release_set.py factory_checked): the app0 bytes must be the app image exactly.

A factory image written to an erased board boots with the build's compiled radio default, the public preset.
"""
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mecon_release_set as rs  # noqa: E402


def merge(parts, app, app_offset):
    """parts: [(offset, bytes)]. Returns the image from 0 to the end of the app, gaps 0xFF; overlaps are refused."""
    out = bytearray(b"\xff" * (app_offset + len(app)))
    taken = []
    for off, data in sorted(parts + [(app_offset, app)]):
        if any(off < e and s < off + len(data) for s, e in taken):
            rs.fail("flash images overlap at 0x%x" % off)
        if off + len(data) > len(out):
            rs.fail("a flash image at 0x%x runs past the app" % off)
        out[off:off + len(data)] = data
        taken.append((off, off + len(data)))
    return bytes(out)


def main(argv):
    if len(argv) != 3:
        sys.exit(__doc__)
    env, out = argv[1], argv[2]
    meta = json.loads(subprocess.run(["pio", "project", "metadata", "-e", env, "--json-output"], check=True,
                                     capture_output=True, text=True).stdout)[env]
    images = meta.get("extra", {}).get("flash_images") or []
    if not images:
        rs.fail("%s lists no flash images: not an ESP32 build?" % env)
    parts = []
    for i in images:
        with open(i["path"], "rb") as f:
            parts.append((int(i["offset"], 16), f.read()))
    with open(os.path.join(".pio", "build", env, "firmware.bin"), "rb") as f:
        app = f.read()
    table = dict(parts).get(rs.PARTITION_TABLE)
    if table is None:
        rs.fail("%s has no partition table at 0x%x" % (env, rs.PARTITION_TABLE))
    probe = b"\xff" * rs.PARTITION_TABLE + table
    off = rs.app0_offset(probe, env)
    image = merge(parts, app, off)
    rs.factory_checked(image, app, env)
    with open(out, "wb") as f:
        f.write(image)
    print("%s: %d bytes, app at 0x%x" % (out, len(image), off))


if __name__ == "__main__":
    main(sys.argv)
