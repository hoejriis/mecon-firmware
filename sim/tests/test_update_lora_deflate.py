"""A deflate transfer over LoRa on the simulated standalone Companion (docs/contract/LORA_UPDATES.md sections 6 and 7): a
manifest whose image.encoding is "deflate" names the bytes that travel, the target inflates each piece as its frames are
written, the digest is over the inflated image, and a pause or a reboot keeps the first frame of the piece being written, from
which a resume writes that piece again.

The frames reach the target through the simulator-only operation update.lora.frame, as in test_update_lora.py. The transfers
are made by tools/mecon_lora_bulk.py (zlib, raw deflate, a 4 KB window), the manager's reference encoder, and inflated by the
firmware's copy of tinfl, the same API an ESP32 calls in its ROM."""
import base64
import hashlib
import time

import pytest
from test_update_install import NEW, job_get, start
from test_update_lora import Transfer, install_and_confirm, offer, parts_of, stage_parts, wait_for
from test_updates import RTC, Dev

import mecon_lora_bulk as bulk  # noqa: E402  (tools/, on the path once test_updates is imported)

DATA = bulk.BULK_DATA


def deflate_image(n=2 * bulk.PIECE + 5000, seed=b"dfl"):
    """An image of three pieces that deflates to about 50 frames: the ESP32 image magic, then 512-byte blocks drawn from
    three, so most of it is back-references."""
    blocks = [b"".join(hashlib.sha256(seed + bytes([k, q])).digest() for q in range(16)) for k in range(3)]
    out, i = bytearray(b"\xe9"), 0
    while len(out) < n:
        out += blocks[(i * 7 + i // 5) % 3]
        i += 1
    return bytes(out[:n])


def deflate_manifest(d, img, transfer, **over):
    image = {"size": len(img), "sha256": hashlib.sha256(img).hexdigest(), "encoding": "deflate", "transfer_size": len(transfer)}
    image.update(over)
    return d.manifest(version=NEW, image=image)


def setup(nodes, name, seed, img=None):
    img = img or deflate_image()
    tr = bulk.deflate_transfer(img)
    back, starts = bulk.inflate_transfer(len(img), tr)
    assert back == img and len(starts) == 3
    n, d = start(nodes, name, seed)
    text = deflate_manifest(d, img, tr)
    assert len(parts_of(text)) == 4, "a deflate manifest still fits four parts"
    return n, d, img, tr, starts, text


def test_a_deflate_transfer_is_inflated_as_it_is_written_and_the_inflated_image_installs(nodes):
    n, d, img, tr, starts, text = setup(nodes, "df", 71)
    r = offer(d, stage_parts(d, text), rid="df-1")
    assert r["status"] == "ok", r
    res = r["result"]
    total = bulk.frames_total(len(tr))
    assert (res["size"], res["transfer_size"], res["encoding"], res["frame_bytes"], res["frames_total"], res["next"]) == \
        (len(img), len(tr), "deflate", 115, total, 0), res
    t = Transfer(d, tr, res, "df-1")   # the frames index the bytes that travel, never the inflated image
    # job.get's next is where a resume would start: the first frame of the piece being written.
    seen = set()
    base = 0
    while base < total:
        end = min(base + 8, total)
        assert t.block(base) == (base, end, (1 << (end - base)) - 1)
        if end < total:   # once whole, the job's transfer state is spent and the read-back runs
            g = job_get(d, "df-1")
            assert g["next"] in starts, g
            seen.add(g["next"])
        base = end
    assert set(starts[1:]) <= seen, (starts, seen)
    install_and_confirm(n, img, "df-1")   # the image that boots hashes to the manifest's digest: the inflated bytes


@pytest.mark.timescale(10)
def test_a_pause_keeps_the_piece_being_written_and_a_resume_in_the_same_boot_writes_it_again(nodes):
    n, d, img, tr, starts, text = setup(nodes, "dp", 72)
    res = offer(d, stage_parts(d, text), window=40, rid="dp-1")["result"]
    t = Transfer(d, tr, res, "dp-1")
    upto = starts[1] + 6 - (starts[1] + 6) % 8   # into the second piece, at a block's end
    for base in range(0, upto, 8):
        assert t.block(base) == (base, base + 8, 0xFF)
    assert upto > starts[1]
    g = wait_for(lambda: job_get(d, "dp-1")["state"] == "paused" and job_get(d, "dp-1"), "pause at the window")
    assert (g["next"], g["reason"]) == (starts[1], "window"), "the second piece's first frame, not the frame the transfer reached: %s" % g
    assert t.send(upto) is None and job_get(d, "dp-1")["next"] == starts[1], "a frame that arrives while paused is dropped"
    time.sleep(1.1)
    r = offer(d, stage_parts(d, text), window=7200, rid="dp-2")   # a new request (the first one's answer is kept for its id)
    assert r["status"] == "ok", r
    again = r["result"]
    assert (again["job"], again["transfer_token"], again["next"], again["encoding"]) == ("dp-1", res["transfer_token"], starts[1], "deflate"), again
    t = Transfer(d, tr, again, "dp-1")
    t.run(starts[1])
    install_and_confirm(n, img, "dp-1")


@pytest.mark.timescale(10)
def test_a_pause_then_a_reboot_keeps_the_pieces_first_frame_until_the_same_manifest_resumes_it(nodes):
    n, d, img, tr, starts, text = setup(nodes, "dr", 73)
    res = offer(d, stage_parts(d, text), window=40, rid="dr-1")["result"]
    t = Transfer(d, tr, res, "dr-1")
    upto = starts[2] + 2 - (starts[2] + 2) % 8
    for base in range(0, upto, 8):
        assert t.block(base) == (base, base + 8, 0xFF)
    wait_for(lambda: job_get(d, "dr-1")["state"] == "paused", "pause at the window")
    n.restart()
    d = Dev(n)
    g = job_get(d, "dr-1")
    want = starts[2] if upto > starts[2] else starts[1]
    assert (g["state"], g["next"], g["reason"]) == ("paused", want, "window"), g
    time.sleep(1.1)
    r = offer(d, stage_parts(d, text), window=7200, rid="dr-2")
    assert r["status"] == "ok", r
    again = r["result"]
    assert (again["job"], again["transfer_token"], again["next"]) == ("dr-1", res["transfer_token"], want), again
    t = Transfer(d, tr, again, "dr-1")
    t.run(want)
    install_and_confirm(n, img, "dr-1")


def test_a_reboot_in_the_middle_of_a_piece_goes_on_from_that_pieces_first_frame(nodes):
    n, d, img, tr, starts, text = setup(nodes, "dc", 74)
    res = offer(d, stage_parts(d, text), rid="dc-1")["result"]
    t = Transfer(d, tr, res, "dc-1")
    upto = starts[1] + 12 - (starts[1] + 12) % 8
    for base in range(0, upto, 8):
        assert t.block(base) == (base, base + 8, 0xFF)
    assert t.send(upto) is None
    n.restart()   # the power goes in the middle of the second piece
    d = Dev(n)
    t.d = d
    g = job_get(d, "dc-1")
    assert (g["state"], g["reason"], g["next"]) == ("paused", "manager", starts[1]), "the piece's first frame was kept as it started: %s" % g
    time.sleep(1.1)
    r = offer(d, stage_parts(d, text), rid="dc-2", window=7200)
    assert r["status"] == "ok", r
    again = r["result"]
    assert (again["job"], again["next"]) == ("dc-1", starts[1]), again
    t = Transfer(d, tr, again, "dc-1")
    t.run(starts[1])
    install_and_confirm(n, img, "dc-1")


def test_a_corrupt_stream_fails_the_job_and_frees_the_slot(nodes):
    n, d, img, tr, starts, text = setup(nodes, "dx", 75)
    bad = bytearray(tr)
    bad[starts[1] * DATA] |= 0x06   # the second piece's first block has the reserved type: no deflate stream starts so
    res = offer(d, stage_parts(d, text), rid="dx-1")["result"]
    t = Transfer(d, bytes(bad), res, "dx-1")   # frames the manager tagged: only the stream is wrong
    first = starts[1] - starts[1] % 8
    for base in range(0, first, 8):
        assert t.block(base) == (base, base + 8, 0xFF)
    for i in range(first, first + 8):   # the block that holds the corrupt piece's first frame
        t.send(i)
    base = first + 8
    g = wait_for(lambda: job_get(d, "dx-1")["state"] == "failed" and job_get(d, "dx-1"), "the job to fail")
    assert g["result"]["error"] == "inflate-failed", g
    assert d.i.request("update.status")["result"]["job"] is None, "the lock is released"
    assert t.send(base) is None, "no transfer takes frames now"


def test_a_transfer_that_inflates_to_another_image_fails_its_digest_and_activates_nothing(nodes):
    img = deflate_image()
    other = deflate_image(seed=b"other")
    assert len(other) == len(img) and other != img
    n, d = start(nodes, "dd", 76)
    tr = bulk.deflate_transfer(other)
    text = deflate_manifest(d, img, tr)   # the manifest's digest is the first image's; the transfer inflates to the second
    res = offer(d, stage_parts(d, text), rid="dd-1")["result"]
    t = Transfer(d, tr, res, "dd-1")
    t.run(0)
    g = wait_for(lambda: job_get(d, "dd-1")["state"] == "failed" and job_get(d, "dd-1"), "the read-back to fail")
    assert g["result"]["error"] == "digest-mismatch", g
    time.sleep(1)
    assert n.proc.poll() is None, "nothing activated, so no reboot"


def test_a_manifest_names_raw_or_deflate_and_nothing_else(nodes):
    img = deflate_image()
    tr = bulk.deflate_transfer(img)
    n, d = start(nodes, "dm", 77)
    sha = hashlib.sha256(img).hexdigest()
    for image, ok in (({"size": len(img), "sha256": sha, "encoding": "zstd", "transfer_size": len(tr)}, False),
                      ({"size": len(img), "sha256": sha, "encoding": "deflate"}, False),
                      ({"size": len(img), "sha256": sha, "encoding": "raw", "transfer_size": len(tr)}, False),
                      ({"size": len(img), "sha256": sha, "encoding": "raw"}, True),
                      ({"size": len(img), "sha256": sha, "encoding": "deflate", "transfer_size": len(tr)}, True)):
        r = d.stage(d.manifest(version=NEW, image=image))
        assert (r["status"] == "ok") == ok, (image, r)
        if not ok:
            assert (r["status"], r["error"]) == ("invalid", "bad-manifest"), (image, r)
        time.sleep(1.1)   # one stage a second
    # Sizes no deflate transfer of this image can have (fewer frames than pieces): the offer is refused, nothing opens.
    text = d.manifest(version=NEW, image={"size": len(img), "sha256": sha, "encoding": "deflate", "transfer_size": 200})
    r = offer(d, stage_parts(d, text), rid="dm-1")
    assert (r["status"], r["error"]) == ("invalid", "bad-manifest"), r
    assert d.i.request("update.status")["result"]["job"] is None


def test_a_push_of_a_deflate_manifest_carries_the_image_itself(nodes):
    """image.encoding is how a LoRa transfer carries the image: a push (and a download) always sends the image as it is."""
    img = deflate_image()
    n, d = start(nodes, "du", 78)
    text = deflate_manifest(d, img, bulk.deflate_transfer(img))
    msha = stage_parts(d, text)
    r = d.i.request("update.offer", {"manifest_sha256": msha, "source": {"push": True}, "confirm": {"within_s": 120}}, rid="du-1")
    assert r["status"] == "ok" and "encoding" not in r["result"], r
    tok = r["result"]["transfer_token"]
    off = 0
    while off < len(img):
        piece = img[off:off + 2304]
        c = d.i.request("update.chunk", {"job": "du-1", "token": tok, "offset": off, "data": base64.b64encode(piece).decode()})
        assert c["status"] == "ok", c
        off = c["result"]["next"]
    install_and_confirm(n, img, "du-1")


@pytest.mark.timescale(10)
def test_cancelling_a_paused_deflate_transfer_ends_it_and_frees_the_lock(nodes):
    n, d, img, tr, starts, text = setup(nodes, "dk", 79)
    res = offer(d, stage_parts(d, text), window=20, rid="dk-1")["result"]
    t = Transfer(d, tr, res, "dk-1")
    assert t.block(0) == (0, 8, 0xFF)
    wait_for(lambda: job_get(d, "dk-1")["state"] == "paused", "pause at the window")
    r = d.i.request("job.cancel", {"job": "dk-1"})
    assert r["status"] == "ok" and r["result"]["state"] == "cancelled", r
    time.sleep(0.5)
    assert d.i.request("update.status")["result"]["job"] is None, "the lock is released"
    assert t.send(8) is None, "no transfer takes frames now"
    time.sleep(1.1)
    r = offer(d, stage_parts(d, text), rid="dk-2")   # a new offer is held back only by the 60 s limit, not by the cancelled job
    assert (r["status"], r["error"]) == ("busy", "rate"), r
