"""A stage board (docs/contract/LORA_UPDATES.md section 8, the nRF52 apply loader): a target whose written slot is a stage,
as the Wio Tracker L1 Repeater's QSPI will be. The simulated board plays one when "<dir>.stage-board" exists. The image
crosses the radio through the reference manager (tools/lora_ota_manager.py), is verified against the manifest's digest in
the stage, and nothing activates it: the job ends `applied`, step `staged`, the node keeps running its image, and the stage
holds the image's exact bytes. A reboot mid-transfer resumes from the frame the target kept, as on any board."""
import hashlib
import time

import pytest
from test_lora_ota_manager import SCALE, Clock, held_whole, manager, wait_for
from test_update_install import NEW, OLD, image, job_get
from test_update_lora_radio import pair
from test_updates import Dev as UDev

import lora_ota_manager as lom  # noqa: E402  (tools/, on the path once test_updates is imported)


def stage_pair(nodes, ether, name, seed):
    """pair()'s target and gateway, the target then started again as a stage board."""
    n, d, g = pair(nodes, ether, name, seed)
    open(n.dir.rstrip("/") + ".stage-board", "w").close()
    n.restart()
    return n, UDev(n), g


def staged_slot(n):
    """The simulated board's written slot: the node started on slot 0, so the stage is slot 1."""
    with open(n.dir.rstrip("/") + ".ota1", "rb") as f:
        return f.read()


def check_staged(n, d, m, img):
    g = m.confirm(timeout_s=30, poll_s=0.5)
    assert g["state"] == "applied", g
    r = g["result"]
    assert r["step"] == "staged" and r["staged"] == {"version": NEW,
                                                      "sha256": hashlib.sha256(img).hexdigest()}, r
    assert r["running"]["version"] == OLD, "the running image is unchanged: %s" % r
    time.sleep(1.0)
    assert n.proc.poll() is None, "a stage board does not reboot to activate"
    assert d.i.request("hello")["result"].get("update") is None, "nothing installed attests"
    assert staged_slot(n) == img, "the stage holds the image's exact bytes"
    st = d.i.request("update.status")["result"]
    assert st["job"] is None and st["running"]["version"] == OLD, st
    told = [e["ev"] for e in d.i.request("debug.list")["result"]["entries"] if e["sub"] == "update"]
    assert told[-2:] == ["verified", "applied"], "the debug ring says it was staged: %s" % told
    return g


@pytest.mark.timescale(SCALE)
def test_a_stage_board_verifies_the_image_and_ends_staged_without_activating_it(ether, nodes):
    img = image(1200)
    n, d, g = stage_pair(nodes, ether, "sa", 84)
    m, gw, _ = manager(d, g, img, "sa", block=4)
    m.start()
    assert m.run() == "complete"
    check_staged(n, d, m, img)


@pytest.mark.timescale(SCALE)
def test_a_reboot_of_a_stage_board_mid_transfer_resumes_from_the_last_whole_page_and_ends_staged(ether, nodes):
    # A stage keeps only whole 4 KB pages across a reboot (its last page collects in RAM), so a raw transfer keeps its
    # resume point at the last frame that starts inside them. The board saves where it is every 64 frames: at frame 64
    # it has 7,360 bytes, one whole page, so it saves frame 35 (4,096 // 115). The power goes at 72 frames, and the
    # frames from 35 are sent again.
    img = image(9000)   # 79 frames
    n, d, g = stage_pair(nodes, ether, "sb", 85)
    clock = Clock()
    m, gw, _ = manager(d, g, img, "sb", block=8, now=clock)

    def log(s):
        if held_whole(s, 64):
            clock.skip(10 ** 5)   # stop after nine blocks of 8: 72 frames, past the save at 64
    m.log = log
    m.start()
    job = m.job
    assert m.run() == "paused" and m.next == 72, m.next
    clock.extra = 0.0
    n.restart()   # the power goes
    d = UDev(n)
    m.control = lom.DirectControl(d.i, d.hello["node_key"], None, prefix="sb2")
    g1 = wait_for(lambda: job_get(d, job)["state"] == "paused" and job_get(d, job), "the paused job after the reboot")
    assert g1["next"] == 4096 // 115, g1
    time.sleep(1.1)
    res = m.resume()
    assert (m.job, res["next"]) == (job, 35), res
    before = len(gw.sent)
    assert m.run() == "complete"
    assert gw.sent[before][0][0] == 35, "frames go on from the last whole page: %s" % gw.sent[before:]
    check_staged(n, d, m, img)
