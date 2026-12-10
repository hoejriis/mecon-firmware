"""A loader board (docs/contract/LORA_UPDATES.md, "The nRF52 apply loader"): the Wio Tracker L1 Repeater and Room server linked
above the apply loader. The simulated board plays one when "<dir>.loader-board" exists (src/helpers/updates/UpdSlot.cpp): its
flash is files beside the data directory (the stage, the backup, main and the record page, at the Wio's sizes), and each start
of the node runs the loader's logic (src/helpers/updates/UpdLoader.h) over them before main, as the board's loader does.

So the whole apply runs here end to end: the image is pushed into the stage and verified, the record is armed over it, and the
reboot runs the loader, which backs main up, programs the image, verifies it and starts it on trial. The trial ends only at the
confirm; an image not confirmed goes back to the backup at the deadline, after an abnormal reset, or after three boots. A cancel
before the reboot ends the arm, so main boots untouched.

The images are self-described, as an nRF52 release image is (bin/mecon_image.py): the descriptor at 0x200 names the length, and
the trailer after it holds the SHA-256 of the bytes before it. What a node "runs" is the version "<dir>.version" declares, since
the simulator is one build; the hashes come from main's file."""
import hashlib
import os
import struct
import sys

import pytest
from test_update_install import NEW, OLD, declare, image, job_get, offer, push, stage
from test_updates import Dev, RTC

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "bin"))
import mecon_image  # noqa: E402

MAIN_SIZE = 0xEA000 - 0x2C000   # main's region on the Wio (src/loader/nrf52/LdrLayout.h)


def limage(n, seed):
    """A self-described image of about n bytes."""
    b = bytearray(image(n, seed))
    struct.pack_into("<II", b, mecon_image.IMG_DESC_OFF, mecon_image.IMG_MAGIC, mecon_image.LENGTH_UNSET)
    return mecon_image.describe(bytes(b), MAIN_SIZE)


def path(n, suffix):
    return n.dir.rstrip("/") + suffix


def main_bytes(n, size):
    with open(path(n, ".ldr-main"), "rb") as f:
        return f.read(size)


def loader_board(nodes, name, seed):
    """A loader board running OLD: its main holds a self-described image, and nothing is armed."""
    n = nodes("companion_standalone", name, seed=seed, rtc=RTC)
    open(path(n, ".loader-board"), "w").close()
    old = limage(5000, b"old-" + name.encode())
    with open(path(n, ".ldr-main"), "wb") as f:
        f.write(old)
    declare(n, OLD)
    return n, Dev(n.start()), old


def apply(n, d, img, within_s=120):
    """Pushed, verified, armed, rebooted: the loader has started img on trial. Returns (device, job)."""
    r = offer(d, stage(d, img), within_s)
    assert r["status"] == "ok" and r["result"]["state"] == "accepted", r
    job = r["result"]["job"]
    push(d, job, r["result"]["transfer_token"], img)
    assert n.wait_exit(15) == 75, "arming the record reboots into the loader"
    declare(n, NEW)
    n.start()
    return Dev(n), job


def sha(b):
    return hashlib.sha256(b).hexdigest()


def test_an_image_applies_through_the_loader_runs_on_trial_and_is_confirmed(nodes):
    n, d, old = loader_board(nodes, "la", 91)
    assert d.i.request("update.status")["result"]["running"] == {"version": OLD, "sha256": sha(old)}, \
        "the running hash is main's self-described image, trailer and all"
    img = limage(9000, b"new")
    d, job = apply(n, d, img)
    assert main_bytes(n, len(img)) == img, "the loader programmed the stage into main"
    att = {"job": job, "version": NEW, "sha256": sha(img)}
    assert d.hello["update"] == att, "the image the loader started attests"
    g = job_get(d, job)
    assert g["state"] == "awaiting-confirm", g

    n.restart()   # a plain reboot on trial: the loader counts it, and the image stays until its third boot
    d = Dev(n)
    assert main_bytes(n, len(img)) == img and job_get(d, job)["state"] == "awaiting-confirm"

    r = d.i.request("job.confirm", {"job": job})
    assert r["status"] == "ok" and r["result"]["state"] == "confirmed", r
    g = job_get(d, job)
    assert g["result"]["running"] == {"version": NEW, "sha256": sha(img)}, g
    for _ in range(3):   # confirmed: no number of boots takes it back
        n.restart()
    d = Dev(n)
    assert main_bytes(n, len(img)) == img
    assert job_get(d, job)["state"] == "confirmed"
    assert "update" not in d.hello
    assert d.i.request("update.status")["result"]["running"] == {"version": NEW, "sha256": sha(img)}


def test_the_next_apply_starts_once_the_confirmed_one_is_ended(nodes):
    """A confirmed apply leaves its record until the job is over; a new transfer ends it first, then writes the stage."""
    n, d, old = loader_board(nodes, "lb", 92)
    first = limage(7000, b"first")
    d, job = apply(n, d, first)
    assert d.i.request("job.confirm", {"job": job})["result"]["state"] == "confirmed"
    n.restart()
    d = Dev(n)
    second = limage(8000, b"second")
    r = offer(d, stage(d, second, version="v1.18.0-mecon.99.1.0"), rid="lb-second")   # its own id: request ids restart
    assert r["status"] == "ok" and r["result"]["state"] == "accepted", r
    push(d, r["result"]["job"], r["result"]["transfer_token"], second)
    assert n.wait_exit(15) == 75
    declare(n, "v1.18.0-mecon.99.1.0")
    n.start()
    d = Dev(n)
    assert main_bytes(n, len(second)) == second
    assert d.hello["update"]["sha256"] == sha(second)


def test_the_deadline_reverts_to_the_backup(nodes):
    n, d, old = loader_board(nodes, "lc", 93)
    img = limage(9000, b"new")
    d, job = apply(n, d, img, within_s=30)
    assert n.wait_exit(40) == 75, "no confirmation within the window: the device signals the deadline and reboots"
    declare(n, OLD)
    n.start()
    d = Dev(n)
    assert main_bytes(n, len(old)) == old, "the loader copied the backup back"
    g = job_get(d, job)
    assert g["state"] == "reverted" and g["result"]["running"] == {"version": OLD, "sha256": sha(old)}, g
    assert "update" not in d.hello
    r = d.i.request("job.confirm", {"job": job})
    assert r["status"] == "invalid" and r["error"] == "not-awaiting", r


@pytest.mark.timescale(10)
def test_an_abnormal_reset_on_trial_reverts(nodes):
    n, d, old = loader_board(nodes, "ld", 94)
    img = limage(9000, b"new")
    d, job = apply(n, d, img)
    n.stop()
    with open(path(n, ".reset"), "w") as f:
        f.write("Panic / exception reset\n")
    n.start()
    assert n.wait_exit(10) == 75, "a panic on trial reverts, and the loader restores the backup at the reboot"
    declare(n, OLD)
    n.start()
    d = Dev(n)
    assert main_bytes(n, len(old)) == old
    g = job_get(d, job)
    assert g["state"] == "reverted" and g["result"]["running"]["sha256"] == sha(old), g


def test_three_unconfirmed_boots_go_back_to_the_backup(nodes):
    """The loader's own bound: a new image that never reaches the confirm (it hangs, or resets before the deadline) has three
    boots. The fourth start restores the backup, whatever the image does."""
    n, d, old = loader_board(nodes, "le", 95)
    img = limage(9000, b"new")
    d, job = apply(n, d, img)   # boot 1 on trial
    for k in (2, 3):
        n.stop()
        n.start()
        assert main_bytes(n, len(img)) == img, "boot %d is still the new image" % k
        Dev(n)
    n.stop()
    declare(n, OLD)
    n.start()
    d = Dev(n)
    assert main_bytes(n, len(old)) == old, "the fourth start is the backup"
    g = job_get(d, job)
    assert g["state"] == "reverted" and g["result"]["running"]["sha256"] == sha(old), g


def test_a_cancel_before_the_reboot_leaves_main_untouched(nodes):
    import time
    n, d, old = loader_board(nodes, "lf", 96)
    img = limage(9000, b"new")
    r = offer(d, stage(d, img))["result"]
    push(d, r["job"], r["transfer_token"], img)
    end = time.time() + 5
    while job_get(d, r["job"])["state"] != "awaiting-confirm" and time.time() < end:
        time.sleep(0.02)
    c = d.i.request("job.cancel", {"job": r["job"]})
    assert c["status"] == "ok" and c["result"]["state"] == "reverted", c
    assert n.wait_exit(10) == 75, "the activation's reboot still happens"
    n.start()
    d = Dev(n)
    assert main_bytes(n, len(old)) == old, "the arm was ended: the loader started main as it was"
    assert d.i.request("update.status")["result"]["running"]["sha256"] == sha(old)
    assert "update" not in d.hello
    with open(path(n, ".ldr-backup"), "rb") as f:   # ending the arm spoils its first page, as every clear does
        assert old not in f.read(), "main was never backed up: the loader never applied"


def caps(d):
    """Every page of hello's capability list."""
    out, cursor = [], 0
    while True:
        r = d.i.request("hello", {"cursor": cursor})["result"]
        out += r["capabilities"]
        if "next" not in r:
            return out
        cursor = r["next"]


def test_hello_lists_stage_apply_only_on_a_loader_board(nodes):
    """UPDATES.md 3.1: a manager tells a board that applies a stage image by update.stage.apply in hello. A stage board
    without the loader (a release before it) only stages, and must not list it; nor must a board with no stage."""
    n, d, _ = loader_board(nodes, "lc", 97)
    assert "update.stage.apply" in caps(d)

    s = nodes("companion_standalone", "ls", seed=98, rtc=RTC)
    open(path(s, ".stage-board"), "w").close()
    assert "update.stage.apply" not in caps(Dev(s.start()))

    p = nodes("companion_standalone", "lp", seed=99, rtc=RTC)
    assert "update.stage.apply" not in caps(Dev(p.start()))
