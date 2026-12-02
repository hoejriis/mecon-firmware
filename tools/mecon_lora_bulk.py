#!/usr/bin/env python3
"""Image bytes over LoRa (docs/contract/LORA_UPDATES.md section 6): the reference codec for a manager, and the vectors in
test/fixtures/lora_bulk_v1.json that the firmware's src/helpers/iface/LoraBulk.cpp reproduces.

    mecon_lora_bulk.py vectors > test/fixtures/lora_bulk_v1.json    write the fixture
    mecon_lora_bulk.py check test/fixtures/lora_bulk_v1.json        recompute and compare

Every integer is little endian. Nothing here is secret: the vectors use a made-up token."""
import hashlib
import hmac
import json
import struct
import sys
import zlib

BULK_MARKER, ANSWER_MARKER = 0x1C, 0x1F
BULK_ROOM, BULK_HDR, BULK_TAG = 132, 9, 8
BULK_DATA = BULK_ROOM - BULK_HDR - BULK_TAG   # 115
ANSWER_LEN = 22


def keys(token):
    """The two keys a transfer token gives: one for bulk frames, one for block answers."""
    return (hmac.new(token, b"mecon lora bulk v1", hashlib.sha256).digest(),
            hmac.new(token, b"mecon lora answer v1", hashlib.sha256).digest())


def job_number(job_id):
    """The number bulk frames name a transfer by, as the target derives it from its job's identity: a signed request's own
    job number ("#<issuer>:<number>"), else the FNV-1a hash of the id (src/helpers/updates/UpdService.cpp, loraNumber)."""
    if job_id.startswith("#") and ":" in job_id:
        tail = job_id.rsplit(":", 1)[1]
        if tail.isdigit() and int(tail) <= 0xFFFFFFFF:
            return int(tail)
    h = 2166136261
    for b in job_id.encode():
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def frames_total(transfer_size):
    return (transfer_size + BULK_DATA - 1) // BULK_DATA


def frame_data_len(transfer_size, index):
    total = frames_total(transfer_size)
    if index >= total:
        return 0
    return BULK_DATA if index + 1 < total else transfer_size - index * BULK_DATA


def _tag(key, msg):
    return hmac.new(key, msg, hashlib.sha256).digest()[:BULK_TAG]


def frame(k, job, transfer_size, index, data):
    """One bulk frame; ValueError when `data` is not exactly what frame `index` carries."""
    if len(data) != frame_data_len(transfer_size, index) or not data:
        raise ValueError("frame %d of a %d-byte transfer carries %d bytes, not %d"
                         % (index, transfer_size, frame_data_len(transfer_size, index), len(data)))
    head = bytes([BULK_MARKER]) + struct.pack("<II", job, index) + data
    return head + _tag(k[0], head)


def check_frame(k, job, transfer_size, f):
    """The firmware's verdict on a received frame: (name, index, data)."""
    if len(f) < BULK_HDR + 1 + BULK_TAG or f[0] != BULK_MARKER:
        return "not-bulk", None, None
    fjob, index = struct.unpack_from("<II", f, 1)
    if fjob != job:
        return "other-job", None, None
    want = frame_data_len(transfer_size, index)
    if want == 0:
        return "past-end", None, None
    if len(f) != BULK_HDR + want + BULK_TAG:
        return "bad-length", None, None
    if not hmac.compare_digest(_tag(k[0], f[:BULK_HDR + want]), f[BULK_HDR + want:]):
        return "bad-tag", None, None
    return "ok", index, f[BULK_HDR:BULK_HDR + want]


def answer(k, job, base, nxt, have):
    head = bytes([ANSWER_MARKER]) + struct.pack("<III", job, base, nxt) + bytes([have])
    return head + _tag(k[1], head)


def check_answer(k, job, f):
    """(base, next, have), or None for anything but a well-formed, correctly tagged answer for `job`."""
    if len(f) != ANSWER_LEN or f[0] != ANSWER_MARKER or struct.unpack_from("<I", f, 1)[0] != job:
        return None
    if not hmac.compare_digest(_tag(k[1], f[:14]), f[14:]):
        return None
    base, nxt = struct.unpack_from("<II", f, 5)
    return base, nxt, f[13]


def image_frames(k, job, image):
    """Every bulk frame of the transfer `image` (the image itself when raw, its deflate transfer otherwise), in order."""
    return [frame(k, job, len(image), i, image[i * BULK_DATA:i * BULK_DATA + frame_data_len(len(image), i)])
            for i in range(frames_total(len(image)))]


# ------------------------------------------------------------------ a deflate transfer (section 6)

PIECE = 64 * 1024     # image bytes in one piece; each is its own raw deflate stream
WINDOW = 4096         # the farthest a back-reference reaches (zlib's windowBits 12)
WINDOW_BITS = 12


def zlib_piece(piece):
    """One piece as zlib compresses it: raw deflate, level 9, a 4 KB window."""
    c = zlib.compressobj(9, zlib.DEFLATED, -WINDOW_BITS, 9)
    return c.compress(piece) + c.flush()


def deflate_transfer(image, compress=zlib_piece):
    """The deflate transfer of `image`: each 64 KB piece (the last may be shorter) compressed as its own raw deflate stream
    whose back-references reach at most 4,096 bytes, and every piece but the last followed by zero bytes to the end of its
    frame, so each piece starts at the start of a frame."""
    out = bytearray()
    for off in range(0, len(image), PIECE):
        out += compress(image[off:off + PIECE])
        if off + PIECE < len(image):
            out += bytes(-len(out) % BULK_DATA)
    return bytes(out)


def inflate_transfer(image_size, transfer):
    """(image, the first frame of each piece) of a deflate transfer, checked as a target checks it; ValueError otherwise."""
    image, starts, at = bytearray(), [], 0
    for k in range((image_size + PIECE - 1) // PIECE):
        if at >= len(transfer):
            raise ValueError("piece %d is missing" % k)
        starts.append(at // BULK_DATA)
        # A little output at a time, so zlib reaches back only through its own 4 KB window: a back-reference beyond 4,096 bytes
        # is "too far back" here, as it would be wrong on a target.
        d = zlib.decompressobj(-WINDOW_BITS)
        got, data = bytearray(), transfer[at:]
        try:
            while not d.eof and len(got) <= PIECE:
                chunk = d.decompress(data, 256)
                got += chunk
                data = d.unconsumed_tail
                if not chunk and not data:
                    break
        except zlib.error as e:
            raise ValueError("piece %d does not inflate: %s" % (k, e))
        want = min(PIECE, image_size - k * PIECE)
        if not d.eof or len(got) != want:
            raise ValueError("piece %d inflates to %d bytes%s, not %d" % (k, len(got), "" if d.eof else " and does not end", want))
        end = len(transfer) - len(d.unused_data)
        pad_end = min(len(transfer), -(-end // BULK_DATA) * BULK_DATA)   # the end of the frame the stream ends in
        if any(transfer[end:pad_end]):
            raise ValueError("bytes after piece %d are not zero padding to its frame's end" % k)
        image += got
        at = pad_end
    if at != len(transfer):
        raise ValueError("bytes after the last piece")
    return bytes(image), starts


# Fixed-Huffman deflate (RFC 1951 section 3.2.6) with a greedy match search: slower and larger than zlib, but its bytes are
# the same on every machine, so the fixtures do not depend on the zlib a test runs with.
_LEN_BASE = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258]
_LEN_EXTRA = [0] * 8 + [1] * 4 + [2] * 4 + [3] * 4 + [4] * 4 + [5] * 4 + [0]
_DIST_BASE = [1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073]
_DIST_EXTRA = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10]


def fixed_piece(piece):
    bits, nbits, out = 0, 0, bytearray()

    def put(v, n):   # LSB first
        nonlocal bits, nbits
        bits |= v << nbits
        nbits += n
        while nbits >= 8:
            out.append(bits & 0xFF)
            bits >>= 8
            nbits -= 8

    def code(c, n):   # a Huffman code goes most significant bit first
        put(int(format(c, "0%db" % n)[::-1], 2), n)

    def sym(s):
        if s < 144:
            code(0x30 + s, 8)
        elif s < 256:
            code(0x190 + s - 144, 9)
        elif s < 280:
            code(s - 256, 7)
        else:
            code(0xC0 + s - 280, 8)

    put(1, 1)   # the last block
    put(1, 2)   # fixed Huffman codes
    heads, i, n = {}, 0, len(piece)
    while i < n:
        best_len = best_dist = 0
        if i + 3 <= n:
            for j in reversed(heads.get(piece[i:i + 3], [])[-8:]):
                if i - j > WINDOW:
                    break
                ln = 3
                while ln < 258 and i + ln < n and piece[j + ln] == piece[i + ln]:
                    ln += 1
                if ln > best_len:
                    best_len, best_dist = ln, i - j
        if best_len >= 3:
            li = max(x for x in range(29) if _LEN_BASE[x] <= best_len)
            sym(257 + li)
            put(best_len - _LEN_BASE[li], _LEN_EXTRA[li])
            di = max(x for x in range(24) if _DIST_BASE[x] <= best_dist)
            code(di, 5)
            put(best_dist - _DIST_BASE[di], _DIST_EXTRA[di])
            step = best_len
        else:
            sym(piece[i])
            step = 1
        for q in range(i, min(i + step, n - 2)):
            heads.setdefault(piece[q:q + 3], []).append(q)
        i += step
    sym(256)
    if nbits:
        out.append(bits & 0xFF)
    return bytes(out)


def vectors():
    token = bytes(range(16))
    k = keys(token)
    job, size = 0x01020304, 235            # 115 + 115 + 5: the last frame is 22 bytes, an answer's length
    image = bytes((i * 7 + 3) & 0xFF for i in range(size))
    f = [frame(k, job, size, i, image[i * BULK_DATA:i * BULK_DATA + frame_data_len(size, i)]) for i in range(3)]
    a = answer(k, job, 2, 2, 0b11)
    reflected = bytes([BULK_MARKER]) + a[1:]           # an answer heard, its marker changed, sent at the target
    last_as_answer = bytes([ANSWER_MARKER]) + f[2][1:]  # the 22-byte last frame offered to the manager as an answer
    cases = {
        "frame_0": (f[0], "ok"),
        "frame_last": (f[2], "ok"),
        "answer_as_frame": (a, "not-bulk"),
        "answer_marker_changed_as_frame": (reflected, "bad-tag"),
        "frame_short_before_last": (f[0][:-BULK_TAG - 1] + f[0][-BULK_TAG:], "bad-length"),
        "frame_long_last": (f[2][:-BULK_TAG] + b"\0" + f[2][-BULK_TAG:], "bad-length"),
        "frame_other_job": (bytes([BULK_MARKER]) + struct.pack("<I", job + 1) + f[0][5:], "other-job"),
        "frame_past_end": (bytes([BULK_MARKER]) + struct.pack("<II", job, 3) + bytes(5) + bytes(8), "past-end"),
    }
    out = {
        "contract": "docs/contract/LORA_UPDATES.md section 6",
        "token_hex": token.hex(), "job": job, "transfer_size": size,
        "image_rule": "byte i is (7 * i + 3) mod 256",
        "key_bulk_hex": k[0].hex(), "key_answer_hex": k[1].hex(),
        "frames_hex": [x.hex() for x in f],
        "answer": {"base": 2, "next": 2, "have": 3, "hex": a.hex()},
        "frame_cases": {name: {"hex": b.hex(), "verdict": v} for name, (b, v) in cases.items()},
        "answer_cases": {
            "frame_last_as_answer": {"hex": f[2].hex(), "accepted": False},
            "frame_last_marker_changed_as_answer": {"hex": last_as_answer.hex(), "accepted": False},
            "answer": {"hex": a.hex(), "accepted": True},
        },
    }
    for name, c in out["frame_cases"].items():
        got = check_frame(k, job, size, bytes.fromhex(c["hex"]))[0]
        assert got == c["verdict"], (name, got, c["verdict"])
    for name, c in out["answer_cases"].items():
        assert (check_answer(k, job, bytes.fromhex(c["hex"])) is not None) == c["accepted"], name
    return out


if __name__ == "__main__":
    if sys.argv[1:2] == ["vectors"]:
        print(json.dumps(vectors(), indent=1))
    elif sys.argv[1:2] == ["check"]:
        ok = json.load(open(sys.argv[2])) == vectors()
        print("OK" if ok else "MISMATCH")
        sys.exit(0 if ok else 1)
    else:
        sys.exit(__doc__)
