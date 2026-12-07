#!/usr/bin/env python3
"""Makes an nRF52 release image describe itself (docs/contract/LORA_UPDATES.md, "A USB install over an apply").

A PlatformIO post-build script. The link puts a descriptor {"MIMG", 0xFFFFFFFF} at image start + 0x200 (src/helpers/MeconImageDesc.cpp,
boards/*.ld). Once the .hex is built, and before the DFU package and the UF2 are made from it, this writes the image's length
into the descriptor and appends the 48-byte trailer, as src/helpers/updates/UpdLoader.h reads them:

    0x200  uint32 "MIMG" (0x474D494D), uint32 length          length: the image size padded to 4 with 0xFF
    length sha256 of bytes [0, length) (32), uint32 "MEND" (0x444E454D), uint32 length, uint32 crc32 of the 40 bytes before it,
           4 bytes of 0xFF (the trailer is 48 bytes)

All integers are little-endian. The length sits inside the hashed bytes, so it is written first. The CRC-32 is the one of
Dep::markerCrc32 (polynomial 0xEDB88320 reflected, init and final xor 0xFFFFFFFF), which is zlib's. The build fails if the magic is
not where it belongs or the image and trailer would pass the end of the env's FLASH region (read from its linker script).
"""
import hashlib
import os
import re
import struct
import sys
import zlib

IMG_DESC_OFF = 0x200
IMG_MAGIC = 0x474D494D       # "MIMG"
IMG_END_MAGIC = 0x444E454D   # "MEND"
IMG_TRAILER_LEN = 48
LENGTH_UNSET = 0xFFFFFFFF


class ImageError(Exception):
    pass


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def flash_region(ld_text):
    """(origin, end) of the FLASH region of a linker script's MEMORY block."""
    m = re.search(r"FLASH\s*\([^)]*\)\s*:\s*ORIGIN\s*=\s*(0x[0-9A-Fa-f]+)\s*,\s*LENGTH\s*=\s*(0x[0-9A-Fa-f]+)(?:\s*-\s*(0x[0-9A-Fa-f]+))?", ld_text)
    if not m:
        raise ImageError("no FLASH region in the linker script")
    origin = int(m.group(1), 16)
    length = int(m.group(2), 16) - (int(m.group(3), 16) if m.group(3) else 0)
    return origin, origin + length


def describe(image, flash_len):
    """The image with its length written into the descriptor and the trailer appended. `flash_len`: the bytes the FLASH region holds
    from the image's first byte."""
    image = bytearray(image)
    if len(image) < IMG_DESC_OFF + 8:
        raise ImageError("the image is %d bytes, too short for the descriptor at 0x%x" % (len(image), IMG_DESC_OFF))
    magic, length = struct.unpack_from("<II", image, IMG_DESC_OFF)
    if magic != IMG_MAGIC:
        raise ImageError("no image descriptor at 0x%x (found 0x%08x, wanted 0x%08x)" % (IMG_DESC_OFF, magic, IMG_MAGIC))
    if length != LENGTH_UNSET:
        raise ImageError("the descriptor's length is already written (0x%08x)" % length)
    while len(image) % 4:
        image.append(0xFF)
    length = len(image)
    if length + IMG_TRAILER_LEN > flash_len:
        raise ImageError("the image (%d bytes) and its %d-byte trailer pass the end of flash (%d bytes)"
                         % (length, IMG_TRAILER_LEN, flash_len))
    struct.pack_into("<I", image, IMG_DESC_OFF + 4, length)
    body = struct.pack("<32sII", hashlib.sha256(bytes(image)).digest(), IMG_END_MAGIC, length)
    return bytes(image) + body + struct.pack("<I", crc32(body)) + b"\xFF\xFF\xFF\xFF"


# --- Intel HEX, enough for what objcopy writes ---

def read_hex(text):
    """(base address, image bytes with gaps 0xFF, other records to keep) of an Intel HEX file."""
    mem = {}
    keep = []
    upper = 0
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        if line[0] != ":":
            raise ImageError("hex line %d does not start with ':'" % n)
        raw = bytes.fromhex(line[1:])
        if len(raw) < 5 or raw[0] != len(raw) - 5 or sum(raw) & 0xFF:
            raise ImageError("hex line %d has a bad length or checksum" % n)
        count, addr, rtype, data = raw[0], (raw[1] << 8) | raw[2], raw[3], raw[4:-1]
        if rtype == 0:
            for i, b in enumerate(data):
                mem[upper + addr + i] = b
        elif rtype == 1:
            break
        elif rtype == 2:
            upper = ((data[0] << 8) | data[1]) << 4
        elif rtype == 4:
            upper = ((data[0] << 8) | data[1]) << 16
        elif rtype in (3, 5):
            keep.append(line)
        else:
            raise ImageError("hex line %d: record type %d is not supported" % (n, rtype))
    if not mem:
        raise ImageError("the hex file holds no data")
    base, top = min(mem), max(mem) + 1
    return base, bytes(mem.get(a, 0xFF) for a in range(base, top)), keep


def _record(addr, rtype, data):
    raw = bytes([len(data), (addr >> 8) & 0xFF, addr & 0xFF, rtype]) + data
    return ":" + (raw + bytes([(-sum(raw)) & 0xFF])).hex().upper()


def write_hex(base, image, keep):
    out = []
    upper = None
    pos = 0
    while pos < len(image):
        a = base + pos
        if a >> 16 != upper:
            upper = a >> 16
            out.append(_record(0, 4, struct.pack(">H", upper)))
        n = min(16, len(image) - pos, 0x10000 - (a & 0xFFFF))   # a record never crosses a 64 KB boundary
        out.append(_record(a & 0xFFFF, 0, image[pos:pos + n]))
        pos += n
    return "\n".join(out + keep + [":00000001FF"]) + "\n"


def describe_hex(hex_text, ld_text):
    """The hex file with its image made self-described, and the image's (base, length)."""
    base, image, keep = read_hex(hex_text)
    origin, end = flash_region(ld_text)
    if base != origin:
        raise ImageError("the image starts at 0x%x, not at the FLASH origin 0x%x" % (base, origin))
    out = describe(image, end - origin)
    return write_hex(base, out, keep), base, len(out)


def _scons(env):
    from SCons.Script import COMMAND_LINE_TARGETS  # noqa: F401  (only inside a build)
    hex_path = env.subst("$BUILD_DIR/${PROGNAME}.hex")
    ld = env.subst("$LDSCRIPT_PATH")
    if not os.path.isabs(ld):
        ld = os.path.join(env.subst("$PROJECT_DIR"), ld)

    def action(source, target, env):
        with open(ld) as f:
            ld_text = f.read()
        with open(hex_path) as f:
            hex_text = f.read()
        try:
            text, base, size = describe_hex(hex_text, ld_text)
        except ImageError as e:
            sys.stderr.write("mecon_image: %s: %s\n" % (os.path.basename(hex_path), e))
            return 1
        with open(hex_path, "w") as f:
            f.write(text)
        print("mecon_image: %s is a self-described image: 0x%x, %d bytes with its trailer" % (os.path.basename(hex_path), base, size))
        return 0

    env.AddPostAction(hex_path, env.VerboseAction(action, "Describing $TARGET"))


try:
    Import("env")  # noqa: F821  (PlatformIO's SCons)
except NameError:
    pass
else:
    _scons(env)  # noqa: F821
