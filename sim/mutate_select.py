#!/usr/bin/env python3
"""Pick the mutants the mutation workflow runs (maintainer's rule, 2026-12-07: the full set weekly, a spot check otherwise).

    sim/mutate_select.py full
    sim/mutate_select.py guarded
    sim/mutate_select.py spot <file listing the changed paths, one per line> [<diff of sim/mutants>]

Prints mutant names, one per line. `full` is every mutant. `guarded` is the mutants of the topic files in GUARDED (security,
authentication, destructive or irreversible logic, and regression tests of fixed bugs): the weekly scheduled run takes it,
and `full` stays for a run by hand and the `full-ci` label. `spot` is the mutants in the changed code:
- a mutant whose mutated file changed;
- a mutant this change adds or edits (the optional third argument is the diff of sim/mutants). Without that diff, every
  mutant of a changed topic file counts as edited.
A changed test alone selects nothing: the weekly full run and the `full-ci` label cover a weakened test.

A change to a large shared file touches many mutants, and every open PR then queues for the same hosted runners. So the
mutants the change adds or edits always run, and the rest of the spot set is thinned to SPOT_MAX in all, an even spread.
The weekly full run still runs every one.

When the mutation machinery itself changed (the paths in SMOKE_TRIGGERS), the spot set also takes a smoke set: the first
mutant of SMOKE_MAX topic files spread evenly over them, so a broken driver or harness shows on the PR rather than in the
weekly run. Not of every topic file: that was 134 mutants, 34 jobs and about 8 runner-hours for a pull request that
changed only the workflow (#30); a broken driver breaks any mutant, and the weekly run still runs every one."""
import re
import subprocess
import sys

SPOT_MAX = 40
SMOKE_MAX = 8   # two batches

# Only the mutation machinery itself: a change to the simulator build or harness (platformio.ini, variants/sim/, the
# harness) is run by the Simulated boards workflow on the same pull request, and the weekly full run covers the rest.
SMOKE_TRIGGERS = ("sim/mutate.sh", "sim/mutate_select.py", ".github/workflows/mutation.yml")


# The topic files (sim/mutants/) whose mutants the weekly scheduled run takes, each with why it is guarded. A topic file that
# is not here still runs in full on a run by hand, on a `full-ci` pull request and in the spot check of a change to it.
# Most topic files are numbered for the change that added them, so a bug number alone does not make one guarded: the weekly
# runners have room for the guarded areas, and a fixed bug outside them is guarded by its regression test, which runs on every
# pull request, and by the spot check of any change to its code. The regression topics listed here are the fixes inside a
# guarded area.
GUARDED = {
    # signing, authority and authentication
    "150_device_interface.sh": "the device interface core: signed requests, per-role keys, the telemetry streams' access rules",
    "160_authority.sh": "the Deployment authority layer: provisioning, unlock, recovery paths, the security review's findings",
    "195_dep_verify.sh": "the authority layer's Ed25519 signature verification",
    "205_stale_login.sh": "a stale login must not carry authority (regression of a fixed bug)",
    "260_companion_grants.sh": "the Companion frame gate on contact grants and untrusted modification times",
    "352_key_export.sh": "identity key export: clear only with no record, wrapped for the signer once enrolled",
    "351_ble_pin.sh": "BLE PIN reads: the cable always, a verified broker or signed member only, never a phone",
    "350_ble_bonds.sh": "BLE bonds: cleared from the cable only",
    "353_cache_caller.sh": "the result cache answers a duplicate id only to the caller that produced it (regression)",
    "370_continuity.sh": "the Deployment continuity package: export and import of the authority's keys",
    "373_busy_keeps_id.sh": "a signed request answered busy keeps its job id unused (regression)",
    "382_delegated.sh": "delegated receive identities: sealing and checks of what a delegate may do",
    "701_cli_run.sh": "cli.run: only a signature runs a console line",
    "686_broker_switch_replay.sh": "signed replay protection across a broker switch (regression)",
    "366_region_scope_replay.sh": "a resent job id changes nothing twice, and a private scope's key never leaves the device",
    # provisioning, reset, erase
    "250_marker.sh": "the nRF52 provisioned-marker page: fail closed",
    "349_device_reset.sh": "device.reset: each scope removes what it names, and only the classes that may ask can",
    "717_floor_recover.sh": "update.floor.recover: the signed recovery of a security floor",
    # signed updates and OTA
    "190_ble_dfu.sh": "BLE DFU only off the device interface and only with a chosen PIN",
    "300_updates.sh": "signed updates: staging, preflight, install, confirmation, revert by slot identity, the floor",
    "660_release_uf2.sh": "the recovery UF2 of a release must match its zip's application",
    "692_loader_board.sh": "loader board slots: trial and confirmation of an image",
    "692_loader_image.sh": "the apply loader joined with main for a USB install: size and placement refusals",
    "692_lora_loader.sh": "the apply loader's logic: record read fail-closed, backup before write, re-hash",
    "692_stage_board.sh": "a stage board keeps a verified image without activating it",
    "692_stage_release.sh": "a release of a variant above the apply loader",
    "692_upd_stage.sh": "the nRF52 stage writer: each page erased before it is programmed",
    "692_usb_install.sh": "the apply loader over a USB install: the record survives a serial DFU and a UF2",
    "425_lora_ota_manager.sh": "the reference manager for signed updates over LoRa: what it sends and refuses",
    "435_lora_deflate_release.sh": "a release's deflate manifest and transfer, and which boards take them",
    # private streams and what a screen shows
    "280_private_streams.sh": "the private class and the location stream: only a signed subscriber over a verified broker",
    "180_display_privacy.sh": "screen privacy per posture",
    # hard radio limits: the duty cycle, and never a public preset
    "030_duty_cycle.sh": "the duty-cycle limit: airtime is counted and a send over the limit waits",
    "700_report_now_duty.sh": "report.now checks airtime before it builds a report, and waits for the duty window",
    "831_raw_duty_hold.sh": "packet.transmit: a duty hold after queueing is reported, an expired packet leaves the queue",
    "702_radio_guard.sh": "the bench radio guard: a public preset is refused, compared by number (regression)",
    # destructive or hard to undo on a board: the boot guard formats file systems, a reboot loop keeps a board down
    "725_boot_guard.sh": "the boot guard: which boots count, and when it formats ExtraFS (3) and every file system (5)",
    "727_reboot_loop.sh": "the reboot-loop guard: watchdog reboots back off up to 6 hours, and a healthy period ends the run",
}


def mutants():
    out = subprocess.run(["sh", "sim/mutate.sh", "--files"], check=True, capture_output=True, text=True).stdout
    rows = [line.split("\t") for line in out.splitlines()]
    bad = [r for r in rows if len(r) != 4]
    if bad:   # anything else on stdout would silently drop or invent mutants
        sys.exit("mutate.sh --files printed a line that is not a mutant: %r" % ("\t".join(bad[0]),))
    return [(name, topic, path, targets.split()) for name, topic, path, targets in rows]


def guarded(topic):
    """True for a mutant whose topic file (a path such as sim/mutants/160_authority.sh) is in GUARDED."""
    return topic.rsplit("/", 1)[-1] in GUARDED


def touched(changed, path):
    return any(c == path or (path.endswith("/") and c.startswith(path)) for c in changed)


def smoke_set(rows):
    """The first mutant of SMOKE_MAX topic files, an even spread from the first topic to the last."""
    firsts, seen = [], set()
    for name, topic, _, _ in rows:
        if topic not in seen:
            seen.add(topic)
            firsts.append(name)
    if len(firsts) <= SMOKE_MAX:
        return set(firsts)
    return {firsts[round(i * (len(firsts) - 1) / (SMOKE_MAX - 1))] for i in range(SMOKE_MAX)}


def main():
    mode = sys.argv[1]
    rows = list(mutants())
    if mode == "full":
        names = [r[0] for r in rows]
    elif mode == "guarded":
        names = [r[0] for r in rows if guarded(r[1])]
    else:
        changed = [l.strip() for l in open(sys.argv[2]) if l.strip()]
        new = None
        if len(sys.argv) > 3:
            new = set(re.findall(r"^\+mutate (\S+)", open(sys.argv[3]).read(), re.M))
        always, by_source = [], []
        smoke = smoke_set(rows) if any(c.startswith(SMOKE_TRIGGERS) for c in changed) else set()
        for name, topic, path, targets in rows:
            if (new is not None and name in new) or name in smoke or (new is None and touched(changed, topic)):
                always.append(name)
            elif touched(changed, path):
                by_source.append(name)
        room = max(0, SPOT_MAX - len(always))
        step = len(by_source) / room if room and len(by_source) > room else 1
        kept = {by_source[int(i * step)] for i in range(min(room, len(by_source)))}
        keep = set(always) | kept
        names = [r[0] for r in rows if r[0] in keep]
    print("\n".join(names))


if __name__ == "__main__":
    main()
