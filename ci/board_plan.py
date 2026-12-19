"""Which boards a pull request builds (.github/workflows/target-boards.yml, job plan; #30, #56).

A pull request that changes no firmware input builds nothing. One that changes only files inside variants/<dir>/ builds
that directory's envs. One that changes other firmware inputs builds the PR set plus the envs of any changed variants
directory. One that changes what every build shares (platformio.ini, boards/, the build-input files under ci/, this
module, the workflow) builds every env, as does main, a tag, a manual run and a ready pull request labelled full-ci.
"""
import glob
import json
import os
import re

ALL = [
    "Heltec_v3_companion_radio_usb", "Heltec_v3_companion_radio_ble", "Heltec_v3_companion_radio_wifi",
    "Heltec_v3_companion_radio_standalone", "Heltec_v3_repeater", "Heltec_v3_room_server",
    "heltec_v4_companion_radio_usb", "heltec_v4_companion_radio_ble", "heltec_v4_companion_radio_wifi",
    "heltec_v4_companion_radio_standalone", "heltec_v4_repeater", "heltec_v4_room_server",
    "t1000e_companion_radio_usb", "t1000e_companion_radio_ble", "t1000e_repeater", "t1000e_room_server",
    "WioTrackerL1_companion_radio_usb", "WioTrackerL1_companion_radio_ble", "WioTrackerL1_repeater",
    "WioTrackerL1_room_server",
    "WioTrackerL1_loader",                          # the nRF52 apply loader: no framework, 20 KB at most
    "LilyGo_TLora_V2_1_1_6_companion_radio_ble",    # NimBLE, this board's default stack
    # wio-e5-mini_companion_radio_usb is parked: with MeshCore 1.19.0 its image is larger than the STM32WLE5's
    # 224 KB app area, and it has no release build until the builds each board gets are decided
    # (ci/known-upstream-failures.txt).
]

# A pull request's set: the stack gate's eight nRF52 envs (the gate guards every source change), the loader, and
# the ESP32 boards' released Companion and Repeater (ci/release-variants.json).
PR_EXTRA = ["WioTrackerL1_loader",
            "Heltec_v3_companion_radio_standalone", "Heltec_v3_repeater",
            "heltec_v4_companion_radio_standalone", "heltec_v4_repeater"]

FIRMWARE_DIRS = ("src/", "include/", "lib/", "examples/", "variants/", "boards/", "arch/", "bin/")
FIRMWARE_FILES = ("platformio.ini", "ci/lib-lock.json", "ci/release-variants.json", "ci/size-budget.txt",
                  "ci/known-upstream-failures.txt", ".github/workflows/target-boards.yml", "ci/board_plan.py",
                  "ci/called_plan.py", "tools/lib_lock.py", "tools/pio_fetch.py", "tools/stack_callgraph.py")
# What every build shares: a change to any of these builds every env
SHARED_DIRS = ("boards/",)
# the tools the workflow's build job runs: a change to one can change or break every build
BUILD_TOOLS = ("tools/lib_lock.py", "tools/pio_fetch.py", "tools/stack_callgraph.py")
SHARED_FILES = ("platformio.ini", "ci/lib-lock.json", "ci/release-variants.json", "ci/size-budget.txt",
                "ci/known-upstream-failures.txt", "ci/board_plan.py", "ci/called_plan.py",
                ".github/workflows/target-boards.yml") + BUILD_TOOLS


def extra_scripts_of(text):
    """The script paths an ini text names on its extra_scripts lines (pre:/post: stripped, ${...} references ignored)."""
    out = set()
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        m = re.match(r"^extra_scripts\s*=(.*)$", lines[i])
        i += 1
        if not m:
            continue
        items = [m.group(1)]
        while i < len(lines) and lines[i][:1] in (" ", "\t") and lines[i].strip():
            items.append(lines[i])
            i += 1
        for item in items:
            item = item.split(";", 1)[0].strip()
            if not item or item.startswith("${"):
                continue
            out.add(re.sub(r"^(pre|post):", "", item))
    return out


def plan(changed, full_flag, all_envs, pr_set, variant_envs, extra_scripts=frozenset()):
    """(envs in all_envs order, full) for a pull request's changed paths."""
    inputs = [c for c in changed
              if c.startswith(FIRMWARE_DIRS) or c in FIRMWARE_FILES or c in extra_scripts]
    shared = any(c in SHARED_FILES or c.startswith(SHARED_DIRS) for c in changed)
    if full_flag or shared:
        return list(all_envs), True
    if not inputs:
        return [], False
    dirs = set()
    only_variants = True
    for c in inputs:
        parts = c.split("/")
        if parts[0] == "variants" and len(parts) >= 3:
            dirs.add(parts[1])
        else:
            only_variants = False
    envs = set()
    if not only_variants:
        envs |= set(pr_set)
    for d in dirs:
        envs |= variant_envs.get(d, set())
    envs &= set(all_envs)
    return [e for e in all_envs if e in envs], False


def main():
    changed = [l.strip() for l in open("changed.txt") if l.strip()]
    pr_set = json.loads(os.environ["STACK_ENVS"]) + PR_EXTRA
    inis = glob.glob("variants/*/platformio.ini")
    variant_envs = {}
    for ini in inis:
        d = ini.split("/")[1]
        variant_envs[d] = set(re.findall(r"^\[env:([^\]]+)\]", open(ini).read(), re.M))
    extra = set()
    for ini in ["platformio.ini"] + inis:
        if os.path.exists(ini):
            extra |= extra_scripts_of(open(ini).read())
    out, full = plan(changed, os.environ["FULL"] == "true", ALL, pr_set, variant_envs, extra)
    print("%s: %d of %d envs" % ("full" if full else "pull request", len(out), len(ALL)))
    with open(os.environ["GITHUB_OUTPUT"], "a") as f:
        f.write("envs=%s\nfull=%s\n" % (json.dumps(out), "true" if full else "false"))


if __name__ == "__main__":
    main()
