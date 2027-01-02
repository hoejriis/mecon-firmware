"""tools/lora_ota_manager.py, the reference manager, against the real firmware on the simulated channel
(docs/contract/LORA_UPDATES.md sections 3 to 7 and 11): two simulated Companions, the gateway the manager drives over its
interface (rf.status, rf.bulk, the rf stream) and the target. The manager stages the manifest, offers, paces, resends and
resumes; a test breaks the channel by wrapping the gateway object the manager reads, so each loss is exactly where the test
says. Most tests send the control requests (staging, offer, job reads) over the target's own interface, which keeps their radio
time to the bulk frames; one sends them signed over the radio, through the gateway (LoraControl, the manager's default), and another
checks that the management channel does not carry them.

Nothing here has run on real radios. At 60 times real time the gateway's duty window is seeded full at its first use, so bulk
(80% of the window) has no budget for the first 12 minutes of its hour, which is about 12 real seconds: the manager waits
for it by reading rf.status."""
import base64
import hashlib
import re
import struct
import time

import pytest
from test_deployment_authority import Dev as DepDev, RTC as DEP_RTC
from test_lora_management import FAST, Radio  # noqa: F401
from test_update_install import NEW, OLD, declare, image, job_get
from test_update_lora import manifest_for, stage_parts  # noqa: F401
from test_update_lora_deflate import deflate_image
from test_update_lora_radio import Gateway as RadioGw, pair
from test_updates import RELEASE_SEED, RTC, Dev as UDev, sign

from sim.harness import CompanionClient

import lora_ota_manager as lom  # noqa: E402  (tools/, on the path once test_updates is imported)
import mecon_lora_bulk as bulk  # noqa: E402

SCALE = 60
FRAME_MS = 250   # a full frame at the fast setting the sim nodes use


class Clock:
    """The manager's estimate of the target's clock: the node's time runs SCALE times real time. skew() moves it on."""

    def __init__(self):
        self.t0, self.extra = time.time(), 0.0

    def __call__(self):
        return RTC + (time.time() - self.t0) * SCALE + self.extra

    def skip(self, s):
        self.extra += s


class Tap(lom.Gateway):
    """The manager's gateway with the channel under a test's hand: frames dropped or reordered on their way out, answers lost
    or replaced on their way back. Every call and every budget reading is kept for the test to check."""

    def __init__(self, *a, **k):
        super().__init__(*a, **k)
        self.sent = []            # (frame indices, budget read just before) per rf.bulk call
        self.polls = 0
        self.last_budget = None
        self.drop_once = set()    # frame indices lost once on their way out
        self.reverse = set()      # blocks (by first index) sent last frame first
        self.lose_answers = 0     # answers lost on their way back
        self.lose_base = set()    # block bases whose answers are lost, after the gateway relayed them, until the block is sent again
        self.replace_base = {}    # block base -> base of an earlier answer heard once instead of this block's first answer
        self.noise = {}           # first frame index of a block -> frames sent to the target just ahead of it
        self.heard = []           # every answer that came

    def status(self):
        self.polls += 1
        s = super().status()
        self.last_budget = s["bulk_budget_ms"]
        return s

    def bulk(self, frames):
        idx = [struct.unpack_from("<I", f, 5)[0] for f in frames]
        if idx and idx[0] in self.lose_base and any(idx == s[0] for s in self.sent):
            self.lose_base.discard(idx[0])
        self.sent.append((idx, self.last_budget))
        keep = [f for f, i in zip(frames, idx) if not (i in self.drop_once and not self.drop_once.discard(i))]
        if idx and idx[0] in self.reverse:
            self.reverse.discard(idx[0])
            keep.reverse()
        if not keep:
            return {"status": "ok", "result": {"queued": 0, "bulk_budget_ms": self.last_budget}}
        noise = self.noise.pop(idx[0], None) if idx else None
        if noise:   # wait until the noise and the block both fit, so the gateway never has to refuse the manager's block
            while True:
                s = super().status()
                if s["bulk_budget_ms"] >= (len(noise) + len(keep)) * FRAME_MS and s["queued"] + len(noise) + len(keep) <= 16:
                    break
                time.sleep(0.5)
            assert super().bulk(noise)["status"] == "ok"
        return super().bulk(keep)

    def answers(self):
        out = []
        for a in super().answers():
            self.heard.append(a)
            if self.lose_answers:
                self.lose_answers -= 1
                continue
            base = struct.unpack_from("<I", a, 5)[0]
            if base in self.lose_base:
                continue
            if base in self.replace_base:
                old = self.replace_base.pop(base)
                out.append(next(h for h in self.heard if struct.unpack_from("<I", h, 5)[0] == old))
                continue
            out.append(a)
        return out


# The target answers a block early when no frame of it has come for 8 s of its time (TRANSFER_QUIET_MS), which at SCALE is 133 ms
# of the host's: on a busy host a block's first answer can lack frames that are only late (CI run 1002, Issue #268). The
# manager then sends those frames again, as it should. A test must neither take that answer for the whole block nor count
# that send as one too many.
def held_whole(line, base):
    """True for the manager's log line that says every frame of the block at `base` is held."""
    got = re.match(r"block at (\d+) of \d+: (\d+) of (\d+) held$", line)
    return bool(got) and int(got[1]) == base and got[2] == got[3]


def unasked_sends(m, gw, since=0):
    """The frame indices of each rf.bulk call from number `since` on, without the resends the target asked for: exactly the
    frames a genuine answer to the block lacked, with the block's last frame at the end."""
    answers = [a for a in (bulk.check_answer(m.keys, m.job_no, raw) for raw in gw.heard) if a]
    out, block = [], []
    for idx, _ in gw.sent[since:]:
        if block and set(idx) < set(block):
            lacked = [[i for i in block if not have >> (i - block[0]) & 1] for base, _next, have in answers if base == block[0]]
            if idx in [x if block[-1] in x else x + [block[-1]] for x in lacked if x]:
                continue
        else:
            block = idx
        out.append(idx)
    return out


def manager(d, g, img, name, *, block=8, window=7200, gw=None, control=None, deflate=False, **kw):
    if deflate:   # the manifest names the deflate transfer the manager makes from the image (section 6)
        text = manifest_for(d, img, image={"size": len(img), "sha256": hashlib.sha256(img).hexdigest(), "encoding": "deflate",
                                           "transfer_size": len(bulk.deflate_transfer(img))})
    else:
        text = manifest_for(d, img)
    key = d.hello["node_key"]
    gw = gw or Tap(g.i, key, renew_s=1.0)
    control = control or lom.DirectControl(d.i, key, None, prefix=name)
    clock = kw.pop("now", None) or Clock()
    m = lom.Manager(gw, control, img, text, sign(RELEASE_SEED, text), block=block, window_s=window, now=clock,
                    frame_ms=FRAME_MS, poll_s=0.5, answer_timeout_s=kw.pop("answer_timeout_s", 12.0),
                    log=kw.pop("log", lambda s: None), **kw)
    return m, gw, clock


def finish(n, m, img, new_dev):
    """After the last block: the device verifies, activates and boots the image, which attests; the manager confirms."""
    assert n.wait_exit(15) == 75, "verified and activated: the device reboots into the image"
    declare(n, NEW)
    n.start()
    d = new_dev(n)
    assert d.hello["update"] == {"job": m.job, "version": NEW, "sha256": hashlib.sha256(img).hexdigest()}, d.hello.get("update")
    return d


def wait_for(fn, what, timeout=30.0):
    end = time.time() + timeout
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(0.2)
    raise AssertionError("no " + what)


@pytest.mark.timescale(SCALE)
def test_the_manager_moves_an_image_through_loss_reordering_a_lost_and_a_stale_answer_and_a_strangers_frames(ether, nodes):
    img = image(1200)   # 11 frames: blocks of four, 4 + 4 + 3
    n, d, g = pair(nodes, ether, "ma", 81)
    m, gw, clock = manager(d, g, img, "ma", block=4)
    m.start()
    assert m.total == 11
    # Block 0 goes out last frame first. Block 1 is preceded by a stranger's frames under the right job and indices, and
    # loses frame 5. Block 2 loses frame 9, and the answer to its first try is replaced by the old answer to block 1: a good
    # answer, for another block.
    gw.reverse.add(0)
    gw.drop_once.update({5, 9})
    other = bulk.keys(b"a stranger's token")
    gw.noise[4] = [bulk.frame(other, m.job_no, len(img), i, img[i * 115:(i + 1) * 115]) for i in range(4, 8)]
    gw.replace_base[8] = 4
    assert m.run() == "complete"
    sent = [s[0] for s in gw.sent]
    # block 0 arrived backwards, so its first answer was formed with only the frames that had come by then: the last one,
    # and sometimes the one before it (when it lands before the answer goes). Whatever that answer held, the resend is
    # exactly the frames it lacked, with the block's last frame at the end to ask for the answer again.
    assert sent[0] == [0, 1, 2, 3], sent
    first = next(bulk.check_answer(m.keys, m.job_no, a) for a in gw.heard if bulk.check_answer(m.keys, m.job_no, a)
                 and bulk.check_answer(m.keys, m.job_no, a)[0] == 0)
    held = [o for o in range(4) if first[2] >> o & 1]
    # The last frame was sent first, so it is held. How many of the others the first answer holds depends on whether they
    # reached the target before it answered: a frame that met the answer on the half-duplex channel is lost to it, so the
    # answer may hold any of 0, 1 and 2 as well. What must hold is that the answer is partial, which is why a resend follows.
    assert 3 in held and len(held) < 4, ("the last frame came first, the block is not whole", held)
    missing = [o for o in range(4) if o not in held]
    assert sent[1] == missing + ([] if 3 in missing else [3]), (held, sent)
    # block 1: frame 5 alone is missing; it goes again with the block's last frame, never the frames held
    assert sent[2:4] == [[4, 5, 6, 7], [5, 7]], sent
    # block 2: nothing is skipped on a stale answer's word. The first answer heard for it is replaced by the old answer to
    # block 1. After the wait either the whole block goes again, or, when the target's own second answer to the first try
    # came through before the wait ended, exactly the frames that genuine answer lacked and the block's last frame. In both
    # cases the stale answer's word (block 1 is complete) decides nothing: frames 8 to 10 are never skipped on it.
    # Under load an answer can also meet a frame in the air and be lost; the manager then sends the whole block again
    # (tools/lora_ota_manager.py), so block 2 may take one more send. At most two more, a bound that still fails a
    # manager that loops.
    assert 6 <= len(sent) <= 8 and sent[4] == [8, 9, 10], sent
    # Every well-formed answer the target gave for block 2 (the tap's stale stand-in is an answer for block 1, so it is
    # not among them): a resend of what any of them lacked is a resend on the target's own word.
    answers = [bulk.check_answer(m.keys, m.job_no, a) for a in gw.heard]
    genuine = [a for a in answers if a and a[0] == 8]
    ok = [[8, 9, 10]]
    for g_ in genuine:
        lacked = [8 + o for o in range(3) if not g_[2] >> o & 1]
        ok.append(lacked + ([] if 10 in lacked else [10]))
    assert all(s_ in ok for s_ in sent[5:]), (sent, ok)
    # One answer is lost on purpose (the first try's, replaced by the stale one), unless the target's own second answer to
    # that try came through before the wait ended; then nothing is lost and the resend rests on that genuine answer. Each
    # extra send above is one more lost to the air (CI run 1070 at host load 12 on 8 CPUs: lost 0, Issue #153).
    assert m.stats["stale"] == 1 and m.stats["lost"] <= len(sent) - 5, m.stats
    assert m.stats["lost"] >= 1 or genuine, ("nothing was lost, so a genuine answer for block 2 must have come", m.stats)
    assert m.stats["refused"] == 0 and m.stats["bad_answers"] == 0, m.stats
    # The image that boots hashes to the manifest's digest only if no frame was skipped on a stale answer's word.
    d2 = finish(n, m, img, UDev)
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix="ma2")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


@pytest.mark.timescale(SCALE)
def test_an_answer_the_gateway_relayed_but_the_manager_lost_is_heard_when_the_block_is_sent_again(ether, nodes):
    # The gateway heard the answer to block 4 and relayed it; it was lost between the gateway and the manager. The manager
    # sends the block again and the target answers it again: the same answer, which must not be the same packet, or the
    # gateway drops it as already seen and the manager never hears the block's answer (it stalls after its tries).
    img = image(1200)
    n, d, g = pair(nodes, ether, "mm", 92)
    m, gw, clock = manager(d, g, img, "mm", block=4)
    m.start()
    gw.lose_base.add(4)
    gw.drop_once.update({1, 2, 3})   # block 0's first answer comes early and lacks three frames, as on a busy host
    assert m.run() == "complete"
    assert [s[0] for s in gw.sent[:2]] == [[0, 1, 2, 3], [1, 2, 3]], gw.sent
    sent = unasked_sends(m, gw)
    assert sent == [[0, 1, 2, 3], [4, 5, 6, 7], [4, 5, 6, 7], [8, 9, 10]], sent
    assert m.stats["lost"] == 1 and m.stats["refused"] == 0, m.stats
    again = [a for a in gw.heard if struct.unpack_from("<I", a, 5)[0] == 4]
    whole = [a for a in again if bulk.check_answer(m.keys, m.job_no, a)[2] == 0b1111]
    assert len(whole) >= 2 and len(set(whole)) == 1, "the gateway relays the answer itself, both times: %s" % again
    d2 = finish(n, m, img, UDev)
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix="mm2")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


@pytest.mark.timescale(SCALE)
def test_a_pause_at_the_window_then_the_same_manifest_resumes_the_same_job_and_token(ether, nodes):
    img = image(1200)
    n, d, g = pair(nodes, ether, "mb", 82)
    logs = []
    clock = Clock()
    m, gw, _ = manager(d, g, img, "mb", block=4, window=1500, now=clock, log=logs.append)

    def log(s):
        logs.append(s)
        if held_whole(s, 4):   # two blocks are held: the manager's window is over
            clock.skip(10 ** 5)
    m.log = log
    m.start()
    token, job = m.token, m.job
    assert m.run() == "paused" and m.next == 8 and m.stats["paused"] == 1
    sent_before = len(gw.sent)
    # The target's own window ends too: its job is paused, not failed.
    g1 = wait_for(lambda: job_get(d, job)["state"] == "paused" and job_get(d, job), "the target's pause at its window", 60)
    assert (g1["next"], g1["frames_total"], g1["reason"]) == (8, 11, "window"), g1
    clock.extra = 0.0
    res = m.resume()
    assert (m.job, m.token, res["next"]) == (job, token, 8), "the same job and token, the frame number the target kept"
    assert res["state"] == "progress"
    assert job_get(d, job)["state"] == "progress"
    assert m.run() == "complete"
    assert unasked_sends(m, gw, sent_before) == [[8, 9, 10]], "only the rest is sent"
    assert m.stats["refused"] == 0
    assert token.hex() not in "\n".join(logs), "the token is never printed"
    d2 = finish(n, m, img, UDev)
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix="mb2")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


@pytest.mark.timescale(SCALE)
def test_a_reboot_of_the_target_mid_transfer_is_resumed_from_the_frame_it_kept(ether, nodes):
    img = image(1200)
    n, d, g = pair(nodes, ether, "mc", 83)
    clock = Clock()
    m, gw, _ = manager(d, g, img, "mc", block=4, now=clock)

    def log(s):
        if held_whole(s, 4):
            clock.skip(10 ** 5)   # stop after two blocks
    m.log = log
    m.start()
    token, job = m.token, m.job
    assert m.run() == "paused"
    clock.extra = 0.0
    n.restart()   # the power goes
    d = UDev(n)
    m.control = lom.DirectControl(d.i, d.hello["node_key"], None, prefix="mc2")
    g1 = job_get(d, job)
    assert (g1["state"], g1["reason"]) == ("paused", "manager"), g1
    kept = g1["next"]
    assert 0 <= kept <= 9
    time.sleep(1.1)
    res = m.resume()   # the manifest is not staged any more: the manager stages it again, then offers
    assert (m.job, m.token, res["next"]) == (job, token, kept), res
    before = len(gw.sent)
    assert m.run() == "complete"
    first = gw.sent[before][0][0]
    assert first == kept, "frames go on from the number the target kept: %s" % gw.sent[before:]
    assert m.stats["refused"] == 0
    d2 = finish(n, m, img, UDev)
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix="mc3")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


@pytest.mark.timescale(SCALE)
def test_cancelling_ends_the_job_and_the_slot_takes_no_more_frames(ether, nodes):
    img = image(1200)
    n, d, g = pair(nodes, ether, "md", 84)
    m, gw, clock = manager(d, g, img, "md", block=4)
    m.log = lambda s: clock.skip(10 ** 5) if held_whole(s, 0) else None
    m.start()
    assert m.run() == "paused" and m.next == 4
    r = m.cancel()
    assert r["state"] == "cancelled", r
    assert job_get(d, m.job)["state"] == "cancelled"
    time.sleep(0.5)
    assert d.i.request("update.status")["result"]["job"] is None, "the lock is released"
    r = d.i.request("update.lora.frame", {"frame": m._frame(4).hex()})
    assert r["status"] == "ok" and r["result"]["answer"] is None, "no transfer takes frames now"


@pytest.mark.timescale(SCALE)
def test_the_manager_never_queues_past_the_gateways_budget(ether, nodes):
    img = image(1200)
    n, d, g = pair(nodes, ether, "me", 85)
    m, gw, clock = manager(d, g, img, "me", block=8)
    m.start()
    assert m.run() == "complete"
    assert gw.sent and all(budget is not None and budget >= len(idx) * FRAME_MS for idx, budget in gw.sent), gw.sent
    assert m.stats["refused"] == 0, "the gateway never had to refuse a block: %s" % m.stats
    assert gw.polls > 1, "a gateway whose window starts full has no budget for the first minutes: the manager read rf.status until there was"
    assert g.status()["queued"] == 0
    for idx, _ in gw.sent:
        assert len(idx) <= lom.BLOCK_MAX
    d2 = finish(n, m, img, UDev)
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix="me2")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


# ---- a deflate transfer through the manager (section 6): the same channel, the frames of the transfer, the image inflated


def deflate_setup(nodes, ether, name, seed, **kw):
    img = deflate_image()
    _, starts = bulk.inflate_transfer(len(img), bulk.deflate_transfer(img))
    n, d, g = pair(nodes, ether, name, seed)
    m, gw, clock = manager(d, g, img, name, deflate=True, **kw)
    return n, d, g, img, starts, m, gw, clock


@pytest.mark.timescale(SCALE)
def test_the_manager_moves_a_deflate_transfer_through_loss_reordering_and_a_lost_answer(ether, nodes):
    n, d, g, img, starts, m, gw, clock = deflate_setup(nodes, ether, "mi", 88, block=8)
    m.start()
    assert m.encoding == "deflate" and m.total == bulk.frames_total(len(m.payload)) and len(m.payload) < len(img) // 10
    # The block that holds the second piece's first frame goes out last frame first, a frame of the third piece is lost once,
    # and the answer to the block after that one is lost after the gateway relayed it: the frames still reach the inflater in
    # order, each once. The layout depends on how this zlib compresses the image; what the test needs of it is checked.
    rev, lost = starts[1] - starts[1] % 8, starts[2] + 1
    after = lost - lost % 8 + 8
    assert starts[1] % 8 != 7 and rev + 8 <= starts[2] and after < m.total, ("a layout this test cannot use", starts, m.total)
    gw.reverse.add(rev)
    gw.drop_once.add(lost)
    gw.lose_base.add(after)
    assert m.run() == "complete"
    assert m.stats["refused"] == 0 and m.stats["resent"] >= 1 and m.stats["lost"] == 1, m.stats
    d2 = finish(n, m, img, UDev)   # attests the manifest's digest: the inflated image
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix="mi2")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


@pytest.mark.timescale(SCALE)
def test_a_paused_deflate_transfer_resumes_from_the_first_frame_of_the_piece_it_was_writing(ether, nodes):
    clock = Clock()
    n, d, g, img, starts, m, gw, _ = deflate_setup(nodes, ether, "mj", 89, block=8, window=1500, now=clock)
    stop_at = starts[1] + 8 - starts[1] % 8   # a block inside the second piece

    def log(s):
        if held_whole(s, stop_at):
            clock.skip(10 ** 5)
    m.log = log
    m.start()
    token, job = m.token, m.job
    assert m.run() == "paused" and m.next == stop_at + 8
    g1 = wait_for(lambda: job_get(d, job)["state"] == "paused" and job_get(d, job), "the target's pause at its window", 60)
    assert (g1["next"], g1["reason"]) == (starts[1], "window"), "the target keeps the piece's first frame: %s" % g1
    sent_before = len(gw.sent)
    clock.extra = 0.0
    res = m.resume()
    assert (m.job, m.token, res["next"], m.next) == (job, token, starts[1], starts[1]), res
    assert m.run() == "complete"
    assert gw.sent[sent_before][0][0] == starts[1], "the manager goes on from the frame the target answered: %s" % gw.sent[sent_before:]
    d2 = finish(n, m, img, UDev)
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix="mj2")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


@pytest.mark.timescale(SCALE)
def test_a_reboot_mid_deflate_transfer_resumes_from_the_first_frame_of_the_piece_it_was_writing(ether, nodes):
    clock = Clock()
    n, d, g, img, starts, m, gw, _ = deflate_setup(nodes, ether, "mk", 90, block=8, now=clock)
    stop_at = starts[2] - starts[2] % 8   # the block where the third piece starts

    def log(s):
        if held_whole(s, stop_at):
            clock.skip(10 ** 5)
    m.log = log
    m.start()
    token, job = m.token, m.job
    assert m.run() == "paused"
    clock.extra = 0.0
    n.restart()   # the power goes
    d = UDev(n)
    m.control = lom.DirectControl(d.i, d.hello["node_key"], None, prefix="mk2")
    g1 = job_get(d, job)
    assert (g1["state"], g1["reason"], g1["next"]) == ("paused", "manager", starts[2]), g1
    time.sleep(1.1)
    res = m.resume()   # the manifest is staged again first
    assert (m.job, m.token, res["next"]) == (job, token, starts[2]), res
    before = len(gw.sent)
    assert m.run() == "complete"
    assert gw.sent[before][0][0] == starts[2], gw.sent[before:]
    d2 = finish(n, m, img, UDev)
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix="mk3")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


# ---- which manifest the manager offers (section 6): a release has a raw and a deflate manifest per ESP32 variant


def release_pair(d, img):
    """A release's two manifests of one image, as .manifest.json objects: the raw one and the one that names its deflate transfer."""
    raw = manifest_for(d, img)
    deflate = manifest_for(d, img, image={"size": len(img), "sha256": hashlib.sha256(img).hexdigest(), "encoding": "deflate",
                                          "transfer_size": len(bulk.deflate_transfer(img))})
    return ({"manifest": raw, "manifest_sig": sign(RELEASE_SEED, raw)},
            {"manifest": deflate, "manifest_sig": sign(RELEASE_SEED, deflate)})


class OlderHello(lom.DirectControl):
    """The target's own interface, with update.lora.deflate taken out of hello: a target running a release from before the
    capability, which also refuses a manifest that names an encoding."""

    def request(self, op, args=None, **kw):
        r = super().request(op, args, **kw)
        if op == "hello" and r.get("status") == "ok":
            r["result"]["capabilities"] = [c for c in r["result"]["capabilities"] if c != lom.DEFLATE_CAPABILITY]
        return r


def offered(n, d, g, name, control, img, raw, deflate):
    """Chooses as the manager's command line does, sends what it chose through to the confirmation; the manager."""
    meta, transfer = lom.choose_manifest(lom.target_capabilities(control), raw, deflate)
    m = lom.Manager(Tap(g.i, d.hello["node_key"], renew_s=1.0), control, img, meta["manifest"], meta["manifest_sig"], block=8,
                    window_s=7200, now=Clock(), frame_ms=FRAME_MS, poll_s=0.5, answer_timeout_s=12.0, log=lambda s: None,
                    transfer=transfer)
    m.start()
    assert d.i.request("update.status")["result"]["job"]["job"] == m.job
    assert m.run() == "complete"
    d2 = finish(n, m, img, UDev)
    m.control = lom.DirectControl(d2.i, d2.hello["node_key"], None, prefix=name + "2")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"
    return m


@pytest.mark.timescale(SCALE)
def test_a_target_that_lists_the_deflate_capability_is_sent_the_deflate_manifest(ether, nodes):
    img = deflate_image(20000)   # one piece, mostly back-references
    n, d, g = pair(nodes, ether, "mm", 91)
    raw, deflate = release_pair(d, img)
    m = offered(n, d, g, "mm", lom.DirectControl(d.i, d.hello["node_key"], None, prefix="mm"), img, raw, deflate)
    assert (m.encoding, m.text) == ("deflate", deflate["manifest"]) and len(m.payload) < len(img) // 4


@pytest.mark.timescale(SCALE)
def test_a_target_that_does_not_list_it_is_sent_the_raw_manifest(ether, nodes):
    img = image(1200)
    n, d, g = pair(nodes, ether, "mn", 92)
    raw, deflate = release_pair(d, img)
    m = offered(n, d, g, "mn", OlderHello(d.i, d.hello["node_key"], None, prefix="mn"), img, raw, deflate)
    assert (m.encoding, m.text, m.payload) == ("raw", raw["manifest"], img)


def test_a_build_without_the_lora_update_path_does_not_list_the_capability(nodes):
    """UPD_NO_LORA stands for a build without the path (an nRF52 build): its hello, every page, does not name it, so a manager
    never offers it a deflate manifest. The build with the path lists it once."""
    off = nodes("companion_standalone_nolora", "mo", seed=93, rtc=RTC)
    declare(off, OLD)
    d = UDev(off.start())
    caps = lom.target_capabilities(lom.DirectControl(d.i, d.hello["node_key"], None, prefix="mo"))
    assert "update.offer" in caps and lom.DEFLATE_CAPABILITY not in caps, caps
    on = nodes("companion_standalone", "mp", seed=94, rtc=RTC)
    declare(on, OLD)
    d = UDev(on.start())
    assert lom.target_capabilities(lom.DirectControl(d.i, d.hello["node_key"], None, prefix="mp")).count(lom.DEFLATE_CAPABILITY) == 1


def enrolled_pair(nodes, ether, name, seed):
    """An enrolled target at the fast setting, running OLD, and the gateway beside it. `u` serves the manifest's fields."""
    n = nodes("companion_standalone", name, seed=seed, rtc=RTC, ether_path=ether.path)
    declare(n, OLD)
    n.start()
    c = CompanionClient(n)
    c.app_start()
    assert c.cli("set radio " + FAST).startswith("OK")
    c.close()
    n.restart()
    d = DepDev(n)
    assert d.provision()["status"] == "ok"
    u = UDev.__new__(UDev)
    u.hello = d.i.request("hello")["result"]
    return n, d, u, RadioGw(nodes, ether, name)


def reattach(d):
    def f(n):
        d.attach()
        return type("Booted", (), {"hello": d.i.request("hello")["result"], "i": d.i, "node_key": d.node_key})()
    return f


@pytest.mark.timescale(SCALE)
def test_a_signed_offer_and_a_signed_job_get_through_the_manager(ether, nodes):
    img = image(1200)
    n, d, u, g = enrolled_pair(nodes, ether, "mf", 86)
    signer = lom.Signer.public_test(job_base=10)
    control = lom.DirectControl(d.i, d.node_key, signer, prefix="mf")
    m, gw, clock = manager(u, g, img, "mf", block=8, control=control)
    m.start()
    assert m.job.startswith("#") and m.job_no == bulk.job_number(m.job) and m.job_no >= 10
    offer = [a for op, a in control.history if op == "update.offer"][0]
    assert "issued_at" not in offer, "a signed offer's issued_at is the signed body's"
    g1 = m.progress()   # a signed job.get
    assert (g1["state"], g1["next"], g1["frames_total"]) == ("accepted", 0, 11), g1
    assert m.run() == "complete"
    assert m.stats["refused"] == 0
    d2 = finish(n, m, img, reattach(d))
    m.control = lom.DirectControl(d2.i, d2.node_key, signer, prefix="mfx")
    assert m.confirm(timeout_s=30, poll_s=0.5)["state"] == "confirmed"


@pytest.mark.timescale(SCALE)
def test_the_manager_stages_offers_and_reads_the_job_over_the_radio_signed(ether, nodes):
    """update.manifest.part, update.offer and job.get all travel as signed requests through rf.request (LoraControl), and
    the first block goes the same way; cancelling over the radio ends the job."""
    img = image(1200)
    n, d, u, g = enrolled_pair(nodes, ether, "mg", 87)
    key = d.node_key
    signer = lom.Signer.public_test(job_base=10)
    gw = Tap(g.i, key, renew_s=1.0)
    control = lom.LoraControl(gw, key, signer, prefix="mg")
    # hello read over the radio, every page: the capability is listed there too, though it names no operation
    assert lom.DEFLATE_CAPABILITY in lom.target_capabilities(control)
    m, _, clock = manager(u, g, img, "mg", gw=gw, control=control, block=4)
    m.log = lambda s: clock.skip(10 ** 5) if held_whole(s, 0) else None
    m.start()
    assert [op for op, _ in control.history].count("update.manifest.part") == 4
    assert d.i.request("update.status")["result"]["job"]["job"] == m.job
    assert m.run() == "paused" and m.next == 4
    g1 = m.progress()   # a signed job.get, over the radio
    assert (g1["state"], g1["next"], g1["frames_total"]) == ("progress", 4, 11), g1
    assert m.cancel()["state"] == "cancelled"
    assert job_get(d, m.job)["state"] == "cancelled"
    assert m.stats["refused"] == 0


def test_an_update_operation_on_the_management_channel_is_unknown(ether, nodes):
    """Offers and staging are point to point only: on the channel every member would hear them."""
    from test_lora_management import CH, on_channel
    from test_deployment_authority import wrap
    d, m = on_channel(nodes, ether, "companion_standalone", "mh")
    for op, args, job in (("update.offer", {"manifest_sha256": "ab" * 32, "issued_at": DEP_RTC,
                                            "source": {"lora": {"block": 8, "window_end": DEP_RTC + 600}}}, 5),
                          ("update.manifest.part", {"sha256": "ab" * 32, "part": 1, "parts": 1, "data": "AA=="}, 6),
                          ("update.status", {}, 7)):
        r = m.send(d.node_key, wrap(d.node_key, op, args, job=job), slot=CH)
        assert r and r["status"] == "unknown-op", (op, r)
    r = m.send(d.node_key, wrap(d.node_key, "update.status", {}, job=8, rid="us"))
    assert r and r["status"] == "ok", "the same read, point to point, is carried: %s" % r
