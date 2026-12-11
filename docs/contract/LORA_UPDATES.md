# Signed firmware updates over LoRa

> **Status: version 0 (2026-11-23), in the ESP32 builds since v0.3.21 and in the simulator; not run on real radios, so nothing here is bench-verified.** Built: the bulk frame and answer codec (`LoraBulk`), the target's transfer state (`LoraTransfer`), the target side of the transfer (`update.manifest.part`, an `update.offer` with `source.lora`, the `paused` state and its resume, the writing of the slot with durable `next`, and the verify, activate and confirm a push has), the target's radio side (a point-to-point bulk frame goes to the transfer, a bulk frame on the management channel is dropped and counted, block answers go back to the peer the frames came from through the duty window), and the gateway's `rf.bulk` and `rf.status` with the 80% bulk ceiling, the carrying of `update.manifest`, `update.manifest.part`, `update.offer` and `update.status` over the radio, point to point only, in builds with the path, and the reference manager with its fixtures and simulator tests (section 11); the manager's control requests use the radio (`LoraControl`) by default, with `--target-port` as an option. Since v0.4.0: a deflate transfer (sections 6 and 7), which a manifest names with `image.encoding` and `image.transfer_size`, inflated by the target as it writes, in the firmware, the reference manager, the fixtures and the simulator; the release workflow publishes a deflate manifest and transfer for each ESP32 variant (section 6, "In a release"). Not built: the fast preset (an offer naming a preset is `unsupported`), and nRF52. It extends the [signed update](UPDATES.md)
> lifecycle to a LoRa delivery path and [management over LoRa](LORA_MANAGEMENT.md) to carry image bytes. It is written to
> be agreed between this firmware and a public manager (the reference Backend), before either implements it. Section 12
> lists what is still open. Over LoRa the target carries `update.manifest`, `update.manifest.part`, `update.offer` and `update.status`, point to point only and in builds that have the path (section 8).

## 1. What this adds, and what it does not

- **Adds:** one more delivery source for an update job, `{"lora": {...}}`, beside `push` and `url` (UPDATES section 6). The
  same release manifest, the same preflight, the same job, activation, attestation, confirmation and revert (UPDATES
  sections 4 to 7). Only the way the image bytes and the manifest reach the target is new.
- **Does not add:** a new authority, a new signing key, any automatic rollout, any relaying of images by repeaters to
  each other, or any change to who may offer an update (UPDATES section 5: a member's signature). A device never starts
  an update by itself.
- **Decided by the project owner (2026-11-23):** the path is enabled on every board that can hold an image, like other
  capabilities, and claimed as hardware-verified only where the bench has shown it (section 8). A transfer may use one
  fixed fast preset, named in the signed offer, with an automatic revert (section 9).

## 2. Parties

| Party | Is | Does |
|---|---|---|
| **Manager** | a Backend, or the standalone reference manager (section 11) | holds the signed offer and the image, decides when and where, paces the transfer, reads progress, confirms |
| **Gateway** | a MECON Companion the manager reaches over USB, BLE or a broker | relays LoRa frames between the manager and the target, one hop, and nothing else: it holds no image, decides nothing, and is never authority (LORA_MANAGEMENT section 2) |
| **Target** | an enrolled MECON device in Normal posture | verifies the offer and the manifest, takes the image, verifies its digest, activates, attests |

The gateway reuses `rf.request` (OPERATIONS) for signed requests, and adds one relay operation for bulk frames
(section 6). A Repeater is not a gateway in this version.

## 3. The transfer, step by step

1. **Stage the manifest.** The manager sends the release manifest to the target in parts (section 5). The target
   reassembles it, checks the release signature and its own target fields at once, as `update.manifest` does (UPDATES
   section 8), and keeps it in a staging slot by its hash.
2. **Offer.** The manager sends a signed `update.offer` with `source: {"lora": {...}}` (section 4) over the point-to-point
   path. Preflight runs as for any offer. The result carries the job, the transfer token and the transfer's shape.
3. **Transfer.** The manager sends the image in blocks of bulk frames through the gateway (section 6). After each block
   the target answers which frames it holds. The manager re-sends only the missing frames.
4. **Pause and resume.** A transfer pauses at the window's end, when the duty window is full, or when the manager stops.
   A same-job re-offer resumes it (section 7).
5. **Verify, activate, attest, confirm.** Exactly UPDATES section 7. The manager reads the result with a signed `job.get`
   over LoRa, or over any other link the target has.

## 4. The offer

`update.offer {"manifest_sha256", "source": {"lora": {"block": 8, "window_end": <unix s>, "preset": <optional>}},
"confirm": {"within_s"}}`, signed by a member, with a `job_id`, point to point only. The offer carries the request's own signed
`issued_at` (AUTHORITY section 3.3: one of the six bound fields, at the request object's top level beside `op` and `args`), and the
window is measured from it. An unsigned offer (the cable of a device with no Deployment record) may give `issued_at` in `args`
instead; a signed offer whose `args` carry an `issued_at` that differs from the body's is `invalid`, `bad-args`. One is required
with `source.lora`. *(Since v0.3.21.)*

- `block` (**required**): bulk frames per block, 1 to 8; any other value, or no value, is `invalid`, `bad-args`. The target answers once per block (section 6). A `source.lora` with any key beside `block`, `window_end` and `preset` is `invalid`, `bad-args` too, and so is a `source` that names another source as well.
- `window_end` (**required**): the time after which the target takes no more bulk frames for this job, and pauses
  (section 7). It puts the project owner's night window into the signed request, so a manager that stops or loses its
  clock cannot keep a transfer running into the day. Missing, already past, or more than 12 hours after the offer's
  `issued_at` is `invalid`, `bad-args`. The target also bounds it by its own monotonic clock: the window ends at the
  earlier of `window_end` and the offer's receipt plus (`window_end` − `issued_at`). A wrong device clock can therefore
  only shorten a window, never lengthen it.
- `preset`: only if section 9 allows it. The fast preset is a later slice: until it is built any `preset` is `refused`, `unsupported`. It is read after the rest of `source.lora`, so a malformed one is `invalid` first.
- The answer, `{"job", "state": "accepted", "transfer_token", "size", "transfer_size", "encoding", "next": 0,
  "frame_bytes", "frames_total"}` (`encoding` is the manifest's `image.encoding`, `"raw"` or `"deflate"`, section 6), travels only point to point, in a result that is itself signed when the target is
  enrolled. `size` is the image as it will run; `transfer_size` the bytes that travel (equal to `size` unless
  `encoding` is `deflate`); `frames_total` is `transfer_size` divided by `frame_bytes`, rounded up. Frames index the
  transferred bytes, never the inflated image.
- **The token is the manager's to keep.** A Backend keeps it with the job, encrypted at rest, and deletes it when the
  job ends. A manager that lost it resumes with a re-offer (section 7), which answers the same token.

An offer over LoRa is refused `unsupported-source` on a board that does not offer this path (one that installs through its
bootloader, the nRF52, or has no second image slot), with `invalid`, `bad-args` for a malformed `source.lora`, and as any
update offer otherwise (UPDATES sections 4 to 6). The checks of this section come before preflight, which then runs as for a
push, rate limit and all. The one-job lock (OPERATIONS section 3.3) holds: while the transfer is open or paused, no other
state-changing job runs. For a deflate transfer (section 6) preflight's heap step asks for the inflater too, about 15 KB on
ESP32 on top of a push's 20 KB, and an offer whose `transfer_size` holds fewer frames than the image has pieces is `invalid`,
`bad-manifest`, before anything changes.

## 5. Staging the manifest

A signed stage of the longest manifest is about 1,480 bytes, more than the 1,024 bytes a LoRa message holds
(LORA_MANAGEMENT section 4). The manifest carries its own release signature, so its parts need no Deployment signature:

- `update.manifest.part {"sha256", "part", "parts", "data"}`: `sha256` of the manifest text as UPDATES section 8 keys it,
  at most 4 parts, `part` counted from 1 to `parts`, `data` canonical base64 of at most 176 bytes. The parts, joined in order of
  `part`, are the manifest text followed by its 64-byte signature (raw), so the longest is 640 + 64 = 704 bytes in four parts
  of 176. A joined text whose SHA-256 is not `sha256` is `invalid`, `bad-args`, and the parts are spent. *(Since v0.3.21.)* It is a **signed** request like every request over LoRa (LORA_MANAGEMENT
  section 2), and carries a `job_id` like every signed request that is not one of the plain reads (AUTHORITY section 7.1), so each part
  takes a number of the member's sequence. The parts are carried over LoRa point to point, as are `update.manifest`, `update.offer` and
  `update.status`, and never on the management channel.
- The target reassembles in a RAM slot keyed by `sha256`, then runs exactly what `update.manifest` runs. A part for
  another hash, or a part count that changes, discards the slot (the new part starts a new one); a part held already is
  replaced; parts may arrive in any order. While parts are missing it answers `{"sha256", "part", "parts", "held"}`, the
  parts held now; with the last it answers what `update.manifest` answers, `{"sha256", "version", "preflight"}`. A part costs no
  signature check, so only the staging, which the last part runs, counts against the one-stage-a-second limit (`busy`, `rate`);
  the parts stay for the same last part to be sent again. A refused staging (a wrong signature or target) spends the parts.
- `update.manifest` itself (the whole manifest in one message) is also offered over LoRa for a manifest short enough to
  fit.
- A manifest that names a deflate transfer (section 6) carries two more fields in `image`, at most 46 bytes, and is held to
  the same 640, so it still fits four parts; the release manifests of v0.3.24 measure 525 to 561 bytes without them.

## 6. Bulk frames

The image travels as raw bytes, never as base64 or JSON, because on LoRa every byte is airtime.

- **The frame.** A bulk frame travels in the same native anonymous datagram as a request frame (LORA_MANAGEMENT
  section 4), point to point only. After the datagram's 4-byte tag, its 132 bytes hold: a marker byte of its own
  (`0x1C`, so neither a request frame (`0x1D`), a compact report (`0x1E`) nor a native request is ever read as one), the job number (4 bytes, little
  endian), the frame's index in the transfer (4 bytes), the image bytes, and an 8-byte tag. So `frame_bytes` is
  **115**: 132 − 1 − 4 − 4 − 8. Every frame but the last carries exactly 115 bytes, and the last exactly
  `transfer_size` − index × 115. A frame of any other length is dropped and counted, never written.
- **The tag.** HMAC-SHA-256 under a key derived from the transfer token for this direction only
  (`K_bulk = HMAC-SHA-256(token, "mecon lora bulk v1")`), over the marker, the job number, the index and the bytes, cut
  to 8 bytes. The token itself never goes on the air. A frame with a wrong tag is dropped and counted, never answered, so a stranger's frames
  cost the target nothing it can be made to multiply (LORA_MANAGEMENT section 7). Integrity of the whole is still the
  manifest's digest; the tag only keeps strangers' frames out of the slot.
- **Blocks.** The manager sends up to `block` frames, then waits. The target answers in one reply frame, binary as
  the bulk frames are: marker `0x1F`, the job (4 bytes), `base` (4), `next` (4), `have` (1 byte, a bitmask) and an
  8-byte tag over the marker and those fields under a key of its own
  (`K_answer = HMAC-SHA-256(token, "mecon lora answer v1")`): 22 bytes, where a signed JSON result would take two or three reply frames. `base` is
  the frame index the block starts at, and bit i of `have` is frame `base` + i, so an answer that arrives late is
  never read against a later block. The answer needs no Deployment signature: a forged one can only make the manager
  send frames again or skip ahead, and the manifest's digest still decides what is activated. Missing frames are sent
  again; held frames are never written twice. A resend of the block just answered gets that block's answer again (its `base`), so a lost answer costs one block of airtime, not the transfer. An answer the target sends again unchanged (the same 22 bytes as one of the last 16 it sent, for any block) carries a repeat count, 4 bytes that are never zero and never the same twice while the transfer is open, right after the answer in the reply datagram's padding: the same bytes would make the same packet, which the gateway and every repeater that carried the first drop as already seen, so a manager that lost the first on its own side would never hear it again. A first answer has no count, as before. *(On `main`, not yet in a release:)* the comparison covers the last 16 answers, not only the last one for the block, because a pause drops the frames held in RAM and an earlier answer can come round again after the resume. The counts start at a random value each time the transfer opens, so after a reboot they are not the counts sent before it. The answers sent before a reboot are not remembered, so the first answer after one goes plain even when it equals an earlier answer. If a gateway drops it as already seen, the manager sends the block again, and that answer carries a count. A block's answer is the only traffic the target originates during a
  transfer. The progress a manager reports to people comes from a signed `job.get` (section 7).
- **Neither direction can stand in for the other.** The two kinds have different markers, the marker is inside each
  tag, and each kind has its own key. So a captured block answer sent back at the target is not a bulk frame, and a
  short last frame is not an answer. (A shared key and marker would have let anyone who heard one answer write its 13
  bytes into the image at `base`, spoiling the transfer for its digest to catch only at the end.)
- **The gateway.** `rf.bulk {"to", "frames": [<base64 of one frame>, ...]}` on the Companion: queues the frames for the
  target, sends them through the duty window, and returns at once with `{"queued", "bulk_budget_ms"}`: the frames now
  waiting, and the airtime bulk may still spend in the current hour before the reserve (section 9). `rf.status` reads
  the same two figures without queuing anything, so a manager paces itself instead of filling the queue. The gateway
  never reads or keeps the frames. On the USB link to the manager they are base64; on the air they are not. *(Since v0.3.21.)* Each frame is at most 132 bytes and starts with the bulk marker, at most 8 to a call, else `invalid`,
  `bad-args`; the queue holds 16 frames for one node at a time; frames that would exceed `bulk_budget_ms` (or the queue) are
  all refused, `busy`, with nothing queued; frames that wait ten minutes are dropped. `bulk_budget_ms` is the 80% ceiling of
  the duty window (section 9) less the airtime already used in the hour and less that of the frames queued, so a node that
  has just booted, whose window starts full, has none for the first 12 minutes. A block answer from the node comes back on the
  `rf` stream as `{"from", "answer"}`: the 22 bytes in base64, as they came, never decoded or changed. The gateway takes a reply
  datagram as an answer when it starts with the answer marker and, after the 22 bytes and a repeat count, holds only zeros; the
  repeat count is not relayed. (A gateway from before the repeat count takes only an answer followed by zeros, so it drops a
  repeated one, as it dropped the same packet before.)
- **At the target.** A point-to-point datagram whose payload starts with `0x1C` goes to the transfer, never into the request
  reassembly; any other marker keeps its path. A bulk frame on the management channel (a group datagram) is dropped and counted
  (`dropped_group_bulk` in `status.get`'s `lora`): image bytes travel point to point only. The datagram's encryption pads the
  frame with zeros to whole 16-byte blocks, so a frame is heard up to 15 bytes longer than it is; the target takes off exactly
  that padding, when it is zeros, before it checks the length. The peer, its key and its path are taken from each frame whose
  tag is good, and block answers go to that peer as one reply packet, through the duty window; with no room the answer stays
  pending and the transfer pauses `duty` after 10 minutes (section 7). A reply with no known way back may flood, since the tag
  has shown the frames are the manager's.
- **Writing.** On ESP32 the target writes into the inactive slot as frames arrive in order, and keeps out-of-order frames
  of the current block in RAM until the gap is filled (at most `block` × `frame_bytes`). On nRF52 see section 8.
- **Deflate.** A manifest may name a deflate-compressed transfer (`image.encoding: "deflate"`, with `transfer_size`). The
  target inflates as it writes, and the digest is over the inflated image, which is what runs. Section 12 holds the
  question of page-level deltas. *(Since v0.4.0.)*
  - **The manifest.** `image.encoding` is `"raw"` (the default, when it is absent) or `"deflate"`; anything else, in any
    case, is `bad-manifest`. `image.transfer_size` is the bytes that travel, 1 to 16 MB: required with `"deflate"`, and with
    `"raw"` allowed only equal to `size`. A `bootloader-dfu` manifest that names `"deflate"` is `bad-manifest`. The encoding
    is how a LoRa transfer carries the image: a push or a download (UPDATES section 6) always carries the image as it is, under
    the same manifest. A running image older than these fields refuses a manifest that carries them, `bad-manifest`, at
    staging, as UPDATES section 4 refuses any key it does not list.
  - **The transfer.** The image is cut into pieces of 65,536 bytes (the last may be shorter). Each piece is compressed as its
    own raw deflate stream (RFC 1951, no zlib or gzip wrapper) whose back-references reach at most 4,096 bytes (zlib's
    `windowBits` 12), and every piece but the last is followed by zero bytes to the end of its frame, so each piece starts at
    the start of a frame. The last piece's stream ends the transfer. Frames index these bytes, never the inflated image. A
    release image deflates to about two thirds of its size this way: the Heltec V3 repeater of v0.3.24, 1,599,952 bytes, is
    1,060,917 bytes in 9,226 frames, 2.8% more than one raw deflate stream with zlib's full 32 KB window (1,031,818).
  - **At the target.** Frames are inflated in order as they are written (the frames of a block that arrive early wait in RAM
    as raw ones do), through a 4 KB ring, by tinfl: in the chip's ROM on ESP32, and a copy of the same code (miniz 2.1.0) on
    the simulated board. The inflater and its ring, about 15 KB of heap on ESP32, are held only while the transfer is open.
    The transfer fails, `failed`, `error: "inflate-failed"`, and the slot is erased, when a stream does not inflate, a piece
    inflates to more or fewer bytes than it holds, a byte after a piece's stream is not zero, a frame follows the last piece,
    or the last frame leaves the image short. A stream that inflates to another image of the right size is the digest's to
    refuse (`digest-mismatch`, UPDATES section 7).
  - **Which targets take it.** A build that takes a deflate transfer lists `update.lora.deflate` among `hello`'s capabilities.
    It names no operation, so `hello` lists it on every link, LoRa included (on LoRa the list is paged at about 700 bytes and
    it comes after the operations). A manager offers a manifest that names `"deflate"` only to a target that lists it, and
    the raw manifest to any other: a target that does not list it may refuse the deflate one at staging (`bad-manifest`).
    A build without the LoRa path (section 8) does not list it. *(Since v0.4.0.)*
  - **In a release.** The raw manifest of each variant stays as it is, so every running image can stage it. Each ESP32
    variant (kind `app`) also gets a second signed manifest, `<variant>-<version>.deflate.manifest.json`, which is the raw
    one with `image.encoding` `"deflate"` and `image.transfer_size` added and nothing else changed, and the transfer itself,
    `<variant>-<version>.deflate`. The update set's index lists both in the variant's entry (UPDATES section 3.1). The
    release workflow makes the transfer with `tools/mecon_release_set.py` (zlib, through `tools/mecon_lora_bulk.py`) and
    refuses the release unless it inflates, as a target checks it, to the image's digest; the hosted check before the
    draft release is made checks it again from the published files. An nRF52 variant has neither. *(From the first release
    after this change.)*

## 7. Pause, resume, deadlines

- **Pauses are a state, not a failure.** `paused` is a non-final job state with a `reason`: `window` (the window
  ended), `duty` (the target's duty window had no room for a block answer for 10 minutes), `manager` (no bulk frame
  for 30 minutes). `job.get` on an open or paused LoRa transfer reports `next`, `frames_total`, `window_end` and, when
  paused, `reason`.
- **What a pause keeps.** On ESP32 the slot as written so far and `next`, in the job's entry, so a pause survives a
  reboot of the target. This is a change from the private 0.9x line, which kept a partial download in RAM only. The job's entry
  also keeps the token and the manifest's hash (in the private bytes of the job table's entry, never in a read). A transfer that
  is open when the target reboots comes back `paused`, reason `manager`, with the `next` last kept, which is saved every 64
  frames and at a pause; frames after it are sent again, and writing them again rewrites the same bytes. The slot is reopened
  where the kept `next` ends without erasing what is there: a sector is erased only when a write first reaches its start.
- **A deflate transfer** cannot start again at any frame: an inflater's state is not kept. Its `next`, in the job's entry and
  in `job.get`, is the first frame of the piece being written (or of the next one, once a piece's stream has ended), kept
  with the piece's number, and saved as each piece starts and at a pause. A pause lets the inflater go, so a resume in the same
  boot and one after a reboot are the same: the slot is reopened at 65,536 bytes times the piece's number, the offer's answer
  carries that `next`, and the frames of that piece are sent and written again (on NOR flash the same bytes). A pause or a
  reboot therefore costs at most one piece's frames again, about 380 for a 64 KB piece of a release image. The block answers
  carry the live `next` as for a raw transfer. *(Since v0.4.0.)*
- **Resume.** A new signed `update.offer` naming the same manifest, with a later `window_end`, while the job is paused,
  resumes it: same job, same token, `next` as kept; the answer is the offer's answer, with `next` as it stands. A signed request
  cannot reuse a job number (AUTHORITY section 8), so a resume is matched by the manifest's hash under any newer `job_id`, and
  the answer names the original job and carries its original token. The bulk frames keep the original job's number: frames numbered
  for the resuming request are another transfer's and are dropped. (*Since v0.3.21.*) The manifest has to be staged again after a reboot. A
  window that is not later is `invalid`, `bad-args`, and changes nothing. Any other offer supersedes it (UPDATES section 7).
  The resume skips the 60 s limit on offers, which protects the slot from being erased, since it erases nothing.
- **The job.** `job.get` on an open or paused transfer adds `next`, `frames_total`, `window_end` and, paused, `reason`. A paused
  job is open, so it keeps the one-job lock, and `job.cancel` ends it `cancelled` and erases the slot.
- **Deadlines.** A paused job ends `failed`, `stalled`, after 7 days without a resume, and the slot is erased. The days are
  counted as running time in the job's entry, saved hourly (not every half minute, which would wear the flash), so a reboot does
  not start them again and loses at most an hour of them. Every other LoRa state keeps LORA_MANAGEMENT section 8's deadlines.

## 8. Platforms

**Where it is enabled.** On every board whose build can hold a whole second image while the first runs: an ESP32 with
two application slots, or an nRF52840 with external flash large enough to stage one. A board without either answers
`unsupported-source`, and `hello` leaves the LoRa source out of its update capabilities. Hardware verification is
claimed board by board, in [hardware evidence](../HARDWARE_VERIFIED.md), only where the bench has run section 10.

| Kind of board | Where the image goes | Apply | Revert | Bench boards |
|---|---|---|---|---|
| ESP32 with two app slots | the inactive app slot | UPDATES section 7, unchanged | UPDATES section 7, unchanged | Heltec V3, V4 |
| nRF52840 with external QSPI flash | staged in QSPI and verified there (a stage board, below); the Repeater and Room server only | by the loader (section 12), after it backs up the running image in QSPI *(From the first release after this change.)* | the loader restores the backup (UPDATES section 7) | Wio Tracker L1 |
| nRF52840 without enough external flash | not enabled | — | — | SenseCAP T1000-E |

A build compiles the path in only where it is enabled (`UPD_LORA`, `src/helpers/updates/UpdFeatures.h`): an ESP32 build, the
Wio Tracker L1 Repeater and Room server (with their QSPI stage, `UPD_STAGE_QSPI`), and the simulator. Any other build, the other
nRF52 envs included, carries none of it: no `update.manifest.part` (it answers `unknown-op`, and
`hello` does not list it), no bulk codec, no transfer, and an offer with `source.lora` answers `refused`, `unsupported-source`.

A staged nRF52 image is verified against the manifest's digest in QSPI before anything is copied. Writes to QSPI keep
page alignment, including the image's ragged end.

**A stage board, until the apply step is built.** On a target whose written slot is a stage, a transfer whose image
verifies against the manifest's digest ends the job `applied`, with the result
`{"step": "staged", "staged": {"version", "sha256"}, "running": {...}}`. Nothing activates the image and the device does not
reboot: `running` names the image it ran before, `hello` carries no `update`, there is nothing to confirm, and the stage
keeps the image. A digest mismatch fails the job, `digest-mismatch`, as on every board. The transfer, its pauses and a
resume after a reboot are as on any board (section 7). The reference manager returns such a job as it is, without a
`job.confirm`.

- **Where.** The Wio Tracker L1 Repeater and Room server are stage boards: the stage is the first MB of the board's 2 MB QSPI
  flash (the second is the loader's backup), written in whole 4 KB pages, each erased just before it is programmed. They take
  a kind `app` manifest (the application image) by LoRa or by a USB push, beside the `bootloader-dfu` package their bootloader
  installs over USB, and list `update.lora.deflate`. The simulated board plays one when `<dir>.stage-board` exists.
- **A reboot keeps whole pages.** The page being collected is in RAM, so a raw transfer keeps as its resume point the frame
  that holds the first byte past the pages programmed, and sends the frames from there again; the stage reads that page's
  first bytes back and programs it again, whole. A deflate transfer resumes at a 64 KB piece, which is always whole pages.
- **Shown so far.** The job's `staged` end and a resume after a reboot, on the simulated board. On a Wio Tracker L1 Repeater
  (a bench build's `stage test`, which writes a known stream through the same slot calls in 115-byte pieces, takes it up
  again halfway inside a page, and hashes the stage read back): 10,000 B, 703,803 B and the whole 1,048,576 B staged with the
  same hash, the largest written in 11.5 s; one byte more is refused. Not yet shown: a transfer over LoRa, or a push over
  USB, into a real board's stage.

## 9. Radio and airtime

- **Through the duty window.** Every bulk frame and every block answer goes through the sending node's duty window
  (LORA_MANAGEMENT section 7). The firmware never exceeds the band's limit, whatever the manager asks.
- **Control is not starved by bulk.** A node keeps a reserve of its duty window that bulk frames may not use, so a block
  answer, a `parts-missing`, a `job.get` or a revert can always be sent. Bulk stops at 80% of the window (built in the gateway's `rf.bulk`, section 6; the 20% is not tuned yet).
- **What it costs.** A full bulk frame is a packet of about 152 bytes. At EU Narrow (869.618 MHz, SF8, 62.5 kHz,
  CR 4/8, 32-symbol preamble) that is about 1.46 s of airtime (computed, not measured). A deflated ESP32 release image is
  about 9,200 frames (section 6): about 3.7 hours of airtime, so about 37 hours of wall time at a 10% duty limit, over several
  nights. The private 0.9x line measured about 40 hours on its normal preset. To be measured on the bench (section 10).
- **The fast preset (project owner's decision, 2026-11-23).** The private 0.9x line moved its image in 6.6 hours on a
  temporary fast preset. Here one preset, named `fast`, is fixed in the firmware: it is never a setting and cannot be
  changed over the air. `source.lora.preset: "fast"` in the signed offer moves the target and the gateway to it for the
  transfer only. Both return to their own setting after 5 minutes without a bulk frame, at the window's end, and at any
  reboot, so a target never stays on a preset it cannot hear its manager on. Any other name is `invalid`, `bad-args`.
  `fast` stays inside the band and duty limit of the device's own setting (869.4–869.65 MHz at 10% in the EU).
  Candidates, computed for the same 152-byte packet:
  - SF7 at 250 kHz, centred at 869.525 MHz (the only 250 kHz placement in the band): about 0.13 s a frame, so about 3.4
    hours for the image at 10%;
  - SF7 at 125 kHz: about 0.25 s a frame, so about 6.7 hours.
  Any placement in this band shares the spectrum of the public MeshCore preset (869.525 MHz, 250 kHz, SF11). SF7 is not
  that setting, and SF11 receivers do not decode it, but it shares the air. The choice waits for a bench measurement
  (section 12).

## 10. Conformance

This path is accepted on a board when the bench shows, on real radios and with measured airtime: a whole image moved,
verified, activated, attested and confirmed; a revert drill (an image left unconfirmed reverts); corrupt bytes, a
wrong digest and a stranger's frames refused; a pause at `window_end` and a resume the next night, with the target
rebooted in between; and the gateway and the target both back on their own radio setting afterwards.

## 11. The reference manager and fixtures

So that the firmware can be built and proven without either Backend (*since v0.3.21*):
- `tools/lora_ota_manager.py`: a standalone manager that stages, offers, sends blocks through a USB-attached Companion,
  resumes and confirms, with the public test keys; for a manifest that names deflate it sends the transfer given with
  `--transfer`, or one it makes from the image with `tools/mecon_lora_bulk.py` (zlib), and either way inflates it and checks it
  against the image and `transfer_size` first; given a release's deflate manifest as well (`--deflate-manifest`), it reads
  every page of the target's `hello` and sends the deflate manifest only if the target lists `update.lora.deflate`, the raw
  one otherwise;
- signed fixtures for the offer, the manifest parts, the bulk tag, a block answer that arrives after the next block
  has started (a stale `base`), a pause followed by a resume, a captured block answer replayed at the target as a bulk
  frame (dropped), a bulk frame offered to the manager as an answer (dropped), and frames of a wrong length, short and
  long, before the last (dropped), and a deflate transfer of three pieces with its signed manifest, compressed with fixed
  Huffman codes so that its bytes do not depend on the zlib that wrote them (`test/fixtures/lora_updates_v1.json`, written by
  `lora_ota_manager.py vectors`; the native tests `test_lora_updates` and `test_lora_inflate` read it through the firmware's
  codecs, inflater and Ed25519 verify, and `tools/tests/test_lora_ota_manager_model.py` through the Python tool, so each side
  checks the other);
- simulator tests for loss, reordering, a stranger's frames, a reboot mid-transfer, a pause and a resume, cancellation,
  and the duty reserve, driven through the manager (`sim/tests/test_lora_ota_manager.py`), with five mutants (four of the manager, one of the firmware's channel list)
  in `sim/mutants/425_lora_ota_manager.sh`; the same for a deflate transfer (loss and reordering, a pause and a resume, a
  reboot), and the target's side of one (`sim/tests/test_update_lora_deflate.py`: a corrupt stream, a transfer that inflates
  to another image, a pause, a reboot in a piece, the manifest's fields, a push of a deflate manifest), with mutants of the
  inflater, the kept piece and the manager in `sim/mutants/430_lora_deflate.sh`; the manager's choice both ways (a target that
  lists `update.lora.deflate` is sent the deflate manifest, one whose `hello` does not list it the raw one, and a build without
  the path does not list it), the capability read over the radio, and the release tool's deflate manifest and transfer
  (`tools/tests/test_mecon_release_set.py`), with their mutants in `sim/mutants/435_lora_deflate_release.sh`. The simulator's standalone Companion also has a test-only operation, for tests that need no radio,
  `update.lora.frame {"frame": <hex>}`, that hands the target one bulk frame and returns the block answer it gave, if any;
  firmware builds do not have it.

### Using the manager

    tools/lora_ota_manager.py --gateway <port of the Companion that relays> --node <target node key, 64 hex> \
        --image <release image> --manifest <release .manifest.json> \
        [--deflate-manifest <release .deflate.manifest.json> --transfer <release .deflate>] \
        [--key <member key file>] [--block 8] \
        [--window-hours 8] [--frame-ms 1460] [--target-port <the target's own port>] [--unsigned]
    tools/lora_ota_manager.py ... --resume     # the same manifest again with a new window, after a pause or a reboot
    tools/lora_ota_manager.py ... --cancel     # ends the job and erases the target's slot

With `--deflate-manifest` it first reads the target's `hello`, every page, and says which manifest it sends: the deflate one
with its `--transfer` if the target lists `update.lora.deflate`, else the raw `--manifest`; a resume chooses the same way, so
it names the same manifest. It stages the manifest in parts, offers (the window is `--window-hours` from now, at most 12), sends blocks as the gateway's
`bulk_budget_ms` allows (`--frame-ms` is the airtime of one full frame at the radio setting, 1,460 by default for EU Narrow), prints one line
per block, stops at the window's end (exit status 3, the job paused) and, when the last block is whole, waits for the target to
verify, activate and attest, then confirms. `--key` is a JSON file `{"seed_hex", "issuer", "deployment_id",
"authority_revision"}`; without it the public test key is used, valid on no real device. Neither the key nor the transfer token is
printed. By default the staging, the offer and the job reads go over the radio, signed, through the gateway (`rf.request`). `--target-port` sends them over the target's own interface instead (a target with no Deployment record takes them with `--unsigned`). The gateway is trusted on its cable: it is not signed to.

A Backend implements the manager side of sections 3 to 7 against the same fixtures.

## 12. Open for review

**Decided by the project owner (2026-11-23):**
1. Enabled on every board that can hold an image, hardware-verified only where the bench has shown it (section 8).
2. One fixed fast preset, named in the signed offer, with an automatic revert (section 9).

**Settled with the reference Backend's coder (review of 2026-11-23):**
3. The offer's fields as section 4 gives them, `size`, `transfer_size` and `frames_total` explicit; `base` in the block
   answer; `paused` a non-final state, its progress in `job.get`.
4. `window_end` required, and bounded by the target's monotonic clock (section 4).
5. The Backend keeps the transfer token with the job, encrypted, deleted at the end; a resume re-offer is the fallback.
   Pacing figures on `rf.bulk` and `rf.status` (section 6).

**Engineering, to settle before building:**
6. ~~`frame_bytes` and the bulk header; whether a block answer fits one reply frame.~~ Settled 2026-11-24 (section 6):
   115 bytes of image per frame in the request datagram's 132; a 22-byte binary block answer in one reply frame.
7. ~~Durable progress on ESP32 (the slot plus `next`) against its flash wear~~ Settled: `next` is kept every 64 frames and at a pause, and a resume rewrites identical bytes. The nRF52 apply step is designed below ("The nRF52 apply loader").
8. Page-level deltas against the full deflated image: benchmark on real release pairs before choosing. Deltas tie a
   transfer to one exact base version.
9. ~~The 80% bulk ceiling of the duty window.~~ Built at 80%, in the gateway; whether it is the right figure waits for the bench.
10. The `fast` preset's parameters: SF7 at 250 kHz or at 125 kHz (section 9), chosen on a bench measurement of
    airtime and loss beside the public preset's traffic.
11. ~~The deflate transfer's format, how it resumes, and how a release publishes it.~~ Built since v0.4.0 (sections 6 and 7):
    64 KB pieces, each its own raw deflate stream with a 4 KB window, starting on a frame, so a resume starts again at a
    piece. A running image that predates `image.encoding` refuses a manifest that carries it, so a release keeps its raw
    manifest per variant and adds a second signed manifest per ESP32 variant that names the deflate transfer, with the
    transfer as an asset and both in the update set's index (section 6, "In a release"; UPDATES section 3.1). A build that
    takes it lists `update.lora.deflate` in `hello`, and a manager offers the deflate manifest only to a target that lists it.
    Shown: v0.4.0 was signed this way on the signing runner, with a deflate manifest and transfer for each Heltec variant. Not yet shown: the transfer on real radios.

### The nRF52 apply loader

> **Status: built, its logic tested on the host (`src/helpers/updates/UpdLoader.h`) and in the simulator, with the QSPI
> stage writer (`src/helpers/updates/UpdStage.h`). The loader program (`src/loader/nrf52`, env `WioTrackerL1_loader`) and
> the Wio Repeater and Room server linked above it, with the running image's side of the apply, are the release builds of
> those two roles *(From the first release after this change.)* Their release `.zip` and `.uf2` carry the loader and main joined; main alone is
> the stage image (UPDATES section 3.1). On a Wio test board, bench builds applied, confirmed and reverted an image (below,
> "On a board"); a power cut during an apply has not been run on one.**

**Decided by the maintainer (2026-12-03):**
- **The SenseCAP T1000-E** has no LoRa updates, in any role: it has no external flash, and too little internal room for a
  second image.
- **The Wio Tracker L1 Companion** has no LoRa updates: its QSPI flash holds the Companion's data.
- **The Wio Tracker L1 Repeater and Room server** apply through a loader: a small permanent program at the base of the
  application region, which the stock bootloader starts as the application, with the main image linked above it. The
  image is staged, and the running image backed up, in the board's QSPI flash. The bootloader is not changed, and USB
  recovery stays as it is.
- **Installing the loader** takes one USB serial DFU per board, as part of its first flash with a firmware that has it.
  The first apply cannot come over LoRa.

**The record.** One 4 KB page of internal flash outside every file system, in the range the bootloader keeps across a
DFU, written only by appending: nothing in it is written twice between two erases.

| Offset | Field | Written by |
|---|---|---|
| 0 | header: magic, image length, page size, SHA-256 of the staged image, CRC-32 | the running image, when it arms |
| 64 | marks: refused, programmed, verified, confirmed, deadline, reverting, reverted, cleared; 4 tries of one word each | the loader; confirmed and deadline by the new image, cleared by the running image |
| 192 | backup digest: SHA-256 of main's pages as backed up, magic, CRC-32; 3 tries | the loader, once the backup reads back equal |
| 320 | boot log, 16 slots: one entry per trial boot | the loader, before it starts the new image |
| 384 | three progress logs (backup, program, revert), 304 slots each: one entry per page copied | the loader, after each page |
| 4032 | halt log, 16 slots: one entry each time a step cannot go on, 3 at most | the loader |

An image covers at most 256 pages (1 MB at 4 KB pages). Every slot has one valid value, fixed by where it is: a mark's
try names its mark and try; a log entry names its log and how many entries come before it in that log, so entry k of the
program log says page k is in main.

**Torn words.** A power cut while a 32-bit word is being written can leave it holding any value, not only the old
(erased) or the new one; on the nRF52 this is undefined, and the value can even be another field's valid one. Such a word
reads as "that step not done":
- a word that is neither erased nor the value its slot expects is torn, and skipped. The step is done again and recorded
  in the next free slot (a word cannot be written twice). Each page copy can be repeated, a comparison or a hash made
  again, and a mark set into its next try.
- a torn word is never read as more than its own slot: one that holds the next page's entry, another log's entry or
  another mark's value is still only a torn slot where it lies. One that happens to hold its own value is the write
  completed, and its step was done before the write began.
- a boot word torn before the new image starts counts no boot, since the image never ran. When every boot slot is torn
  the trial ends and the revert starts, so the trial can neither run on uncounted nor end before 3 counted boots
  (unless 13 slots are torn).
- a digest try is written word by word in order and checked by its magic and CRC-32: one that checks holds the digest
  whole; one that does not is torn, and the backup is compared with main again before the next try is written.
- a torn header (the arm) reads as corrupt: nothing else is written yet and main is untouched.

When every slot or try of a field is torn the step cannot be recorded. Before main is written, the apply is refused.
Once programming has begun, the backup is copied back. A refused, reverting or reverted mark whose 4 tries are all torn
halts the loader (below).

The state is derived from which fields are set, and the page is read fail-closed. An erased page means nothing is armed.
A header that does not check, data where nothing is written, a slot written after an erased one, more entries than the
image or the trial allows, or a field (set or torn) whose step comes after one not yet done, is corrupt: no sequence of
steps writes these. A torn arm, another firmware's data and a half-erased page all read so. A corrupt record never starts
a copy; the loader starts main and leaves every region alone.

**The steps.** At every reset the loader reads the record and goes on from the state it finds:

| State | What the loader does |
|---|---|
| nothing armed, corrupt, refused, confirmed, reverted, being cleared | starts main; copies nothing |
| halted | copies nothing; starts main if it is a whole image the record names, ends the apply and starts main over a USB install (below), else stays in the bootloader's USB DFU |
| armed | re-hashes the stage against the record; a mismatch, an unreadable stage, or an image larger than the regions is refused before anything is written |
| backing up | copies main's pages that the image covers into the backup, page by page; once all are copied, the backup must read back equal to main, or the apply is refused with main untouched |
| programming | once per reset, before more of main is written, re-hashes the stage against the record; then copies the stage into main, page by page; a stage that no longer checks, or an unreadable stage page, starts the revert |
| verifying | checks main's SHA-256 against the record; a mismatch starts the revert |
| trial | after 3 boots without a confirm, or once the trial's deadline is signalled, starts the revert; a main that is no longer the armed image starts the revert too; otherwise counts a boot and starts the new image |
| reverting | once per reset, first: a main that already equals the backup digest is recorded reverted without a copy, and a backup that does not equal the digest halts before any page of main is erased; then copies the backup into main, page by page, and checks main against the backup digest |

Each page copy reads the source page, erases the target page, programs it whole in one write, then sets the page's
progress entry. The image's ragged last page is padded with 0xFF after its length. A power cut at any point leaves either
a step not yet recorded or torn, which is done again at the next reset, or a torn header, which reads as corrupt before
anything else is written. A revert leaves main byte-identical to what it was before the apply.

**Confirm and the floor.** The new image confirms by setting the confirmed mark, raises the security floor (UPDATES
section 4) to its own version, then ends the apply (below). On this path the floor rises only after the confirm, never
on trial: the loader's logic answers whether the floor may rise now, and answers yes only once the record says
confirmed, or when nothing is armed.

When the running image ends an apply that was never confirmed (halted, reverted, refused, corrupt, or being cleared,
which cannot show whether a confirm came first), the erased record it leaves would read like a USB install. So the floor
is held, across resets, for the image left running:
- **The hold.** Before it writes anything to the record, the running image appends a hold slot to the floor page (UPDATES
  section 4): {magic, a tag naming the image, CRC-32}. The tag is the first 8 bytes of the SHA-256 of the running image
  as it lies in flash, which the image computes itself, and only when a hold is on or is to be written. Until the hold
  reads back, the record is left as it is and holds the floor itself, so a power cut never leaves an erased record
  without a hold. An image that cannot hash itself writes no hold and leaves the record.
- **While it lasts.** The floor does not rise while the image the hold names runs, at any boot. That boot also keeps the
  one-boot hold it had before (the answer is no for the rest of the boot that cleared).
- **What ends it.** A confirm on the loader path appends a release slot (the new image confirms, then releases, then
  raises its floor). A USB install ends it too: a running image the hold does not name came by USB, since any image the
  loader applies either confirms, which releases, or ends unconfirmed, which holds again in its own name. Its first
  raise appends the release. A USB install of the very image held keeps the hold, as that image was still never confirmed.
- **Torn.** A hold or release torn by a power cut is a slot that does not check, so the page reads fail-closed as it did
  before: no install passes, and the floor is held, never released.
- **Dropped by a recovery** *(since v0.4.1)*. A page that cannot be read, a torn hold or release among
  the causes, stays that way until a member's signed `update.floor.recover` (UPDATES section 4, "Recovery"). That erases
  the page and writes one floor slot, so any hold on it is gone, and the result's `holds_dropped` says whether one was on
  (the last hold or release that still verifies was a hold, or a torn slot carried the hold magic). The floor then rises
  for the running image at its next boot, as it would after a confirm. The image the hold protected can no longer be put
  back below a floor that rises. A page that reads cleanly is never recovered, so no signature drops a hold from a healthy
  page.
- **Room.** A hold never erases the floor page, since an erase loses the floor for a moment and a hold would then keep it
  lost. Raises and releases leave two erased slots (they compact the page otherwise), so a hold always has room, and so
  does a second image's hold after it. A further hold over a full page is refused, and the record stays, holding the
  floor, until a USB install.

A record being cleared after a confirm had its floor raised before the cleared mark was written. Its clear holds the
confirmed image again, which changes nothing until the next confirm or USB install, since the floor is already at that
image's version. The floor rises only after the confirm of an image the loader applied, or for a USB install.

**Ending an apply.** The running image ends an apply after a confirm, a revert, a refusal, a halt, or over a corrupt
record; never during a trial, which ends by confirm or revert. In this order:
1. it sets the cleared mark. A record whose header checks and whose cleared tries hold any word at all, whole, torn or
   left by a torn erase, reads "being cleared": the loader copies nothing and starts main;
2. it erases the first page of the stage and of the backup, so that neither checks against the record any more;
3. it erases the record page.

A power cut during that erase can leave any word of the page holding anything, including the value it held before, so
the page can read as an earlier step of the apply with the cleared mark gone. Such a record cannot copy anything into
main: programming re-hashes the stage first, and a revert compares the backup with its digest first, and step 2 made
both fail. A revert that finds main already equal to the backup digest is recorded done without a copy, and only the
armed image is started on trial. What is left ends in a halt, which starts main, since main is whole.

The running image writes the stage again, for a new transfer, only once the record reads erased: not while it reads
"being cleared", nor any other state.

**HALT.** A step that cannot go on (a write the flash refuses, a source that does not read or no longer checks, the
layout changed under an apply, a mark whose 4 tries are all torn) adds an entry to the halt log, and the loader stops
without starting main; the next reset tries again. After 3 entries, or when every halt slot is torn, the record reads
"halted", which is final: the loader copies nothing more, and starts main if main is a whole image the record names (main
untouched, since it is first written only once the backup digest is recorded; the new image by its SHA-256; or the old
one by the backup digest). Otherwise it stays in the bootloader's USB DFU. An entry the flash refuses to take ends the
retries at once, the same way. So a board never resets in a loop: at most 3 retries, then main or USB recovery. A torn
halt entry counts no retry.

**A USB install over an apply** *(since v0.4.0)*. A USB install leaves the record page as it was.
The Adafruit bootloader keeps the pages from 0xEA000 to 0xF4000, the record page among them, across a serial DFU and a
UF2:
- a serial DFU package carries only the application, and the bootloader erases only the pages the image covers;
- the bootloader writes a UF2's application blocks only below those pages and ignores a block addressed to them.

So the loader tells a USB install by main itself. A release image for the nRF52 loader layout describes itself *(since v0.4.1)*:
- at offset 0x200 of main, after the framework's 512-byte vector table (16 core vectors, 48 interrupts, 64 reserved), a
  descriptor {magic, length}. The link places it there and fails if it lands anywhere else;
- at that length (the image padded to 4 bytes with 0xFF), a 48-byte trailer {SHA-256 of the bytes before it, magic, the
  same length, CRC-32 of those 40 bytes, 4 bytes of 0xFF}.

The build writes the length and the trailer into the `.hex` once it is built, before the DFU package and the UF2 are made
from it, so the `.hex`, the package's `firmware.bin` and the UF2 all carry the trailed image. It fails if the image and its
trailer would pass the end of the env's flash region.

Main is a USB install over an apply when it is a whole self-described image (the trailer checks and the hash matches)
and neither image the record names (the staged image by its SHA-256, the old one by the backup digest). The loader asks
where it would halt or stay in DFU, and once per reset before it writes main (programming, reverting). It then ends the
apply in the clear's order (cleared mark, the first pages of the stage and the backup, the record page) and starts main.
- **The same image.** A USB image equal to an image the record names takes the halted path: it starts, and the running
  image ends the apply with a hold in its own name.
- **A revert part way.** Restored pages can hold the old image whole before the revert ends. An image in main equal to
  the one at the start of the backup is the revert's own work, and the revert goes on. A revert that halts there starts
  that old image rather than staying in DFU.
- **Before the backup digest.** Main is untouched then, so the loader cannot tell an install. What main holds when the
  backup is taken is what a revert restores, and a backup that no longer matches main refuses the apply.
- **A power cut in that clear** leaves the record as it was, being cleared, or (a torn erase) an earlier step over the
  spoiled stage and backup. Main is never written, and the running image ends what is left like any record. Being
  cleared cannot show who began the clear, so the running image holds the floor in its own name, until a confirm or a
  USB install of another image.
- **Not recognised:** an image without the descriptor and trailer. Over a halted record whose main is not whole, the
  board stays in DFU after such an install, as before.

The bootloader's settings page (0xFF000) was not used to recognise an install. A serial DFU records the image's CRC-16
and size there, but a UF2 install records the bank valid with a CRC of 0 and a size of 0, which the bootloader reads as
"not checked". So the page cannot tell a fresh UF2 install from one before the apply. A CRC-16 also matches a mix of two
images once in 65,536.

The running image ends a halted apply like any other.

**The loader program** (`src/loader/nrf52`, env `WioTrackerL1_loader`; the layout in `LdrLayout.h`):
- **Where:** at most 20 KB at 0x27000, which the stock bootloader starts as the application. Main is linked at 0x2C000 and
  ends below the record page, 0xEA000 (`boards/nrf52840_s140_v7_loader_main.ld`), 760 KB. The stage is the QSPI chip's
  first MB and the backup its second.
- **How it runs:** no framework, the SoftDevice disabled, no interrupt enabled. Internal flash is written through the NVMC,
  the QSPI chip through the peripheral's registers. A watchdog main started keeps running through a reset, so it is fed
  after every erase and program.
- **Starting main:** it stops the QSPI peripheral, points the SoftDevice's interrupt forwarding at main's vector table
  (`sd_softdevice_vector_table_base_set`), and jumps to main's reset handler with main's stack. A main whose vector table
  is not plausible (a stack outside RAM, a reset handler outside main) is not started: the loader enters DFU instead.
- **A halt** resets the chip; the halt log counts it, and after 3 the record reads halted.
- **DFU:** it sets the bootloader's "stay in DFU" value (GPREGRET 0x57, the UF2 drive and serial DFU) and resets.
- **A USB install** of the loader and main together: `tools/mecon_loader_image.py join` makes one image from the loader's
  and main's `.hex`, the gap between them 0xFF. It refuses a loader past 0x2C000, a main elsewhere or into the record page,
  and a main that is not self-described. The DFU package and the UF2 are made from the joined `.hex`.

**The running image on a loader board** (`UPD_LOADER`, `src/helpers/updates/UpdLoaderBoard.h`; the bench Repeater only). The
update service's two-slot flow (UPDATES section 7) runs over the record:
- **The slots.** Slot 1 is the image main held before the apply, slot 2 the staged image. Slot 2 runs while the record reads
  on trial or confirmed, read once each boot; slot 1 otherwise.
- **Activation.** The image is written to the stage and verified against the manifest's digest, and must be self-described
  at exactly its length. The record is then armed over the SHA-256 read back from the stage, and the device reboots into
  the loader, which backs main up, programs the image, verifies it and starts it on trial.
- **The trial** lasts until `job.confirm`, which confirms the record and releases any floor hold. The start-up checks never
  stand in for a confirm here: the loader's own bound is 3 unconfirmed boots.
- **A revert.** The deadline, or an abnormal reset on trial, marks the record's deadline and reboots: the loader restores
  the backup. A cancel before the activation's reboot ends the arm instead, and the loader starts main untouched.
- **Ending.** Once the job is over and its image proven, the running image ends the record (the clear, with the floor hold
  when the apply never confirmed). A new transfer ends a record that is over first, and writes the stage only over an
  erased record.
- **The floor** rises only through the record: after the confirm, or for an image installed by USB.
- **The running image's hash** is the SHA-256 of main's self-described image, trailer included. The hold's tag is taken
  from it.
- **The job record** is kept in the internal file system, since the QSPI chip holds the stage and the backup.
- **Flash writes.** The record and the floor page are programmed word by word, as the loader writes them, so a write
  only clears bits (`src/helpers/NrfFlashWords.h`, which also writes the floor and marker pages of every other nRF52
  build): through the NVMC with the SoftDevice disabled, as on the Repeater and Room server, and through the SoftDevice's
  flash calls while it is enabled. The core's cached flash write is not used: it erases the whole page and programs it
  again.

**Shown on the host:** a power cut before, during and after every write and erase of an apply, and two cuts in one
apply, each followed by resets until the board is steady, ends with the new image confirmed when it confirms, the old
image byte-identical when it never confirms, and main untouched when the stage is bad or the record is corrupt. The same
holds when the cut leaves the word it tears holding a random value, all zeros, the next valid word, another field's
valid word, the erased value or its own value, at every word of every record write, and for two such cuts in one apply:
the loader never starts a main that is neither image, and the record reads corrupt only after a torn arm or a torn
erase. Three cuts in one apply, sampled (every operation as the first cut, the next two at 1, 2, 3, 5 or 8 operations
after each reset, in each cut mode), end the same way, and a confirming image that ends up old never has its floor
raised. A torn erase of the record when an apply that was confirmed, reverted, refused or halted is ended, leaving the
page as it read after each earlier write, with or without the cleared mark, or with its words kept, erased, random,
zero or turned into other fields' valid values, with the stage left as cleared or overwritten by an unrelated image,
never writes main again, never stays in DFU, never runs the old image on trial, retries at most 3 times, and ends with
the record erased before the stage is written again. The floor hold: a power cut before, during or after every write
and erase of an apply's end, a re-apply and a confirm, the hold, the release and the floor page's own raises and
compactions, and the same torn-word values at every word of each floor-page write, with the floor page near empty or
near full, never lets the floor rise to an image the loader path did not confirm. The hold survives every reset until a
confirm or a USB install of another image, a torn hold or release reads as held, and a torn erase of the floor page (the
torn-erase patterns above) brings a hold back at worst, never ends one early. A USB install over an apply: a board in
DFU after a halted revert, and a USB install during programming, verifying, the trial, a revert, or between halt
retries, each start the installed image with main never written, and the apply ended; an image that is erased, garbage,
changed by one byte, with a torn or mismatched trailer, or a length past main's end, inside the descriptor or unaligned
is not taken for one. A power cut before, during or after every write and erase of the loader's clear, a torn word of
each kind, two cuts, and a torn erase of the record in each pattern never write main, never leave the board in DFU, and
end with the record erased (or left holding the floor where a cut tore the floor page). The apply sweeps, run again with
both images self-described, end as before, a revert part way that already holds the old image whole included.
**Shown in the simulator,** with a simulated board whose flash is files at the Wio's sizes and whose every start runs the
loader's logic before main: an image pushed, verified, armed, applied by the loader, run on trial and confirmed, and kept
through later boots; a second apply after a confirmed one; a revert to the backup at the deadline, after an abnormal reset
on trial, and after 3 unconfirmed boots; and a cancel before the reboot, after which main is untouched and nothing was
backed up. **On the host:** the slot mapping, the arm over the stage's own bytes, the deadline, the cancel, the confirm,
the running hash, and the floor rising only after the confirm, with a hold released by the next confirm.
**On a board:** the loader, installed with main by serial DFU on a Wio test board, started main on two boots, with the
identity kept and main's interrupts forwarded. Bench builds of the Repeater above the loader (the public test key, private
radio defaults), each image pushed over the USB console: an apply ran on trial about 70 s after its 44 s push, attested
its own SHA-256, stayed through a reboot on trial, was confirmed, and stayed through 3 more reboots; a second image left
unconfirmed with a 30 s window was reverted, the old image back with the same SHA-256, and a late confirm was refused
`not-awaiting`; applied again with no confirm, it started 3 times and the 4th start ran the old image, `rolled-back`
([hardware evidence](../HARDWARE_VERIFIED.md)).
**Not yet shown:** a power cut during an apply on a board, what the loader does on a halt on a board, a release build
itself on a board, the loader's recognition of a USB install on a board, and a serial DFU and a UF2 leaving the record page
as the bootloader's source says. A torn write of the floor page, a hold
or release included, leaves the page unreadable with no way back in the firmware: every install is refused from then on,
as for a torn floor slot today. Whether a torn word or a torn erase reads the same every time is a bench measurement still to
make: the design assumes that a page which reads erased once stays erased.
