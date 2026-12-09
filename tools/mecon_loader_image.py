#!/usr/bin/env python3
"""Joins the nRF52 apply loader and a main image into one image for a USB install (docs/contract/LORA_UPDATES.md, "The nRF52
apply loader"; src/loader/nrf52/LdrLayout.h).

    mecon_loader_image.py join <loader .hex> <main .hex> <out .hex>
    mecon_loader_image.py package <loader .hex> <main .hex> <out prefix> [--sd-req 0x0123]

`package` makes a release's four files from one build of each:
  <prefix>.hex        the joined image
  <prefix>.zip        the bootloader's serial DFU package of it (adafruit-nrfutil genpkg, the platform's own arguments)
  <prefix>.uf2        the same for the bootloader's USB drive (bin/uf2conv, family 0xADA52840)
  <prefix>.stage.bin  main alone, self-described: the image a running image stages and the loader programs (LORA_UPDATES)
PlatformIO's own firmware.zip and firmware.uf2 of a main linked at 0x2C000 hold main alone, which a USB install would
write at 0x27000: never publish them (bin/loader_main_env.py removes them).

The loader must start at 0x27000 and end at or below 0x2C000. Main must start at 0x2C000, be a self-described image
(bin/mecon_image.py: the descriptor at +0x200 and the trailer at its length, whose SHA-256 and CRC check), and end at or below
the record page, 0xEA000. The gap between the two is filled with 0xFF. The joined .hex is what the bootloader's serial DFU
package and the UF2 are made from: the bootloader starts 0x27000, the loader.

Exit status 0 on success; on a refusal, 1 with the reason on stderr and no file written.
"""
import glob
import hashlib
import importlib.util
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("mecon_image", os.path.join(HERE, "..", "bin", "mecon_image.py"))
mi = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(mi)

LOADER_BASE = 0x27000
MAIN_BASE = 0x2C000
RECORD_PAGE = 0xEA000


class JoinError(Exception):
    pass


def self_described(image):
    """True when `image` (from its first byte) carries a descriptor and a trailer that check, as Ldr::selfDescribed() reads them."""
    if len(image) < mi.IMG_DESC_OFF + 8:
        return False
    magic, length = struct.unpack_from("<II", image, mi.IMG_DESC_OFF)
    if magic != mi.IMG_MAGIC or length % 4 or length + mi.IMG_TRAILER_LEN > len(image):
        return False
    t = image[length:length + mi.IMG_TRAILER_LEN]
    sha, end_magic, t_len, crc = struct.unpack_from("<32sIII", t, 0)
    return (end_magic == mi.IMG_END_MAGIC and t_len == length and crc == mi.crc32(t[:40])
            and sha == hashlib.sha256(image[:length]).digest())


def join(loader_hex, main_hex):
    """The joined hex text, and (loader length, main length)."""
    lb, loader, lkeep = mi.read_hex(loader_hex)
    mb, main, _ = mi.read_hex(main_hex)
    if lb != LOADER_BASE:
        raise JoinError("the loader starts at 0x%x, not 0x%x" % (lb, LOADER_BASE))
    if lb + len(loader) > MAIN_BASE:
        raise JoinError("the loader ends at 0x%x, past 0x%x" % (lb + len(loader), MAIN_BASE))
    if mb != MAIN_BASE:
        raise JoinError("main starts at 0x%x, not 0x%x" % (mb, MAIN_BASE))
    if mb + len(main) > RECORD_PAGE:
        raise JoinError("main ends at 0x%x, past the record page 0x%x" % (mb + len(main), RECORD_PAGE))
    if not self_described(main):
        raise JoinError("main is not a self-described image (bin/mecon_image.py)")
    gap = b"\xFF" * (MAIN_BASE - LOADER_BASE - len(loader))
    return mi.write_hex(LOADER_BASE, loader + gap + main, lkeep), (len(loader), len(main))


def nrfutil():
    """The adafruit-nrfutil the nordicnrf52 platform installs (PlatformIO's tool-adafruit-nrfutil package)."""
    home = os.environ.get("PLATFORMIO_CORE_DIR", os.path.join(os.path.expanduser("~"), ".platformio"))
    found = sorted(glob.glob(os.path.join(home, "packages", "tool-adafruit-nrfutil*", "adafruit-nrfutil.py")))
    if not found:
        raise JoinError("no adafruit-nrfutil under %s/packages (build an nRF52 env first)" % home)
    return found[0]


def package(loader_hex, main_hex, prefix, sd_req="0x0123"):
    """Writes the four files of `package`; returns their paths."""
    text, _ = join(loader_hex, main_hex)
    _, main, _ = mi.read_hex(main_hex)
    out = {k: prefix + k for k in (".hex", ".zip", ".uf2", ".stage.bin")}
    with open(out[".hex"], "w") as f:
        f.write(text)
    with open(out[".stage.bin"], "wb") as f:
        f.write(bytes(main))
    tool = nrfutil()
    pp = os.path.join(os.path.dirname(tool), "site-packages")
    env = dict(os.environ, PYTHONPATH=pp + os.pathsep + os.environ.get("PYTHONPATH", ""))
    with tempfile.TemporaryDirectory() as d:   # the package names its image after the .hex: firmware.bin, as PlatformIO's
        hexf = os.path.join(d, "firmware.hex")
        shutil.copyfile(out[".hex"], hexf)
        subprocess.run([sys.executable, tool, "dfu", "genpkg", "--dev-type", "0x0052", "--sd-req", sd_req, "--application",
                        hexf, out[".zip"]], check=True, env=env, stdout=subprocess.DEVNULL)
    subprocess.run([sys.executable, os.path.join(HERE, "..", "bin", "uf2conv", "uf2conv.py"), "-c", "-f", "0xADA52840",
                    "-o", out[".uf2"], out[".hex"]], check=True, stdout=subprocess.DEVNULL)
    return out


def main(argv):
    if len(argv) in (5, 7) and argv[1] == "package":
        sd_req = argv[6] if len(argv) == 7 and argv[5] == "--sd-req" else "0x0123"
        if len(argv) == 7 and argv[5] != "--sd-req":
            sys.stderr.write(__doc__)
            return 2
        try:
            with open(argv[2]) as f:
                loader_hex = f.read()
            with open(argv[3]) as f:
                main_hex = f.read()
            out = package(loader_hex, main_hex, argv[4], sd_req)
        except (JoinError, mi.ImageError, subprocess.CalledProcessError) as e:
            sys.stderr.write("mecon_loader_image: %s\n" % e)
            return 1
        print("mecon_loader_image: " + ", ".join(sorted(out.values())))
        return 0
    if len(argv) != 5 or argv[1] != "join":
        sys.stderr.write(__doc__)
        return 2
    try:
        with open(argv[2]) as f:
            loader_hex = f.read()
        with open(argv[3]) as f:
            main_hex = f.read()
        text, (ln, mn) = join(loader_hex, main_hex)
    except (JoinError, mi.ImageError) as e:
        sys.stderr.write("mecon_loader_image: %s\n" % e)
        return 1
    with open(argv[4], "w") as f:
        f.write(text)
    print("mecon_loader_image: loader %d bytes at 0x%x, main %d bytes at 0x%x" % (ln, LOADER_BASE, mn, MAIN_BASE))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
