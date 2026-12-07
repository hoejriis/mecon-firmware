#!/usr/bin/env python3
"""Every nRF52 build with a security floor page must end its image below it.

For each [env:...] in variants/*/platformio.ini that defines MECON_FLOOR_PAGE, resolve its linker script through the
`extends` chain, read the FLASH region from that script and check that the region ends at or below the floor page, and
that the provisioned marker page (MECON_MARKER_PAGE), where defined, lies above the floor. The linker then refuses any
image that would grow over either page, so a serial DFU or a recovery UF2 cannot overwrite them.

Usage: ci/floor_layout.py [repo root]   (exit 1 with one line per fault)
       ci/floor_layout.py --self-test     (the check against made-up trees: each fault it must find, and a clean layout)
"""
import configparser
import glob
import os
import re
import sys

FLASH_RE = re.compile(r"^\s*FLASH\s*\(rx\)\s*:\s*ORIGIN\s*=\s*([^,]+),\s*LENGTH\s*=\s*(.+?)\s*$", re.M)
HEX_EXPR_RE = re.compile(r"^[0-9a-fA-FxX+\-\s]+$")


def eval_hex(expr: str) -> int:
    expr = expr.strip()
    if not HEX_EXPR_RE.match(expr):
        raise ValueError(f"not a plain address expression: {expr!r}")
    return int(eval(expr, {"__builtins__": {}}, {}))  # digits, x, + and - only (checked above)


def flash_end(ld_path: str) -> int:
    with open(ld_path) as f:
        text = re.sub(r"/\*.*?\*/", "", f.read(), flags=re.S)
    m = FLASH_RE.search(text)
    if not m:
        raise ValueError(f"{ld_path}: no FLASH (rx) region")
    return eval_hex(m.group(1)) + eval_hex(m.group(2))


def define(flags: str, name: str):
    m = re.search(r"-D\s*" + re.escape(name) + r"=(0x[0-9a-fA-F]+|\d+)", flags)
    return int(m.group(1), 0) if m else None


def load(root: str) -> configparser.ConfigParser:
    cp = configparser.ConfigParser(interpolation=None, strict=False, inline_comment_prefixes=(";",))
    cp.read([os.path.join(root, "platformio.ini")] + sorted(glob.glob(os.path.join(root, "variants", "*", "platformio.ini"))))
    return cp


def resolve(cp: configparser.ConfigParser, section: str, key: str, seen=()):
    if section in seen or not cp.has_section(section):
        return None
    if cp.has_option(section, key):
        return cp.get(section, key)
    parent = cp.get(section, "extends", fallback="").strip()
    for p in [s.strip() for s in parent.split(",") if s.strip()]:
        v = resolve(cp, p, key, seen + (section,))
        if v is not None:
            return v
    return None


REF_RE = re.compile(r"\$\{([^.}]+)\.([^}]+)\}")


def expand(cp: configparser.ConfigParser, text: str, depth: int = 0) -> str:
    """PlatformIO's ${section.key} references, expanded (an env that takes its parent's build_flags names its defines only
    through one)."""
    if depth > 8:
        return text
    return REF_RE.sub(lambda m: expand(cp, resolve(cp, m.group(1), m.group(2)) or "", depth + 1), text)


def check(root: str):
    cp = load(root)
    faults, checked = [], 0
    for section in cp.sections():
        if not section.startswith("env:"):
            continue
        flags = expand(cp, cp.get(section, "build_flags", fallback=""))
        floor = define(flags, "MECON_FLOOR_PAGE")
        if floor is None:
            continue
        env = section[4:]
        ld = resolve(cp, section, "board_build.ldscript")
        if not ld:
            faults.append(f"{env}: defines MECON_FLOOR_PAGE but names no linker script")
            continue
        end = flash_end(os.path.join(root, ld.strip()))
        checked += 1
        if end > floor:
            faults.append(f"{env}: {ld.strip()} lets the image run to {end:#x}, over the floor page {floor:#x}")
        marker = define(flags, "MECON_MARKER_PAGE")
        if marker is not None and marker <= floor:
            faults.append(f"{env}: the marker page {marker:#x} is not above the floor page {floor:#x}")
        # The loader layout: the apply loader's record page lies below the floor page, and the main image ends below it.
        record = define(flags, "MECON_LOADER_RECORD_PAGE")
        if record is not None:
            if record >= floor:
                faults.append(f"{env}: the loader's record page {record:#x} is not below the floor page {floor:#x}")
            if end > record:
                faults.append(f"{env}: {ld.strip()} lets the image run to {end:#x}, over the loader's record page {record:#x}")
    return checked, faults


def self_test() -> int:
    import tempfile

    ld = "MEMORY\n{{\n  /* an old region, commented out:\n  FLASH (rx)     : ORIGIN = 0x27000, LENGTH = 0x1000 - 0x27000\n  */\n  FLASH (rx)     : ORIGIN = 0x27000, LENGTH = {end} - 0x27000\n}}\n"
    cases = [
        # (name, region end, floor, marker, ldscript in the env, only in its base or nowhere, expected fault count)
        ("clean, script in the env", "0xEB000", "0xEB000", "0xEC000", "env", 0),
        ("clean, script from the base", "0xD2000", "0xD2000", "0xD3000", "base", 0),
        ("region one page over the floor", "0xEC000", "0xEB000", "0xEC000", "env", 1),
        ("region over the floor, script from the base", "0xED000", "0xEB000", "0xEC000", "base", 1),
        ("marker below the floor", "0xD2000", "0xD3000", "0xD2000", "env", 1),
        ("marker on the floor page", "0xD2000", "0xD2000", "0xD2000", "env", 1),
        ("region over the floor and marker below it", "0xED000", "0xEB000", "0xEA000", "env", 2),
        ("a floor page and no linker script", "0xEB000", "0xEB000", "0xEC000", "none", 1),
    ]
    # The loader layout's record page: (name, region end, floor, record, expected fault count)
    record_cases = [
        ("loader layout, clean", "0xEA000", "0xEB000", "0xEA000", 0),
        ("loader layout, image over the record page", "0xEB000", "0xEB000", "0xEA000", 1),
        ("loader layout, record page on the floor page", "0xEA000", "0xEB000", "0xEB000", 1),
        ("loader layout, record page above the floor", "0xEB000", "0xEB000", "0xEC000", 1),
    ]
    cases += [(n, end, floor, "0xEC000", "env", want, rec) for n, end, floor, rec, want in record_cases]
    bad = 0
    for case in cases:
        name, end, floor, marker, where, want = case[:6]
        record = case[6] if len(case) > 6 else None
        with tempfile.TemporaryDirectory() as root:
            os.makedirs(os.path.join(root, "boards"))
            os.makedirs(os.path.join(root, "variants", "x"))
            with open(os.path.join(root, "boards", "t.ld"), "w") as f:
                f.write(ld.format(end=end))
            script = "board_build.ldscript = boards/t.ld\n"
            with open(os.path.join(root, "platformio.ini"), "w") as f:
                f.write("[base]\n" + (script if where == "base" else "") + "build_flags = -D X=1\n")
            with open(os.path.join(root, "variants", "x", "platformio.ini"), "w") as f:
                f.write("[env:x_role]\nextends = base\n" + (script if where == "env" else "") +
                        f"build_flags = ${{base.build_flags}}\n  -D MECON_MARKER_PAGE={marker}\n  -D MECON_FLOOR_PAGE={floor}   ; a comment\n" +
                        (f"  -D MECON_LOADER_RECORD_PAGE={record}\n" if record else "") +
                        "[env:x_plain]\nextends = base\n")
            checked, faults = check(root)
            ok = checked == (0 if where == "none" else 1) and len(faults) == want
            bad += not ok
            print(f"{'ok  ' if ok else 'FAIL'} {name}: {checked} checked, {len(faults)} faults (want {want})")
    return 1 if bad else 0


def main() -> int:
    if sys.argv[1:] == ["--self-test"]:
        return self_test()
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
    checked, faults = check(root)
    for f in faults:
        print(f"FAIL {f}")
    if checked == 0:
        print("FAIL no build defines MECON_FLOOR_PAGE: the check found nothing to check")
        return 1
    print(f"{checked} builds with a floor page checked, {len(faults)} faults")
    return 1 if faults else 0


if __name__ == "__main__":
    sys.exit(main())
