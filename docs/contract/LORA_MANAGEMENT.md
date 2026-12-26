# Management over LoRa

> **Status.** Both paths are built on the Companion, Repeater and Room server and pass in the simulator. On real radios, on a build
> from before the merge, a Heltec V4 Repeater answered a Heltec V3 Companion on both ([availability](../AVAILABILITY.md) says what has not run). It carries the [device interface](DEVICE_INTERFACE.md) under the [management authority contract](AUTHORITY.md). It defines
> no new operation on the device: the [managed operations](OPERATIONS.md) are what travels. [Compact reports](TELEMETRY.md) have their own
> section there. Firmware-image bytes over LoRa are not defined here.

## 1. LoRa is a transport

Every role carries both paths. A Repeater or Room server holds a single management slot for the channel path
([management channel](MANAGEMENT_CHANNEL.md) section 6).


- **The same envelope, the same table.** A request over LoRa is a device-interface request: the same JSON envelope,
  dispatched through the same operation table, decided by the same CLI privilege cell, deduplicated by the same id
  cache and signed watermark. LoRa adds no operation, no permission and no second command model (OPERATIONS
  section 1).
- **One link, a few peer sessions.** The device has a LoRa link beside its console, BLE and MQTT links, with its own
  outbound queue and reassembly. On it, a small fixed table holds one session per peer, two in all; a third peer
  evicts the oldest session. Two managers can therefore talk to a device at once without clearing each other's state.
  A session holds the peer's reassembly and queued replies; nothing in it survives its eviction or a reboot. An
  evicted session's results are not lost: they stay cached or owed (section 5), and the manager fetches them with
  `job.get`.
- **Two paths.** *Point to point*: an encrypted native datagram between two nodes (section 3.1). *Channel*: a group
  datagram on the device's bound management channel (section 3.2). The same signed request is valid on both, and on
  MQTT, USB and BLE (AUTHORITY section 3.3: the signed bytes name no transport).
- **What is not carried.** Subscriptions and event streams are not carried over LoRa, because of their airtime.
  Compact telemetry is a separate, smaller form. `hello` and a result are. Native LoRa remote administration (login, the native request types, CLI text,
  OPERATIONS section 5.4) is unchanged and is not this path.

## 2. Authority

- **Only a signed request runs.** Over LoRa the device accepts only a signed wrapper (`mecon_auth`, AUTHORITY
  section 3.3), checked by section 7 of that contract before anything else. An unsigned envelope is not run on either
  path. On the point-to-point path it is answered `refused`, `unauthenticated`; on the channel it is not answered
  (section 7). A device without a Deployment record therefore runs nothing over this path: there is nothing to verify
  against (AUTHORITY section 9).
- **A channel key, an RF route or a proxy is never authority.** Knowing the management channel's key, being a contact,
  being logged in as a native admin, being one hop away, or relaying for someone grants nothing here. The caller is
  the **signed** principal of AUTHORITY section 9, whatever the path.
- **Equivalent authorization.** Because the principal is the same, an operation over LoRa is allowed exactly when the
  same signed request would be allowed over MQTT, USB or BLE, with the same class, the same per-line check for an
  operation that maps to a CLI line, and the same audit of a refusal.
- **Opt in, per operation.** One list names what goes point to point and a shorter one what goes on the channel
  ([managed operations](OPERATIONS.md) section 5.4). A new operation stays off LoRa until someone adds it. The four update operations of [LoRa updates](LORA_UPDATES.md) (`update.manifest`, `update.manifest.part`, `update.offer`, `update.status`) are on the point-to-point list in builds that have that path, and never on the channel's. So is `update.floor.recover` (since v0.4.1; [UPDATES](UPDATES.md) section 5), a signed request like the offer, in the builds that carry both it and that path: the simulated boards today, since no nRF52 build has the LoRa update path. An operation
  not listed for a path answers `unknown-op` there, and `hello` on that link leaves it out. `update.lora.deflate`, which
  names what a build takes rather than an operation ([LoRa updates](LORA_UPDATES.md) section 6), is listed on every link.
- **Never over LoRa:** a write-only setting such as a password, refused by key (`not-over-lora`), and every `secret`-class operation, on either path, since key material never goes on the air,
  whatever the encryption. Also `cli.run`, a free console line that can carry a password and can change the radio the link
  runs on ([OPERATIONS](OPERATIONS.md), "A console line, signed"). Also every sensitive operation of AUTHORITY section 7.1, and so no link-nonce handshake in
  this version: it would add a round trip and per-peer state on the slowest link, and can be added later without
  changing anything else.
- **Point to point only:** every listed operation whose result lists or reveals state (section 3.2). `deployment.reset`
  and an identity rotation are not offered over LoRa. A first provisioning cannot happen there anyway: without a record
  nothing runs.

## 3. Paths and addressing

The device's `device_id` is never on the air in clear. It is carried only inside the signed body, which travels
encrypted on both paths. A node is addressed by its node public key, as native MeshCore addresses it.

### 3.1 Point to point

- The request travels in a native anonymous-request datagram to the target node, encrypted with the ECDH secret of the two node
  keys. That datagram carries the sender's public key, so the manager need not be a contact or on an access list: being known
  grants nothing here. The reply travels as a native response datagram to the sender. A verified result goes the way the request
  came (a flood's hops reversed, or directly for a neighbour), or by flood when that is not known. An answer to an unverified
  request never floods (section 7).
- **How a Companion manager sends the request.** Along the target's known path when it has one. With none, **zero-hop first**:
  a flood is rebroadcast by every repeater in range, and a rebroadcast that lands while the target's direct reply is on the air
  destroys a frame of it, the first most often. A zero-hop request is forwarded by nobody, and a neighbour answers it. A zero-hop
  attempt that hears no reply within 20 s of its last frame going on the air sends the next request to that target by flood;
  frames that waited for airtime count from when they went out, not from when they were queued *(since v0.3.8; before it, from
  when the first frame was queued, so a duty hold could send a target to flood)*. The route that got an answer is kept
  per target (four targets): zero-hop until a zero-hop attempt goes unanswered, flood for 30 minutes and then zero-hop again.
  A target that is not a contact is always tried zero-hop. *(Since v0.3.7. Before it, a request to a
  contact with no known path was always flooded.)*
- **A Repeater as the manager's radio** *(since v0.4.12)*. An enrolled Repeater carries `rf.request` too, for a signed caller
  on its console or broker session, so a neighbour whose own network is down can be reached through one whose network is up.
  It keeps no path to a node that is not its client, so it sends as a Companion does to a target that is not a contact: zero-hop
  first, then by flood, with the same route memory. Point to point only. The relay adds no authority: the message goes as it
  came, and the target verifies it. Its frames take the Repeater's own airtime, from its duty window, so forwarding may wait
  while a message is relayed. The Repeater opens the reply datagrams of the node it last sent to, and only those, and puts the
  reassembled reply on its `rf` stream.
- The datagram carries a one-byte marker (0x1D) after its 4-byte tag, which selects this protocol. It is no password and no native
  request type, so neither can be read as the other. A reply starts with the magic `0x1D "MC1"`.
- Native addressing (the destination hash, then decryption with the pairwise secret) selects the target. The signed
  body's `target_public_key` then confirms it on the full key: a request whose key is not this node's is refused
  `wrong_device` (AUTHORITY section 7, check 4b) and never runs.

### 3.2 Channel

- The request travels as a native group datagram (`PAYLOAD_TYPE_GRP_DATA`) on the bound management channel, with data
  type `0x4D43` ("MC"). It is recorded beside the upstream values in `TxtDataHelpers.h` (where `0x0000` is reserved
  and `0xFFFF` is the developer namespace) and checked against upstream's at every upstream merge. A device takes it
  only on its bound channel, and only while the binding is `bound` (MANAGEMENT_CHANNEL section 2): a `stale` or
  absent binding takes nothing. The device consumes its own frames; they are not passed to the app as channel data.
- A group datagram names no sender and no recipient, so each frame header carries both, as 8-byte prefixes of the node
  public keys: the target's, and the sender's (for the reply), then one byte that changes on each send, so a repeater that
  heard a frame the first time still carries its retry. Every member of the channel can read them; they reveal
  which keys talk, never a `device_id`.
- Only the node whose key matches the target prefix reads further. The signed body's `target_public_key` then
  confirms the full key, as on the point-to-point path. Every other node drops the frame without answering.
- The reply travels on the same channel, addressed to the sender's prefix. It starts 4 s after the request is complete,
  because every repeater in range rebroadcasts each request frame, and a reply begun at once lost its first frame to
  those copies *(since v0.3.8)*. On the channel the wait before a reply and the gap between its frames also cover
  those copies at the radio setting in use: 4.5 airtimes of a full
  frame plus 0.5 s (the frame itself, up to 2.5 airtimes of a repeater's delay at the default `txdelay` of 0.5, the
  copy), and never less than 4 s and 0.8 s. At SF10, BW 125 kHz that is about 8 s each. A channel message's frames
  then have that gap times their count, plus one gap, to arrive whole, never less than 60 s *(on main, not yet in a
  release)*. Channel members can read it, and
  membership is a weaker boundary than a pairwise key. So the channel carries only results that say nothing beyond
  the job:
  - the status envelope;
  - `job.get` and `job.ack`;
  - the result of a state-changing operation;
  - errors.
  An operation whose result lists or reveals state is point to point only: `hello`, `status.get`, `config.schema`,
  `config.get`, `deployment.get`, `job.list`, `region.list`, `standing.put`, `standing.list`, `standing.remove`, `report.list` and `report.ack`. `contact.list` and the `channel.*` reads are not offered over LoRa at all.

## 4. Frames

- **One message, several frames.** A message (one signed request, or one result) is cut into frames that fit one
  LoRa packet: 128 bytes of a request and 150 of a reply per frame on the point-to-point path; 128 and 139 on the channel (the
  addresses take the rest). Each frame carries a message number per sender (`xid`), its index and the frame count,
  as the Companion's `0x7F` frames do (DEVICE_INTERFACE section 7).
- **A smaller bound than the other links.** A message over LoRa is at most 1,024 bytes (8 frames at most). A longer
  one is not sent: `rf.request` refuses it (`invalid`, `too-large`), and a frame that claims more is dropped and counted.
  Only the last frame fixes the length; an earlier one claims one byte past the full frames before the last. So 7 reply
  frames of 150 bytes carry up to 1,024, though all full they would be 1,050. A
  result that would be larger is paged by the operation, as on every link. The bound keeps one message's airtime
  within what a duty-limited band allows (section 7).
- **Checked at the first frame.** A frame count above 8, or an index at or above the count, is dropped at once,
  before any buffer is reserved.
- **Never mixed.** A device reassembles one message at a time per peer. A frame of another message from the same peer
  (another `xid`, or another frame count) discards the incomplete one. Parts of two messages are never combined, even
  when they carry the same job: a re-sent request starts again.
- **A gap is reported on point to point only.** A message incomplete when its deadline passes (section 8) is
  discarded. On the point-to-point path the device answers `parts-missing`, with the `xid` and a mask of the frames
  it holds, so the sender re-sends only those. The answer is subject to the budget for unverified answers
  (section 7). On the channel nothing is answered: only the manager can know that its message is incomplete. It
  re-sends the whole message under the same `xid`, and the frames the device already holds count.
- **A repeated frame is ignored**, so a frame heard twice (a flood, a retry) costs nothing.
- **A repeated reply is another packet** *(since v0.4.1)*. Encryption is deterministic, so a second
  answer under the same `xid` to the same peer can repeat a frame byte for byte (a stored answer may differ only in its
  tail), and every radio that carried the first copy, the manager's own included, would drop that frame as already
  seen. So every answer under the `xid` of the last one sent to that peer counts as a repeat, whatever it says, and
  on the point-to-point path it carries
  a trailer outside the message: a repeat count (1 to 255, never 0) after each full frame, and a NUL then the count
  after the last frame's text. A receiver ignores bytes past a full frame up to one cipher block, and ends a last frame
  at its first NUL (the message holds none). The count starts again after a reboot. A receiver older than this ends a
  last frame at its trailing zeros instead, so it drops a repeat whose last frame is full. The channel needs no
  trailer: each of its frames carries a byte that changes on every send.
- **A frame addressed to this node stops here.** It is not repeated further, so the target's radio stays listening for the rest of the message.

## 5. Results and correlation

- **Correlated on the job, not the transport.** A signed request's result carries its `id`. A request that carries a
  `job_id` (every one but the plain reads of AUTHORITY section 7.1) also gets the job's identity,
  `#<issuer>:<job_id>`, with the issuer's first 12 hex digits (the identity the job table already keys on).
- **A refusal is correlated too.** A request refused after its signature verified (check 3 of AUTHORITY section 7:
  wrong device, replay, busy, a class the caller lacks) carries the job's identity, read from the verified body,
  never by scanning the wrapper's text. A request refused before that (too large, not a wrapper, an unknown issuer, a
  bad signature) has no verified body. Its answer, where one is allowed (section 7: point to point only, within the
  budget), carries the frames' `xid` only, so the manager can match it to the message it sent.
- **A retry is a retry, on any path.** A manager that gets no answer re-sends the same signed request, unchanged, on
  the same path or another (AUTHORITY section 8). It gets the stored result, or `duplicate`, or the job's current
  state. A stored id belongs to the operation that produced it (DEVICE_INTERFACE section 3), so a retry under another
  operation is `id-in-use`. Nothing runs twice.
- **No answer, refused and done are different.** A manager that gets nothing does not know whether the request
  arrived. It re-sends, and the answer tells it. `refused`, `invalid`, `unknown-op`, `unsupported-version` and `busy`
  guarantee that nothing ran, as on every link. A job's terminal result is owed (OPERATIONS section 3.2) and is
  fetched with `job.get` over any path if the LoRa reply was lost.

## 6. Replay

- AUTHORITY section 8 applies unchanged: one strictly increasing `job_id` sequence per member, persisted before the
  request runs, shared by every transport.
- **A watermark is never reset by a reboot, a route change, a new LoRa session or a change of path**, and a device never
  adopts a sequence that "restarted" below its mark, however many verified ids arrive in a row. A manager that lost its
  sequence reads its mark or is re-admitted (AUTHORITY section 8).
- A frame that is reassembled after a reboot does not exist: reassembly lives in RAM and is cleared by the reboot
  (section 1), so a half-received request never completes after it.

## 7. Airtime

- **Through the duty window.** Every frame the device sends on this path goes through the Dispatcher's sliding-hour
  duty window like any other transmission ([UPSTREAM_DELTA](../UPSTREAM_DELTA.md)), at the regulatory floor of the
  channel in use.
- **Nothing unverified may cost airtime it can multiply.** Anyone can make a node key, so anyone can address a node
  point to point with a valid pairwise MAC. On the channel any member can, and the sender prefix proves nothing. So,
  as a hard limit:
  - **Before check 3 of AUTHORITY section 7 passes, the device never floods, and never answers on the channel.** On
    the channel everything before check 3 is a silent drop, counted.
  - **On point to point, an answer to an unverified request** (a refusal before check 3, `parts-missing`) goes only on
    a known direct path. Such answers share one budget across all peers: a token bucket of 4 per minute, under the
    duty window. Beyond it they are dropped and counted. A per-peer budget would not hold, since keys are free.
  - **A verified result** may use the known path or flood.
- **Counted where a manager can read it.** `status.get` reports `lora`: `frames`, `incomplete`, `dropped_bad`, `dropped_budget`, `dropped_deadline`, `dropped_memory`, `evicted` and `binding_reads` (how often the management binding was read from flash), since boot. A request reads the binding only if it can change it. A Companion that has received a reply frame also reports `rf`, the manager's side: `replies` (reply frames received for its `rf.request`), `completed` (replies reassembled into a message) and the same drop counts, so a manager that hears no reply can see where it stopped. A reply still missing frames 60 s after its first (on the channel at a slow setting, its longer window: section 3) counts in `incomplete`, and `last_incomplete` gives its `xid`, `count` and `have`, a mask of the frames that came (bit i: frame i). A Companion that has queued a LoRa management frame also reports `lora_tx`, what became of the frames it sent since boot: `first_queued` and `first_sent` count a message's first frame (frame 0) apart from `rest_queued` and `rest_sent`, then `failed` (the radio refused it), `held` (it waited for airtime) and `untracked` (more in flight than the 8-slot trace keeps). It reads the sender's side of a lost frame, as `rf` reads the receiver's. `lora.trace` gives the timing: the last 8 frames sent here (`sent`, [index, ms]) and the last 8 reply frames heard (`heard`, [xid, index, ms]), against `now_ms`, so a lost frame can be placed against its neighbours. It is a read of its own because a whole `status.get` with both rings no longer fits one signed result on an enrolled manager. *(Since v0.3.7. In v0.3.6 the rings were in `status.get`, whose signed answer an enrolled manager could then refuse as `too-large-to-sign`.)* `rf`, `lora_tx`, `events_dropped` and `cable_dropped` are never in a `status.get` answered over LoRa: with them a Companion's whole status would not fit one signed reply. `rf.last_incomplete`, `lora_tx`, `events_dropped` and the rule against them over LoRa are in v0.3.6 and later.
- **The first answer after a boot is slow.** The window is seeded at its limit after a boot, so that answer waits: about
  27 s in the simulator, not measured at real radio settings. A manager allows for it.
- **Deferred is a state, never a silent drop.** A reply the duty window holds is queued with its deadline. It is sent
  when the window allows, or dropped at its deadline and counted. It is never lost without a trace. The manager's
  re-send then gets the stored result. Every frame of a reply is the same message, so a window that holds frame 3
  holds the rest behind it, and frames of two messages never interleave.
- **A multi-frame message starts only when all of it fits.** The target reassembles within 60 s, so frames that drip out
  one by one as the window ages (a freshly booted device has it seeded full) arrive as a lone frame and expire as
  `parts-missing`, each attempt lost whole. So neither end starts such a message into a window that cannot take it:
  - *A request relayed by `rf.request`* (a Companion or an enrolled Repeater) is checked before anything is queued, at the
    airtime of every frame as a full one, against what the window has left now. If it does not fit, the answer is `busy`
    with `error` `duty` and `result.wait_s`: the seconds (rounded up, at least 1) until it fits if nothing else is sent. It
    queues and keeps nothing; the manager surfaces `wait_s` to its caller and sends the same request again later. A message
    larger than the whole window's limit can never fit and is answered `invalid` with `error` `too-large`. The check
    applies to a one-frame message too.
  - *A reply of more than one frame* does not start until the whole of it fits the window. It waits, within its 10-minute
    deadline, and is dropped and counted at the deadline as any held reply is. Once its first frame has gone, the others
    follow at the frame gap as before.
  The estimate is of the packet's size, over-stated (header, path, addresses, MAC and the cipher padded to its block), so
  a request that is admitted may still be held briefly, never the reverse.
- **Control is not starved by bulk.** No budget separate from the duty window applies to this path. Bulk work on
  LoRa, the image bytes of [LoRa updates](LORA_UPDATES.md), cannot spend the airtime that a reply, a `parts-missing` or a revert needs:
  it stops at 80% of the window (LORA_UPDATES section 9).
- **No storms on a group channel.** On the channel only the addressed node ever answers. There is no "who is X"
  broadcast that every member answers, no acknowledgement of frames that are not for this node, no answer to an
  unsigned or wrongly addressed frame, and no `parts-missing`.
- **One request at a time per member** (AUTHORITY section 8). The device runs at most one state-changing job at a time
  (OPERATIONS section 3.3), so a busy channel cannot queue work faster than it is answered.

## 8. Every state ends

Each LoRa management state has a deadline, after which it returns to idle and frees its memory:

| State | Deadline | Then |
|---|---|---|
| a message being reassembled | 60 s from its first frame; on the channel, longer at a slow setting (section 3) | discarded; `parts-missing` (section 4) |
| a reply held by the duty window | 10 min | dropped and counted; the result stays owed or cached |
| a peer session (reassembly, queued replies) | 15 min without traffic | cleared; its results stay cached or owed |

A finished job leaves nothing behind on the LoRa link: its result is cached or owed (sections 5 and OPERATIONS 3.2),
and the link's buffers are freed. The figures are to be confirmed against measured airtime on the slowest preset in
use (section 10).

## 9. Conformance

- The same signed operation runs over the point-to-point path and over the channel, with the same result and the same
  effect, and is refused alike for the same caller.
- None of these runs a request twice: a wrong target or issuer, a replay, missing or reordered frames, a lost reply,
  a reboot between request and retry, a retry over the other path.
- A refused request's answer carries its job identity. A request that cannot be reassembled gets `parts-missing`
  where an answer is allowed.
- On the channel, only the addressed node transmits in answer to a request, in every test.
- N forged frames, with fresh keys and fresh `xid`s on point to point and forged prefixes on the channel, produce at
  most the unverified budget's worth of transmissions, none of them a flood and none on the channel.
- An operation not listed for a path answers `unknown-op` there, so a point-to-point-only operation is not run over the
  channel.
- A reply the duty window holds is sent later or counted as dropped, never lost silently. Every state of section 8
  returns to idle by its deadline.
- Software conformance in the simulator for every role that carries it, and real-board evidence on the four hardware test boards.

## 10. Open for review

Decided in review: the operations offered over LoRa (section 2), the results the channel may carry (section 3.2), and
the limit on unverified answers (section 7). Still open:

1. **The 1,024-byte bound** (section 4) is 8 frames of 128 bytes. A signed `config.apply` of one key took 5 frames in the simulator.
   It is to be checked against a real one with several keys.
2. **The deadlines** of section 8, and the unverified budget's 4 a minute, are to be confirmed against airtime on the
   slowest preset in use, with the duty window's boot seeding taken into account.
3. **Roles.** All three carry both paths. A Repeater or Room server reads no group but its bound management channel.
