#!/usr/bin/env python3
"""Joins the nRF52 apply loader and a main image into one image (docs/contract/LORA_UPDATES.md, "The nRF52 apply loader").

A PlatformIO post-build script for an env in the loader layout (custom_loader_env names the loader's env). Once the main
image's .hex is built and made self-described (bin/mecon_image.py, which runs first), and before the DFU package and the
UF2 are made from it, this builds the loader's env, checks both images against the layout, and writes one image into the
.hex from the loader's first byte:

    0x27000  the loader (at most 8 KB), then 0xFF up to
    0x29000  the main image, self-described, ending below the loader's record page (0xEA000)

So the .hex, the package's firmware.bin and the UF2 all carry loader plus main, and one serial DFU installs the layout.
The bootloader writes a serial DFU's image from 0x27000 whatever the .hex said, which is why a main image linked at
0x29000 must never be packaged alone: the build fails instead of making one. The addresses are those of
src/helpers/updates/UpdLoaderBoot.h.
"""
import hashlib
import importlib.util
import os
import struct
import subprocess
import sys

LOADER_START = 0x27000
LOADER_MAX = 0x2000
MAIN_START = LOADER_START + LOADER_MAX
RECORD_PAGE = 0xEA000
LOADER_RAM = (0x2003A000, 0x20040000)   # boards/apply_loader_s140_v7.ld

try:
    _HERE = os.path.dirname(os.path.abspath(__file__))
except NameError:   # PlatformIO's SCons runs the script without __file__
    Import("env")  # noqa: F821
    _HERE = os.path.join(env.subst("$PROJECT_DIR"), "bin")  # noqa: F821
_spec = importlib.util.spec_from_file_location("mecon_image", os.path.join(_HERE, "mecon_image.py"))
mi = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(mi)
ImageError = mi.ImageError


def check_loader(base, image):
    """The loader's hex: from LOADER_START, at most LOADER_MAX bytes, a stack pointer in its RAM window and a reset handler
    inside itself, in Thumb state."""
    if base != LOADER_START:
        raise ImageError("the loader starts at 0x%x, not at 0x%x" % (base, LOADER_START))
    if len(image) > LOADER_MAX:
        raise ImageError("the loader is %d bytes, over its %d-byte room below 0x%x" % (len(image), LOADER_MAX, MAIN_START))
    if len(image) < 8:
        raise ImageError("the loader is %d bytes, too short for a vector table" % len(image))
    sp, reset = struct.unpack_from("<II", image, 0)
    if sp & 3 or not LOADER_RAM[0] < sp <= LOADER_RAM[1]:
        raise ImageError("the loader's stack pointer 0x%08x is outside its RAM window" % sp)
    if not reset & 1 or not LOADER_START <= (reset & ~1) < LOADER_START + len(image):
        raise ImageError("the loader's reset handler 0x%08x is not inside it in Thumb state" % reset)


def check_main(base, image):
    """The main image: from MAIN_START, self-described (descriptor and trailer as UpdLoader.h's selfDescribed() reads
    them, the hash included), ending below the record page."""
    if base != MAIN_START:
        raise ImageError("the main image starts at 0x%x, not at 0x%x above the loader" % (base, MAIN_START))
    if MAIN_START + len(image) > RECORD_PAGE:
        raise ImageError("the main image runs to 0x%x, over the loader's record page 0x%x" % (MAIN_START + len(image), RECORD_PAGE))
    if len(image) < mi.IMG_DESC_OFF + 8:
        raise ImageError("the main image is too short for its descriptor")
    magic, length = struct.unpack_from("<II", image, mi.IMG_DESC_OFF)
    if magic != mi.IMG_MAGIC or length == mi.LENGTH_UNSET:
        raise ImageError("the main image is not self-described (run bin/mecon_image.py first)")
    if length + mi.IMG_TRAILER_LEN != len(image):
        raise ImageError("the main image's trailer is not its last 48 bytes")
    t = image[length:]
    tm, tl, tc = struct.unpack_from("<III", t, 32)
    if tm != mi.IMG_END_MAGIC or tl != length or tc != mi.crc32(t[:40]) or t[:32] != hashlib.sha256(image[:length]).digest():
        raise ImageError("the main image's trailer does not check")


def join(loader_base, loader, main_base, main):
    """(base, bytes) of the joined image: the loader, 0xFF up to the main image, the main image."""
    check_loader(loader_base, loader)
    check_main(main_base, main)
    return LOADER_START, bytes(loader) + b"\xFF" * (MAIN_START - LOADER_START - len(loader)) + bytes(main)


def join_hex(loader_hex, main_hex):
    """The joined .hex text, and (loader bytes, joined bytes)."""
    lb, limg, _ = mi.read_hex(loader_hex)
    mb, mimg, keep = mi.read_hex(main_hex)
    base, out = join(lb, limg, mb, mimg)
    return mi.write_hex(base, out, keep), len(limg), len(out)


def _scons(env):
    hex_path = env.subst("$BUILD_DIR/${PROGNAME}.hex")
    loader_env = env.GetProjectOption("custom_loader_env")
    loader_hex = os.path.join(env.subst("$PROJECT_BUILD_DIR"), loader_env, "firmware.hex")

    def action(source, target, env):
        # The loader's own build: incremental, so cheap once built, and never stale against its sources.
        cmd = [env.subst("$PYTHONEXE"), "-m", "platformio", "run", "-e", loader_env, "-d", env.subst("$PROJECT_DIR")]
        if subprocess.call(cmd) != 0:
            sys.stderr.write("mecon_loader: the loader's env %s did not build\n" % loader_env)
            return 1
        try:
            with open(loader_hex) as f:
                ltext = f.read()
            with open(hex_path) as f:
                mtext = f.read()
            text, lsize, size = join_hex(ltext, mtext)
        except (OSError, ImageError) as e:
            sys.stderr.write("mecon_loader: %s: %s\n" % (os.path.basename(hex_path), e))
            return 1
        with open(hex_path, "w") as f:
            f.write(text)
        print("mecon_loader: %s holds the loader (%d of %d bytes at 0x%x) and the main image (at 0x%x): %d bytes from 0x%x"
              % (os.path.basename(hex_path), lsize, LOADER_MAX, LOADER_START, MAIN_START, size, LOADER_START))
        return 0

    env.AddPostAction(hex_path, env.VerboseAction(action, "Joining the loader to $TARGET"))


try:
    Import("env")  # noqa: F821  (PlatformIO's SCons)
except NameError:
    pass
else:
    _scons(env)  # noqa: F821
