"""Which boards a pull request builds (.github/workflows/target-boards.yml, job plan; #30, #56, #248).

A pull request builds only the boards its change reaches:
- nothing, for a change to no firmware input, or only to an example that none of these boards runs;
- the envs of variants/<dir>/, for a change inside it;
- a role's Heltec V3 build and its nRF52 builds, for a change only to that role's own sources (ROLES);
- SHARED_SET, two Heltec V3 builds and every env of the stack gate, for a change to any other firmware source;
- SHARED_SET and the loader, for a change to the build job itself (BUILD_JOB: the workflow, its tools, this plan): between
  them they take every path of the job;
- the env of each changed row of ci/size-budget.txt, compared with the base's copy (budget-base.txt, written by the
  workflow). A change to its comments builds nothing; if the base's copy cannot be read, every env builds;
- every env, for a change to what every build shares (platformio.ini, boards/, the build-input files under ci/), and for a
  ready pull request labelled full-ci, as nightly, on a tag, by hand and on a push to main that needs the full set. A
  change to nothing in platformio.ini but its native test sections builds nothing (compared with the base's copy, platformio-base.ini, written by the workflow).
A change of more than one kind builds the envs of each, except that a role adds nothing to SHARED_SET.
A push to main whose pull request's run tested its exact tree builds nothing; one where only main moved under that pull
request is planned like a pull request (ci/main_inherit.py), its budget rows compared with both bases.
"""
import glob
import json
import os
import re
import sys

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

# The sources only one role compiles, and what a change to nothing else builds: that role's released build on the Heltec V3,
# and every nRF52 build of it that the stack gate checks (the workflow's STACK_ENVS). The depths differ per transport and per
# board, and the nRF52 envs share one job, so each costs a minute or so and no runner of its own.
COMPANION = ["Heltec_v3_companion_radio_standalone", "t1000e_companion_radio_usb", "t1000e_companion_radio_ble",
             "WioTrackerL1_companion_radio_usb", "WioTrackerL1_companion_radio_ble"]
REPEATER = ["Heltec_v3_repeater", "t1000e_repeater", "WioTrackerL1_repeater"]
ROOM_SERVER = ["Heltec_v3_room_server", "t1000e_room_server", "WioTrackerL1_room_server"]

# What a change to shared firmware source builds: the Heltec V3's two released builds with the most flash used (the V4 has the
# same chip) and every env of the stack gate. WioTrackerL1_loader joins them when the change reaches it.
SHARED_SET = COMPANION + REPEATER + [e for e in ROOM_SERVER if e != "Heltec_v3_room_server"]

ROLES = {
    "examples/companion_radio/": COMPANION,
    "src/helpers/ui/companion-new/": COMPANION,
    "src/helpers/ui/companion-orig/": COMPANION,
    "examples/simple_repeater/": REPEATER,
    "examples/simple_room_server/": ROOM_SERVER,
    "src/helpers/ui/server/": REPEATER + ROOM_SERVER,
}

# The nRF52 apply loader is a program of its own. The first list is compiled into nothing else; the second is what it shares
# with the firmware (every header it includes, and one source).
LOADER = "WioTrackerL1_loader"
LOADER_ONLY = ("src/loader/nrf52/LdrMain.cpp", "src/loader/nrf52/LdrStartup.cpp")
LOADER_SHARED = ("src/loader/nrf52/LdrFlash.h", "src/loader/nrf52/LdrLayout.h", "src/loader/nrf52/LdrQspi.h",
                 "src/helpers/deployment/DepAuthority.h", "src/helpers/deployment/DepHmac.cpp",
                 "src/helpers/deployment/DepHmac.h", "src/helpers/deployment/DepMarker.h",
                 "src/helpers/deployment/DepMarkerPage.h", "src/helpers/deployment/DepRecord.h",
                 "src/helpers/updates/UpdFloorPage.h", "src/helpers/updates/UpdLoader.h")

FIRMWARE_DIRS = ("src/", "include/", "lib/", "examples/", "variants/", "boards/", "arch/", "bin/")
FIRMWARE_FILES = ("platformio.ini", "ci/lib-lock.json", "ci/release-variants.json", "ci/size-budget.txt",
                  "ci/known-upstream-failures.txt", ".github/workflows/target-boards.yml", "ci/board_plan.py",
                  "ci/called_plan.py", "ci/main_inherit.py", "ci/size_check.py", "ci/size_record.py",
                  "tools/lib_lock.py", "tools/pio_fetch.py", "tools/stack_callgraph.py")
# What every build shares: a change to any of these builds every env
SHARED_DIRS = ("boards/",)
SHARED_FILES = ("platformio.ini", "ci/lib-lock.json", "ci/release-variants.json", "ci/known-upstream-failures.txt")
# The build job: the workflow, the tools it runs, and what plans and judges the builds
BUILD_JOB = (".github/workflows/target-boards.yml", "tools/lib_lock.py", "tools/pio_fetch.py", "tools/stack_callgraph.py",
             "ci/board_plan.py", "ci/called_plan.py", "ci/main_inherit.py", "ci/size_check.py", "ci/size_record.py")
BUDGET = "ci/size-budget.txt"
NATIVE = "env:native"   # the unit tests' envs: they run on the build host, and no board extends them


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


def native_only(base_text, head_text):
    """Do two platformio.ini texts differ in nothing but native test sections? False when the base text is unknown."""
    if base_text is None:
        return False

    def boards(text):
        parts = re.split(r"^\[([^\]]+)\]", text, flags=re.M)
        return [parts[0]] + [(name, body) for name, body in zip(parts[1::2], parts[2::2]) if not name.startswith(NATIVE)]
    return boards(base_text) == boards(head_text)


def budget_rows(text):
    """{env: its budget line, whitespace normalised} for the rows of a size-budget text (comments and blank lines skipped)."""
    rows = {}
    for line in text.splitlines():
        line = line.split("#", 1)[0].split()
        if line:
            rows[line[0]] = " ".join(line)
    return rows


def budget_changed_envs(base_text, head_text):
    """The envs whose budget row differs between two size-budget texts (changed, added or removed), or None when the base
    text is unknown."""
    if base_text is None:
        return None
    a, b = budget_rows(base_text), budget_rows(head_text)
    return {e for e in set(a) | set(b) if a.get(e) != b.get(e)}


def plan(changed, full_flag, all_envs, variant_envs, extra_scripts=frozenset(), budget_envs=None):
    """(envs in all_envs order, full) for a pull request's changed paths. budget_envs: the envs whose size-budget row the
    pull request changed (budget_changed_envs), or None when that is unknown; read only when ci/size-budget.txt changed."""
    every = full_flag or any(c in SHARED_FILES or c.startswith(SHARED_DIRS) for c in changed)
    if every or (BUDGET in changed and budget_envs is None):
        return list(all_envs), True
    envs, roles, shared = set(), set(), False
    for c in changed:
        if not (c.startswith(FIRMWARE_DIRS) or c in FIRMWARE_FILES or c in extra_scripts):
            continue
        parts = c.split("/")
        role = next((r for r in ROLES if c.startswith(r)), None)
        if c == BUDGET:
            envs |= set(budget_envs)
        elif parts[0] == "variants" and len(parts) >= 3:
            envs |= variant_envs.get(parts[1], set())
        elif c in BUILD_JOB:
            shared = True
            envs.add(LOADER)
        elif c in LOADER_ONLY:
            envs.add(LOADER)
        elif role:
            roles |= set(ROLES[role])
        elif parts[0] == "examples" and len(parts) >= 3 and c not in extra_scripts:
            continue   # an example none of these boards runs: the nightly builds it
        else:
            shared = True
            if c in LOADER_SHARED:
                envs.add(LOADER)
    envs |= set(SHARED_SET) if shared else roles
    return [e for e in all_envs if e in envs], False


# The envs built one after the other in one job: each takes 1 to 4 minutes, and no job under 2 minutes is worth its own
# runner start.
GROUP_PREFIXES = ("t1000e_", "WioTrackerL1_")
GROUP_NAME = "nrf52"
# The Heltec envs of one board share a rebuilt IDF library set (custom_sdkconfig, bin/idf5_libs.sh). The first build of
# the set in a job rebuilds it, about 15 minutes; a later one finds it in place, and its own build takes 4 to 9 minutes.
# So up to PAIR_SIZE envs of one set share a job (about 25 to 35 minutes, under the 45-minute job limit). The V3 and V4
# sets never share a job: a different custom_sdkconfig is a different library set in the same core directory.
PAIR_PREFIXES = ("Heltec_v3_", "heltec_v4_")
PAIR_SIZE = 2


def group(envs):
    """The matrix entries for envs: [{"name", "envs"}], each at the place of its first member. Every env that starts with
    a GROUP_PREFIXES prefix goes into one entry named GROUP_NAME. The envs of one PAIR_PREFIXES prefix go in entries of
    up to PAIR_SIZE, in order; an entry of two or more is named after its prefix and its number (Heltec_v3-1), one of a
    single env after that env. Each other env is an entry of its own, named after it."""
    out, grouped, open_pairs, pair_count = [], None, {}, {}
    for e in envs:
        if e.startswith(GROUP_PREFIXES):
            if grouped is None:
                grouped = {"name": GROUP_NAME, "envs": []}
                out.append(grouped)
            grouped["envs"].append(e)
            continue
        prefix = next((p for p in PAIR_PREFIXES if e.startswith(p)), None)
        if prefix is None:
            out.append({"name": e, "envs": [e]})
            continue
        entry = open_pairs.get(prefix)
        if entry is None or len(entry["envs"]) >= PAIR_SIZE:
            pair_count[prefix] = pair_count.get(prefix, 0) + 1
            entry = {"name": "%s-%d" % (prefix.rstrip("_"), pair_count[prefix]), "envs": []}
            open_pairs[prefix] = entry
            out.append(entry)
        entry["envs"].append(e)
    for x in out:
        if x["name"] != GROUP_NAME and len(x["envs"]) == 1:
            x["name"] = x["envs"][0]
    return out


WORKFLOW = "target-boards.yml"


def tested(runs, sha):
    """Whether a finished scheduled run of the target boards tested sha. A red run counts: it has already raised its alarm,
    and the same builds of the same commit only repeat it. A cancelled run does not."""
    return any(r.get("workflow_id") == WORKFLOW and r.get("trigger_event") == "schedule" and r.get("commit_sha") == sha
               and r.get("status") in ("success", "failure") for r in runs)


def main():
    changed = [l.strip() for l in open("changed.txt") if l.strip()]
    inis = glob.glob("variants/*/platformio.ini")
    variant_envs = {}
    for ini in inis:
        d = ini.split("/")[1]
        variant_envs[d] = set(re.findall(r"^\[env:([^\]]+)\]", open(ini).read(), re.M))
    extra = set()
    for ini in ["platformio.ini"] + inis:
        if os.path.exists(ini):
            extra |= extra_scripts_of(open(ini).read())
    budget_envs = None
    if BUDGET in changed and os.path.exists("budget-base.txt") and os.path.exists(BUDGET):
        # a scoped push to main has a second base (ci/main_inherit.py): the rows that differ from either one
        budget_envs = set()
        for base in ("budget-base.txt", "budget-base-2.txt"):
            if os.path.exists(base):
                budget_envs |= budget_changed_envs(open(base).read(), open(BUDGET).read())
        print("size-budget rows changed: %s" % (", ".join(sorted(budget_envs)) or "none"))
    if "platformio.ini" in changed and os.path.exists("platformio-base.ini"):
        if native_only(open("platformio-base.ini").read(), open("platformio.ini").read()):
            print("platformio.ini: only native test sections changed")
            changed.remove("platformio.ini")
    out, full = plan(changed, os.environ["FULL"] == "true", ALL, variant_envs, extra, budget_envs)
    print("%s: %d of %d envs: %s" % ("full" if full else "pull request", len(out), len(ALL), " ".join(out) or "none"))
    groups = group(out)
    if os.environ.get("NIGHTLY") == "true":
        groups = [dict(g, nightly=True) for g in groups]   # the build job's runs-on reads it
    with open(os.environ["GITHUB_OUTPUT"], "a") as f:
        f.write("envs=%s\ngroups=%s\nfull=%s\n" % (json.dumps(out), json.dumps(groups), "true" if full else "false"))


if __name__ == "__main__":
    if sys.argv[1:2] == ["tested"]:   # board_plan.py tested <commit sha>, the forge's run list on stdin
        print("true" if tested(json.load(sys.stdin).get("workflow_runs", []), sys.argv[2]) else "false")
    else:
        main()
