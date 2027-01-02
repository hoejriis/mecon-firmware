# Device interface v1

One logical device model reached over MQTT, USB and BLE. A Backend talks to the device directly over MQTT, or through a Reader that bridges USB or BLE; the device answers the same requests with the same results either way. Native MeshCore 1.18 Companion frames and the Repeater console stay exactly as they are beside it.

> Version 1.0. Implemented by the Companion over USB, BLE and, on the Heltec boards, MQTT, and by the Repeater and Room server over their console and, on the Heltec boards, MQTT (section 7). Where another page of the contract set differs from this one on wire details, this page wins.

## Decisions

### 1. Identity

- `device_id`: 16 random bytes generated on first boot, stored in their own file, written as 32 lowercase hex digits. Distinct from the native node public key, which a key rotation changes, and from any Backend row. Whether a reset scope keeps or regenerates it is decided with enrollment; until then the native factory reset and the rescue `erase` regenerate it.
- Every `hello` reports both `device_id` and `node_key` (the native public key, hex); a status snapshot reports `device_id` only. Correction 2026-11-08: this line said every status snapshot carries `node_key` too, which no build has done. `hello` also carries `device_id_sig`, the node key's signature binding the two, and, for `args.nonce`, `nonce` and `device_id_sig_nonce` ([authority contract](AUTHORITY.md) section 3.5).
- **How a Backend learns it before MQTT.** The first `hello` travels over a direct path at enrolment: USB, or BLE through a Reader bridge. MQTT credentials reach a device only after that, so the Backend knows `device_id`, and can add `mecon/<device_id>/#` to the device's broker ACL, before the device ever publishes there. The broker username is the Backend's choice (it may rotate logins by generation): the device accepts any username and publishes under its `device_id` whatever it is.
- **A device already on MQTT when it gets this interface** (an in-place upgrade) never makes that direct-path `hello`, and from its first boot on the new build it publishes under `mecon/<device_id>/`, which its broker ACL does not yet cover. The Backend asks it for its `device_id` with the CLI line `get device.id` (or `get device.id <nonce>`) on the device's legacy `mecon/<node id>/cli/req` topic, which its existing login already covers. The answer is `> <device_id> <sig>` (with `<nonce>` appended for the nonce form). The Backend verifies `<sig>` against the node key of that login ([authority contract](AUTHORITY.md) section 3.5), then adds `mecon/<device_id>/#` to that same login. Nothing is granted up front.

### 2. Versions

- One interface version, `MAJOR.MINOR`, starting at `1.0`. A request carries the major it speaks (`"v":1`); a device that does not speak that major answers `unsupported-version` and executes nothing. A minor adds operations, fields or event types and never changes the meaning of an existing one.
- Each operation family that can evolve on its own (settings schema, each telemetry stream) carries its own profile version in its result, so a stream can change without a new interface major.
- Unknown fields are ignored. An unknown operation is refused (`unknown-op`). Authority that is not understood is never granted.

### 3. Envelope

UTF-8 JSON objects. A string may write any character as `\uXXXX`, a character outside the Basic Multilingual Plane as a surrogate pair, or send it as raw UTF-8: a string is decoded to UTF-8 before any check, so its length and character rules apply to the decoded bytes. A lone or reversed surrogate is `invalid`. *(Since v0.3.9. Before it, every `\u` escape was `invalid`, so a client whose encoder escapes non-ASCII, as Python's `json` does by default, could send no character outside ASCII.)* Three shapes:

```json
{"v":1,"id":"r-17","op":"config.get","args":{"keys":["name","radio"]}}
{"v":1,"id":"r-17","status":"ok","result":{ ... }}
{"v":1,"ev":"health","seq":42,"epoch":7,"ts":1792843200,"data":{ ... }}
```

- `id`: chosen by the requester, 1 to 32 characters of `[0-9A-Za-z._:-]`, unique per request. The device echoes it on the result. For operations that change state the device keeps, in one cache shared by every transport:
  - the last 8 ids with their results (each up to 384 bytes, enough for an apply of about eight keys): a duplicate from the same caller (a reconnect, a retried write) gets the stored result instead of a second execution;
  - an 8-byte hash of each of the last 64 such ids: a duplicate whose result is no longer kept gets `failed` with `"error":"result-expired"`, never a second execution.
  A stored id belongs to the operation and the caller that produced it. The caller is the principal, and the link where there is one: the cable, a paired phone, the broker session.
- **The same id under another operation, or from another caller,** gets `invalid` with `"error":"id-in-use"`. It gets neither the stored result nor a run.
- **Why:** a duplicate runs no handler, so a caller check made inside one (`ble.pin.get`, `identity.key.export`, `deployment.reset`, `device.reset bonds`) would not see a replayed id. An open read also cannot fetch a write's result by naming its id.
- **Signed requests are kept under their signed body,** so a signed retry over any transport still gets its stored result.
- **An operation that is not kept** (`update.chunk` among them) runs again on every send, whatever the transport. A duplicate is checked against the caller's authority as it is now (refused if that has been withdrawn) and nothing else: changes of roster or authority do not clear the cache. A reboot does; every result carries `epoch`, so a requester that sees `epoch` change must not retry a state-changing request blindly but read the state first. A read is not kept: running it again is harmless.
- `status`: `ok`, `refused` (not authorized; nothing executed), `invalid` (malformed or bad arguments), `unknown-op`, `unsupported-version`, `busy` (a bound was reached; retry later), `failed` (executed and failed; `error` says why). `refused`, `invalid`, `unknown-op`, `unsupported-version` and `busy` guarantee that nothing ran.
- `ts`: Unix seconds when the device clock is set, `null` when it is not. `epoch`: a counter kept in flash and incremented on every boot, carried on every result and event, so `(epoch, seq)` orders events across reboots even while `ts` is `null`.
- `seq`: one sequence per stream per device, not per subscription. An event is produced once and the same `(epoch, seq)` goes to every transport subscribed to its stream, so a Backend receiving it over MQTT and over a Reader bridge can drop the second copy. An event dropped on one transport (its queue full) leaves a gap on that transport only.
- Absent, `null` and `0` mean different things: absent = not supported by this build; `null` = supported but unknown now; `0` = measured zero.
- Size bound: 4,096 bytes per message after reassembly. A result that would be larger is paged by the operation (`cursor` in, `next` out).
- `auth`: reserved for signed authority. A v1.0 device implements none, so a request that carries `auth` is `refused` rather than run as if it were unsigned.

### 4. Operations v1.0

| Operation | Does | Authorized as |
|---|---|---|
| `hello` | interface versions, `device_id`, `node_key`, role, hardware, firmware and upstream versions, `variant` (the build, as a release's update set names it; absent on v0.2.0 and earlier; the device's preflight still checks a manifest's own). **`variant` is the identity:** a manager tells the build, and matches releases, by `variant`, never by `hardware`. It is the build environment's name, at most 64 characters of `[A-Za-z0-9._-]`; a release's variants are a subset, at most 48 characters of `[A-Za-z0-9_]`. **`hardware` is a display name:** the board's own name in printable ASCII. On every board a release covers it is at most 24 characters, the manifest's limit, since a manifest must match it; some other boards' names are longer (37 at most today), so a manager accepts up to 64. It is not stable for one board or one build: a Heltec V4 reports `Heltec V4 OLED` or `Heltec V4.3 OLED` by the front end it finds, capability list (paged: `cursor` in, `next` out; every page is a whole `hello` answer that follows `hello.result.json`, the first page lists `hello` itself and a later page only the rest of the list; one page unless a signed result with a nonce would outgrow the 1,536-byte limit; besides the operations and streams it may hold `update.lora.deflate`, on a build that takes a deflate transfer over LoRa, [LORA_UPDATES](LORA_UPDATES.md) section 6, and `update.stage.apply`, on a board whose apply loader applies a stage image, [UPDATES](UPDATES.md) section 3.1); over the cable, where the device knows its receive ring, `limits.rx_bytes`: the framed bytes (each frame with its 3-byte header) a request may take and still arrive whole however long the device is busy. A Heltec V3 reports 1,869, a Heltec V4 4,429. A manager keeps a cable request within it, for example by its update chunk size. Over a Repeater's or Room server's console, `limits.line_bytes` instead: the longest request envelope a line may carry (4,096; section 7); a console whose `hello` has no `limits` reads 1,600 | read |
| `status.get` | the current status snapshot (the same document MQTT publishes as `status`) | read |
| `lora.trace` | Companion: the timing of the last LoRa management frames sent and reply frames heard | read |
| `config.schema` | settings this build has: key, type, range or enum, writable, write-only, whether a reboot is needed (paged) | read |
| `config.get` | values of the requested keys (write-only keys report `"set"` or `"unset"`) | read; secret keys as the CLI decides |
| `config.apply` | a list of key/value writes, checked as a whole before any is applied; one result per key. With `"confirm":{"within_s":N}` (N 30 to 900, default 300) it is applied tentatively and reverted unless confirmed; any caller but the unsigned cable must send it for a key the schema marks `confirm` ([operations contract](OPERATIONS.md) section 3.4) | write, per key |
| `sub.start` / `sub.stop` | start or stop a telemetry stream on this transport, with a requested rate and lifetime | read, per stream |
| `deployment.get` | the stored authority set and its signature, the epochs and revisions, the fallback flag and each member's sequence mark ([authority contract](AUTHORITY.md) section 6.3) | open read |
| `deployment.provision` | first provisioning into a Deployment, or a signed re-enrolment ([authority contract](AUTHORITY.md) section 6.1) | write; unsigned only from the USB cable, and only for a first provisioning (never over BLE, whatever the PIN) |
| `deployment.authority_update` | a newer DAK-signed authority set with any rotations before it ([authority contract](AUTHORITY.md) section 6.2) | any caller (it carries its own signature); rate limited |
| `identity.rotation` | the rotation statement the old node key signed, `{"rotation":{"statement":"<signed text>","sig":"<base64>"}}`, or an empty result when the key was never rotated; `deployment.get` carries the same member, only for a caller that may read ([authority contract](AUTHORITY.md) sections 3.5 and 11) | read: the statement names `device_id`, so untrusted links are refused |
| `identity.rotate` | a new node key for a new owner; drops what was made with the old one (a Companion's contacts and message queue, a Repeater's or Room server's client ACL, a Room server's posts), keeps configuration, the record and `device_id` ([authority contract](AUTHORITY.md) section 11) | signed and sensitive; refused without a readable record |
| `job.get`, `job.list` | one job, `{"job","op","state","owed","result"}` (and `confirm_left_s` while awaiting confirmation), or every job with the table's `open` and `owed` counts ([operations contract](OPERATIONS.md) section 3) | read; plain reads when signed |
| `job.ack` | releases an owed terminal result, `{"acked":true}` | read; once a device holds a Deployment record, signed with a `job_id` |
| `job.cancel`, `job.confirm` | cancel a job, or revert it if it has applied; confirm a change awaiting confirmation | every CLI class the job's change needed |
| `update.manifest` | stage a signed release manifest in RAM, checked against the release keys and this device ([UPDATES](UPDATES.md) section 8) | read |
| `update.manifest.part` | one part of a release manifest, at most 4 parts; the last stages it as `update.manifest` does ([LORA_UPDATES](LORA_UPDATES.md) section 5) | read |
| `update.offer` | open an update job for a staged manifest, after preflight; a push offer answers the job's `transfer_token` ([UPDATES](UPDATES.md) sections 4 to 7) | update: signed, or the cable of a device with no Deployment record |
| `update.chunk` | one piece of the image at the offset expected next; answers `{"next"}` ([UPDATES](UPDATES.md) section 6) | the job's transfer token, in place of a class |
| `update.status` | the open update job, the security floor and the staged manifests | read |
| `update.floor.recover` | rewrite a security-floor store that cannot be read (a torn nRF52 floor page) to max(the compiled security version, the highest floor slot that still verifies), dropping any hold; answers `{"floor","source","slot_max","holds_dropped","torn_slots"}`; a readable store is `invalid` `floor-page-readable` ([UPDATES](UPDATES.md) sections 4 and 5). Only on the nRF52 builds with a floor page and the simulated boards. *(Since v0.4.1.)* | update; signed only: `signature-required` unsigned on a standalone device, `unauthenticated` once enrolled |
| `channel.list` / `channel.get` | the native channel table: per used slot its name, the one-byte channel hash, the key size and the `favourite` mark, never the secret; `list` is paged by 8 used slots (`cursor` in, `next` out). Companion only | read |
| `channel.put` / `channel.remove` | write or clear a slot of the native channel table, as the app's `CMD_SET_CHANNEL` does: a name of 1 to 31 bytes and a 128-bit key as 32 hex digits, and an optional `favourite` (true or false, default false; results and `channel.list` carry it): only a favourite channel's messages notify the Companion's screen and buzzer, and the same channel written again keeps its mark, a different channel or a removal clears it; a key another slot holds is `failed` `duplicate-secret`; a table that cannot be saved is `failed` `write-failed` with the slot unchanged, in RAM and on flash. A slot holding a key under an empty name counts as present for `remove`. Companion only | write |
| `contact.list` / `contact.get` | the native contact table: per stored contact its key, name, type, protection flag (`fav`), last advert, hops and position, never the shared secret or the path bytes; `list` is paged by up to 6 contacts in record order (`cursor` in, `next` out; a record number, so adds and removals between pages never skip or repeat a contact that stays); `get` takes the whole key as 64 hex digits. Companion only | read |
| `contact.put` / `contact.remove` / `contact.protect` | write the native contact table as `CMD_ADD_UPDATE_CONTACT`, `CMD_REMOVE_CONTACT` and the favourite flag do: a put adds a contact (name and type required; type 0 has no spelling) or updates the fields it names, keeps the contact's flags and path, and never grants telemetry or the remote CLI; a full table overwrites the oldest unprotected contact when the overwrite setting is on, otherwise `failed` `table-full`; a repeat is the same state (`changed` false, nothing written); `remove` of a key that is not stored is `ok` with `removed` false; `protect` takes `protected` true or false and a key that is not stored is `failed` `not-found`. Saved by the native lazy write. Companion only | write |
| `message.send` / `message.get` / `message.list` / `message.ack` | send one native direct or channel message, and read what became of it ([operations contract](OPERATIONS.md) section 6). Results follow `message.send.result.json`, `message.get.result.json`, `message.list.result.json` and `message.ack.result.json` |
| `inbox.list` / `inbox.ack` | read what the Companion received from a copy kept for the manager, and release it, with the native queue left to the stock app ([operations contract](OPERATIONS.md) section 6.4). Results follow `inbox.list.result.json` and `inbox.ack.result.json` |
| `message.deliver` | a message the device missed, to the local stock app, marked in its text and never on the radio ([operations contract](OPERATIONS.md) section 6.5). The result follows `message.deliver.result.json` |
| `mgmt.channel.get` / `bind` / `rotate` / `unbind` | the management channel: one native slot marked as the channel a manager reaches the device on, its state (none, bound or stale), and its changes, which confirm-or-revert for anyone but the cable ([management channel](MANAGEMENT_CHANNEL.md)). Companion only | read (`get`); write |
| `cli.run` | one console line, run as the Deployment member who signed the request; answers the line's class, whether it ran, and the console's reply (at most 512 bytes) ([operations contract](OPERATIONS.md), "A console line, signed"). Listed in `hello` on every build with the interface, over every link but LoRa. Since v0.4.0. | write; signed only; then the line's own class for the signed principal (the `secret` class and a line that reboots at once refused) |
| `cancel` | stop a paged or long operation by its `id`. **Not implemented** in v1.0 on any build; it is not in the capability list | as the operation |

**A Backend's health, diagnostics, log and ownership screens use these operations; there are none by those names.** Each exists once, with its own class and link rules ([matrix](OPERATIONS.md#51-device-interface-operations), [streams](TELEMETRY.md#2-streams)).

| For | Operation | Notes |
|---|---|---|
| health | `status.get`; the streams `health`, `runtime`, `radio`, `power` and `connectivity` | `board.get` adds the boot reason, boot voltage and power source on a Repeater or Room server |
| diagnostics | `debug.list`; the `debug` stream | signed and sensitive, unless asked over the cable on a device in no Deployment; never over LoRa ([Debugging](DEBUG.md)). `lora.trace` has the timing of the last LoRa management frames on a Companion. `diag.wifi.scan` is designed, not built |
| log tail | `audit.list` for the history, newest first, 1 to 8 entries a page; the `logs` stream for each new entry | the class is `posture`, never over LoRa. `"kind":"cli.run"` reads the signed console lines instead. `log.read` is the packet log of a Repeater or Room server, from its console only: it is not the log tail |
| assign a device | `deployment.provision`, for a first provisioning or a signed re-enrolment | a first provisioning needs the USB cable ([authority](AUTHORITY.md) section 6.1) |
| pass a device to a new owner in the same Deployment | `identity.rotate` | a new node key; `identity.rotation` proves it to a manager that lost the result ([authority](AUTHORITY.md) section 11) |
| retire a manager | `deployment.authority_update` with a set that lists it in `revoked` | its requests are then refused `issuer_revoked`. The device stays in the Deployment |
| retire a device | `deployment.reset` | removes the Deployment record and keeps the node key, `device_id` and configuration. Signed, over USB only, in Normal; a corrupt record has its own row in [authority](AUTHORITY.md) section 11. Never over a broker or LoRa |

`device.reset` does not retire a device: its scopes `deployment` and `identity` answer `invalid`, `use-deployment.reset` and `use-identity.rotate`. Its `factory` scope erases everything, `device_id` included, from the cable only once the device is enrolled ([operations contract](OPERATIONS.md) section 3.5).

Native operations stay native: messaging, contacts, channels, adverts, clock, reboot and key import/export keep their Companion commands and CLI lines. The interface operations that reach the same state ([managed operations](OPERATIONS.md)) stand beside them, on the same tables. Telemetry families and their streams are specified in [telemetry](TELEMETRY.md).

### 5. Settings: one store, the CLI's

`config.get` and `config.apply` are built on the existing CLI settings, not beside them. Each schema key maps to the CLI `get`/`set` it stands for (`name` → `get name`/`set name`, `wifi.profile.1.ssid` → `set wifi.profile 1 ssid`), so there is one store, one validation and one audit trail. A key the CLI has no line for does not exist in the schema. Nor does a key for hardware the board lacks: a build without Wi-Fi (the Wio Tracker L1 and SenseCAP T1000-E Companions) lists no `wifi.*` key and no `connectivity.mode`, and `config.apply` of one is `invalid`, as for any key the device does not have.

Indexes in keys are **0-based**, as in the CLI: `wifi.profile.0.ssid` is the first profile, `wifi.profile.1.ssid` the second, `mqtt.profile.0.host` the first broker profile.

### 6. Authorization

Every operation and every key is checked by the CLI privilege engine (`src/helpers/cli/`) with the caller's real context: transport, how it authenticated, and the posture. The same table decides for a CLI line and for an interface request, so a transport change never upgrades a permission and a bridge cannot add any. A request refused by the table never executes and is audited like a refused CLI line. Its `error` names the reason in the CLI's words: `untrusted-transport`, `not-permitted`, `broker-not-verified`, `broker-read-only`, `enrolled-unsigned`, `locked`, `hardened`, `local-only`, `remote-limited`, `remote-cli-off`, `default-password`, `key-hardened`, `ethernet-console-off` or `no-unlock-secret`. A refusal that the authority checks make before the table (`unauthenticated`, `deployment_record_corrupt`) keeps that code. Signed authority is one more caller kind in that table.

### 7. Framing per transport

**A Reader bridge** carries reassembled envelopes verbatim between the device and the Backend, tagged with the transport; it never builds or alters `id`, `op`, `args` or `auth`. A Backend may stamp its own receive time beside an event whose `ts` is `null`.

**USB and BLE (Companion builds).** One Companion command code, `0x7F` (`CMD_MECON`), carries interface traffic in both directions; native codes are untouched and a stock app never sees `0x7F` unless it sends it. Each frame is:

```
0x7F | xid (1 byte) | index (1 byte) | count (1 byte) | up to 168 bytes of the message
```

- `xid` numbers messages per direction; `count` is the number of frames in the message (1 to 25, so at most 4,096 bytes), `index` counts from 0.
- One inbound message is reassembled at a time per transport, in a buffer allocated when it starts and freed when it is taken or dropped. A frame for a new `xid` while one is incomplete discards the incomplete one; a message incomplete after 5 s is discarded. Either answers `invalid`, `incomplete`, at most once a second per link: one lost byte can make many frames read as new messages, and that is still one lost request. Every frame but the last carries exactly 168 bytes, so frames may arrive in any order; a repeated frame is ignored. A board's USB UART can lose bytes under mesh traffic, so a client resends a request answered `invalid` / `incomplete`; on a Heltec V3 that is about one multi-frame request in a thousand.
- **One request at a time.** A manager sends its next request when the previous one has an answer, or after about 8 s without one, on every transport and for every operation, reads included. An answer with an empty `id` counts as the answer. The device handles one message at a time, and what waits takes memory: on a Heltec V3 with a verified broker session, the same stream renewals took the lowest free heap to 3,984 bytes when sent together and left it at 15,708 when each waited for its answer.
- **After `invalid`, `incomplete`,** wait for about 800 ms of quiet and send the same request again. Over a UART, a request longer than `hello` `limits.rx_bytes` can be cut while the device's loop is busy (a Heltec V3's receive ring was 1 KB before v0.3.5 and is 2 KB since); a request within it arrives whole. Keep a cable request within it. A resend is safe: nothing ran.
- Outbound results and events are queued per transport in a bounded queue of 8 messages. Events may fill at most 7 of them and must leave 512 bytes free; past that an event is dropped, which leaves a gap in its stream's `seq` and in `usig_seq` on that transport. On a Companion, `status.get` reports these drops since boot as `events_dropped`. *(Since v0.3.6.)* A stream's own drop counter covers only events over its rate. A result that does not fit is replaced by a short `busy` / `queue-full` under the same `id`, which always fits in the bytes events had to leave. The operation has run by then: send the same `id` again for its result, which comes from the result cache and runs nothing twice. With all 8 slots taken, even that has no room and the request gets no answer: this takes a burst of requests sent without waiting, which the rule above excludes, and the same `id` sent after the wait recovers it. Frames of different messages are never interleaved.
- Interleaving with native pushes is normal: a client must skip native frames while it waits for its result, as it already must for native requests.

**MQTT.** Under `mecon/<device_id>/`:

| Topic | Direction | Content |
|---|---|---|
| `req` | to device | request envelopes |
| `resp` | from device | result envelopes, QoS 0, not retained |
| `ev/<stream>` | from device | event envelopes, QoS 0, not retained |
| `status` | from device | the status snapshot, retained, with a last will `{"online":false}`. `online:true` means requests are accepted: for 1.5 s after subscribing a device ignores requests, because retained ones arrive then, and it publishes this when that ends. A planned departure replaces it with `{"online":false,"reason","mode"}` and closes the session cleanly, so the broker drops the last will: a standalone Companion switching from Wi-Fi to BLE publishes `{"online":false,"reason":"connectivity-mode","mode":"ble"}` before its restart *(since v0.4.8)*. A Backend reads it as "reachable over BLE (and LoRa)", not as a lost device |

One status topic: a build that speaks this interface publishes `mecon/<device_id>/status` (with its last will) and no longer publishes the earlier `mecon/<node id>/status`, so presence never comes from two last wills. Which topic a device uses follows from its build; `hello` reports the interface version.

No fragmentation. On a build with the interface the MQTT client's buffer is 1,600 bytes (512 without it), which bounds a message over MQTT at about 1.5 KB rather than the 4,096 bytes of the frame transports: every v1.0 result fits (paged results are paged to fit), and a larger request is dropped by the client library. The client publishes at QoS 0 (PubSubClient has no QoS 1 publish), so a lost result is recovered by retrying the request with the same `id`, which returns the stored result for a state-changing operation. The CLI topic's guard applies here too: requests arriving in the first 1.5 s after the subscription, where a retained message lands, are dropped, so a retained request never runs again at a reconnect. The existing `mecon/<node id>/cli/req` and `cli/resp` topics stay for the CLI line until the interface covers what they are used for, then they are withdrawn.

**Repeater and Room server.** They have no Companion framing. Over USB they take the same envelope as one line on the console, prefixed `mecon> `; over MQTT, where a build has it, as above. Over LoRa the remote-admin path keeps the CLI, and signed requests travel beside it ([management over LoRa](LORA_MANAGEMENT.md)).

- A request is one line, `mecon> <envelope>`, ended by CR or LF. The console echoes the seven characters of the prefix as it echoes any typed text; from there on the line is the interface's and is not echoed, so the console's 160-character limit does not apply. The envelope after the prefix may be up to 4,096 bytes (the request bound of the frame transports, section 3), so a signed `deployment.provision` carrying a whole authority set fits; the prefix and the ending CR or LF are not counted. `hello` reports the figure as `limits.line_bytes`; a console that does not report it reads 1,600, and a manager refuses a longer request before sending it. A result or event the device prints is at most 1,600 bytes of envelope, so a whole line it writes, with the prefix and CRLF, is at most 1,609 bytes. A longer line is refused with `busy`, error `line-too-long`, and the id `""` (it is never read), and nothing of it runs.
- The result comes back as one line `mecon> <envelope>`, after the CR LF that ends the echoed prefix. Events of a subscription (`stream.health`) come back the same way, between requests. A client reads lines, takes those that start with `mecon> {`, and skips everything else: the echo, logs and stock CLI replies.
- The caller is the console, that is the cable: every operation and key is decided by the CLI privilege table exactly as the same console line would be.
- `hello` reports `role` `repeater` or `room`. `status.get` and the health stream carry no `contacts`, which these roles do not have.
- Settings use the role's own CLI. The Repeater and Room server share one settings CLI, and so one key table: `name`, `tx`, `radio`, `lat` and `lon` (signed decimals within 90 and 180), `repeat`, `advert.interval` (minutes, kept in 2-minute steps, so an odd value reads back one lower), `flood.advert.interval` (hours), `flood.max`, `loop.detect`, `allow.read.only` and `owner.info`; the Repeater alone also lists `battery.guard` (since v0.3.16) and `region.neutral` (last); the Companion lists `battery.guard` too. `guest.password` is not offered: its CLI line reads it back in clear, so it cannot be write-only here.

### 8. Resource bounds and the radio loop

- Requests are parsed and answered in the main loop in bounded steps; no operation blocks on a network or BLE write. A paged result is produced page by page.
- Each subscription has a bounded rate, a lifetime after which it ends unless renewed, and a drop counter reported in its events. A slow or vanished consumer costs dropped events, never loop time.
- Memory: the id cache, 3.6 KB for the device, and 512 bytes of hashes of older ids; per transport, the outbound queue and, only while a message is arriving, its reassembly buffer (at most about 4.1 KB). The implementation records the measured total against the heap figures in [PLATFORM](../PLATFORM.md).

### 9. Conformance

Published with the implementation, in this repository:

- a JSON Schema for each envelope shape and each v1.0 operation;
- example requests and results, used as fixtures by the tests;
- a reference client (Python, `tools/`) that speaks USB, BLE and MQTT and runs the conformance suite against a simulated board and a real one.

A third party should be able to implement a client from this page, the schemas and the fixtures alone.

Published so far (v1.0 first cut):

- [`schema/`](schema/): `request.json`, `result.json`, `event.json`; one `<op>.result.json` for every operation in the capability lists, and one `event.<stream>.json` for every stream;
- [`fixtures/requests.json`](fixtures/requests.json): requests with the status (and result schema) a v1.0 device must answer, plus a transport case. A case that only applies to some roles lists them in `roles`; [`fixtures/framing.json`](fixtures/framing.json): one message and its exact `0x7F` frames;
- [`tools/mecon_iface.py`](../../tools/mecon_iface.py): the reference client (framing, reassembly, envelope; transport-neutral), and [`tools/mecon_schema.py`](../../tools/mecon_schema.py), a dependency-free checker for every keyword these schemas use; a keyword it does not know fails the check.

- [`fixtures/config_schema.recorded.json`](fixtures/config_schema.recorded.json) and [`fixtures/config_radio.recorded.json`](fixtures/config_radio.recorded.json): the whole settings schema and real radio writes and reads, recorded from one build (the Companion); [`fixtures/config_schema_server.recorded.json`](fixtures/config_schema_server.recorded.json): the Repeater and Room server settings schema, recorded from a build without and one with Wi-Fi.

The simulated-board suite (`sim/tests/test_device_interface.py`) runs every fixture against the firmware over USB, BLE and MQTT and checks each answer against the schemas; it fails if a recorded fixture drifts from the firmware.

## Defined elsewhere

This page defines the envelope, framing, identity, versions, settings and the base operations. The rest of the interface is defined in its own pages: [management authority](AUTHORITY.md), [managed operations](OPERATIONS.md), [telemetry](TELEMETRY.md), [signed updates](UPDATES.md), the [management channel](MANAGEMENT_CHANNEL.md) and [management over LoRa](LORA_MANAGEMENT.md). Backfill, outage forwarding and image delivery over LoRa are not part of the generic interface.
