# Debugging a device over its link

> **Status: version 1 (2026-12-25), partly built, on `main` and in no release yet.** Built: the ring, the `debug` stream, `debug.list`, the rules of section 1 and the `boot`, `wifi`, `ble`, `provision`, `config`, `mqtt`, `tls`, `update` and `msg` events of section 5. Not built: `diag.wifi.scan`, and the `dns` and `mdns` events. Each part loses its mark when a release carries it.

A device that cannot join its Wi-Fi, reach its broker or finish an update often says no more than `backoff`, `last=other` or nothing at all. This page defines what a device reports, so that whoever holds a key to it can tell why: the Reader, an agent or a manager. It is reported over the USB cable or any other link the device answers on.

## 1. Who may read it

- **A key to the device.** On a device that belongs to a Deployment, `sub.start` of the `debug` stream, `debug.list` and `diag.wifi.scan` run only for a request that a Deployment member signed ([AUTHORITY](AUTHORITY.md)). This holds on every transport, the cable included, and a local unlock does not stand in for the signature. An unsigned request is refused with `enrolled-unsigned`, and the refusal is audited like any other (`refused`, what `debug`). All three are sensitive in AUTHORITY section 7.1 terms: a signed `sub.start` of `debug` carries the link's `channel_nonce` and no `job_id`, as every private stream's does, and a signed `debug.list` or `diag.wifi.scan` carries a `job_id` and the nonce. A nonce is used once, so a client reads `hello` again before each page. In the CLI privilege table, the `debug` stream and `debug.list` are class `posture`, as `logs` is, and `diag.wifi.scan` is class `private`: the networks a device hears, with their signal levels, locate it by Wi-Fi positioning. Each is also signed only.
- **The link must carry it by itself** (TELEMETRY section 1, the rule for every stream beyond `read`). A signed request is answered over the cable (USB, the console), a BLE link paired with the device's own PIN, and a TLS-verified broker session. It is answered over no other link, whoever signed it: LoRa, the Ethernet console, the open TCP port, an unverified broker session and a BLE link on the default PIN all get `refused` with the CLI's reason for that link.
- **A device in no Deployment.** Nobody holds a key yet, and whoever holds the cable can provision the device. So an unsigned request is answered over the cable (USB, the console) and refused over every other transport (`untrusted-transport`).
- **Why a key and not the cable alone.** What this page reports is more than the CLI shows an unsigned caller: the networks the device hears, addresses, broker host names and the platform's raw error codes. A cable is not proof of being the device's operator.

## 2. What may appear, and what never does

- **May appear:** the SSIDs and BSSIDs the device hears, channels and signal levels, the device's own and its peers' IP addresses, broker host names and ports, a profile's slot number, raw error codes (the ESP-IDF Wi-Fi disconnect reason, mbedTLS error codes, MQTT connect return codes), the reset reason, and timings.
- **Never appears:**
  - a Wi-Fi passphrase;
  - a broker user name, password or MQTT client id;
  - the Repeater's and Room server's admin and guest passwords;
  - a token, key or seed, a PIN or an unlock secret;
  - an invitation code or a signed URL;
  - message text, contact or channel names, or a GNSS position.

  A test sets known values for every one of them, then searches every debug event and answer for them, the boot-before entries of `debug.list` included.

## 3. The debug ring

- **What it is.** A bounded ring of debug entries in RAM, written as things happen, whether or not anyone is subscribed. Writing an entry never waits and never allocates: it costs a copy into the ring.
- **Size.**

  | Board | Entries this boot | Entries of the boot before |
  |---|---|---|
  | ESP32 | 64 | 16 |
  | nRF52 | 32 | 8 |

  An entry is at most 96 bytes, so the ring takes 7.5 KB on an ESP32 and 3.75 KB on an nRF52, and the stream needs no queue beyond it (section 4). A field that would not fit is cut, and the entry says so (`cut`). The size budget records the RAM the ring actually takes.
- **The boot before.** The last entries of the previous boot are kept in RAM that survives a soft reset, a watchdog reset or a crash (an ESP32's no-init DRAM, an nRF52's no-init section). A power-on reset clears them, and so do a power cut, a brownout and a wake from deep sleep or System OFF: only a reset known to leave RAM alone keeps them. A host that opens a USB port in a way that power-cycles the board loses them, so the debug tool must not do that.
- **An entry.**
  - `seq` counts per boot.
  - `up_ms` is the time since boot; `ts` is Unix seconds, or `null` while the clock is not set.
  - `sub` is the subsystem and `ev` the event name.
  - `code` is the platform's raw code, where there is one.
  - Each subsystem adds its own short named fields (section 5).

## 4. Operations

| Operation | Does | Class |
|---|---|---|
| `sub.start {"stream":"debug","lifetime_s"}` | An event stream, with no period. It first sends the ring's entries of this boot, with `"history":true`, then each new entry as it is written. | posture; signed only |
| `debug.list {"boot":"this"\|"previous","from"}` | The ring's entries, oldest first, paged with `next`. It needs no subscription, so a manager that reconnects after a reset can read what led up to it. | posture; signed only |
| `diag.wifi.scan {"fresh","from"}` | The networks the last scan heard, and its age in seconds. `"fresh":true` starts a scan first, unless one is running, and answers when it ends, within 6 s. While the device holds a Wi-Fi link the scan is the same background scan the upgrade check runs, so the link stays up. Each network has `ssid` (empty for a hidden one), `bssid`, `channel`, `rssi`, `auth` (`open`, `wep`, `wpa`, `wpa2`, `wpa3`, `wpa2-wpa3`, `enterprise`) and `profile` (the configured slot it matches, or `null`). Paged 16 to an answer, strongest first, 48 at most. | private; signed only |

`diag.wifi.scan` exists on Wi-Fi builds only, and `hello` lists `diag.wifi.scan` and `stream.debug` in `capabilities` where the build has them.

**Limits.**
- The stream sends at most 20 events a second (a burst of 20). The ring is its queue: one place in the ring for the whole device, so each event is built once and goes, with the same envelope `seq`, to every transport subscribed.
- An entry overwritten in the ring before it could be sent is dropped, and `dropped` in the next event says how many.
- An entry waits in the ring while a subscribed link has no room for it. A link that takes nothing for 5 s holds up the others no longer, and may miss entries: their `seq` is absent there, and `debug.list` has them.
- A new subscription starts the history again from the oldest entry of this boot, marked `history`. A transport that was already subscribed receives that replay too, marked the same way, and can tell an entry it has by its `seq`.
- Entries the device could not send are still in `debug.list` while the ring holds them.

## 5. Events

| `sub` | `ev` | Fields |
|---|---|---|
| `boot` | `reset` | `code` (the platform's reset reason), `name` |
| `wifi` | `scan` | `heard` (networks), `profiles` (the configured slots heard, each `{"profile","rssi"}`; the channels are in `diag.wifi.scan`), `ms` |
| `wifi` | `join` | `profile`, `ssid`, `blind` (no scan could say whether it is in range). The driver picks the access point, so the entry names none |
| `wifi` | `joined` | `profile`, `rssi`, `ip`, `ms` (from `join`) |
| `wifi` | `drop` | `profile` (`null` when no join was under way), `code` (the ESP-IDF disconnect reason), `name` (`not-found`, `auth`, `timeout`, `other`, or `left` for the device's own leave) |
| `wifi` | `backoff` | `ms` (until the next attempt), `why` (`none-heard`, `cooling`, `no-profile`) |
| `dns` | `result` | `host`, `ok`, `code`, `ms` *(not built)* |
| `ble` | `connect` | A central connected; it has not paired yet |
| `ble` | `authenticated` | The link is encrypted with the device's PIN, now or when the bond was made |
| `ble` | `auth-failed` | `code` (the stack's raw status), `name` (`pin`, `auth`, `key-missing`, `timeout`, `other`) |
| `ble` | `disconnect` | `code` (the stack's raw reason), `name` (`peer`, `local`, `timeout`, `auth`, `key-missing`, `pin`, `other`) |
| `provision` | `started` | `first` (the device holds no Deployment record) |
| `provision` | `completed` | `duplicate` (the record was already this one; nothing was written) |
| `provision` | `failed` | `why` (the operation's error code) |
| `config` | `write` | `key`, `ok`: one entry for each key a `config.apply` wrote. Never the value |
| `mqtt` | `connect` | `profile`, `port`, `tls`, `host` (the profile's host, or the address of a broker found on the LAN) |
| `tls` | `result` | `profile`, `ok`, `code` (the TLS library's error code when the handshake failed; `null` when it gave none or did not fail), `verify` (`verified`; `no-anchor`: encrypted, the broker not authenticated; `anchor-mismatch`: the certificate does not satisfy the anchor, one out of its dates included; `null` when the handshake failed) |
| `mqtt` | `session` | `profile`, `ok`, `code` (the MQTT connect return code: 0 accepted, 1 to 5 refused; `null` when the broker gave none), `name` when it failed (`dns`, `tcp`, `tls`, `pin`, `ws`, `auth`, `timeout`, `lost`), `ms` (from `connect`) |
| `mqtt` | `drop` | `profile`, `code` (the MQTT client's state when it lost the session, `null` when it did not), `name` (`dropped`; `silent`: nothing came back through it; `posture`; `link`: the network went; `left`: the device ended it) |
| `mdns` | `browse` | `found`, `cand`, `site`, `addr`, `plain` (the counts of `mqtt.status`) *(not built)* |
| `update` | `received` | `job`: an offer was accepted |
| `update` | `downloading` | `job`: the first bytes arrived, or a paused transfer goes on |
| `update` | `verified` | `job`: the image in the slot has the manifest's digest |
| `update` | `applied` | `job`: the installed image runs, said at each boot until the job is confirmed. On a board that only stages the image: it is staged |
| `update` | `failed` | `job`, `why` (the error in the job's result; `reverted` when the deadline or a cancel put the previous image back) |
| `msg` | `tx` | A message packet went on the air: `id`, `path`, `hops`, `fwd` when this node sent it on for others |
| `msg` | `rx` | A message packet was heard and either opened here or is sent on (`fwd`): `id`, `path`, `hops`, `rssi` (`null` when the packet waited before it was handled), `snr` |
| `msg` | `ack` | `id`, `dir`: `out`, this node answers the message `id` with an acknowledgement; `in`, the acknowledgement of a message it sent arrived, `ms` after it was composed |
| `msg` | `drop` | `id`, `path`, `hops`, `why`. Heard and neither opened nor sent on, with its `rssi`: `duplicate` (heard before), `not-next-hop` (a direct packet whose turn is another node's), `filtered` (no key here opens it and this node does not send it on), `no-route` (its path is full), `other`. Not sent: `airtime` (longer than the duty limit allows), `radio` (the radio refused it or did not finish). `queue-full`: there was no free packet to hold one heard or being composed, so `id` is `null`, `path` and `hops` are absent, and it may not have been a message |
| `msg` | `hold` | A packet waits because the transmitter has no airtime left under the duty limit: `id`, `path`, `hops`, `type` when it is not a message, `ms` the wait. It is told once per packet: when this node queues one of its own while the transmitter waits, or at its turn when it is sent on for others (`fwd`) or when it was queued before the wait began. A packet of its own queued before the wait began, whose turn comes when there is room again, leaves no `hold`. The packet may wait longer than `ms` when others go first |

On the stream, each entry's object also carries `dropped`, and `history` when it was written before the subscription; `cut` marks an entry a member was left out of. More events are added as their subsystems need them. An event that a build cannot produce never appears, and a field the platform cannot give is `null`, not absent.

- **BLE.** Codes are each stack's own: NimBLE (ESP32) adds a base that names the layer (0x200 the controller, 0x400 and 0x500 the pairing), the nRF52 SoftDevice gives the bare controller reason and `0x80` plus the pairing code. `name` reads both. The entry never holds the central's address or a PIN. The LilyGo, Heltec V3 and Heltec V4 BLE builds and the nRF52 ones report these events; an ESP32 build on the older Bluedroid stack does not.
- **A BLE link cannot flood the ring.** Anyone in range can connect and fail to pair. At most 12 BLE events are written at once and one more every 5 s; the next one written says in `skipped` how many were left out.
- **Messages.** `id` is the first 4 bytes of the packet hash: the same on every node the packet reaches, and the start of the `hash` that `message.send` answers and of the observations stream's fingerprint. `path` is `direct`, `flood` or `channel` (which always floods). `hops` counts, for a flood, the nodes that sent it on so far, this one included on a `tx` with `fwd`; for a direct packet, the hops still in its path. Only text messages and group messages leave entries: adverts, requests, and acknowledgements passing through do not. The exception is a packet of another type that this node itself sends, a login for example, and that had to wait for airtime: its `hold` and then its `tx` or `drop` carry `type`, the payload type of the packet header (0 request, 1 response, 3 acknowledgement, 4 advert, 7 login or other anonymous request, 8 returned path). A node keeps quiet just after boot, so its first advert often leaves a `hold`. Only a Companion writes `ack`; the acknowledgements of the other roles leave no entry. An entry never holds the text, a contact or channel name, a key, a node or channel hash, or the acknowledgement code.
- **Radio traffic cannot flood the ring.** For what this node sends, holds back, builds, opens or gets acknowledged, at most 12 entries are written at once and one more every 5 s. For everything else, at most 8 at once and one more every 30 s, of which drops and holds may use half, so the repeats a Repeater hears do not hide its forwards. The next entry of the same kind says in `skipped` how many were left out.
- **Provisioning.** A request over the cable or signed by a member is an attempt. One that nobody vouches for is refused before it is read and leaves no entry.
- **An update across its reboot.** `received`, `downloading` and `verified` are in the boot before (`"boot":"previous"`), as long as the new image keeps its ring in the same RAM; `applied` or `failed` is in the boot that follows. A job that a caller cancelled before it was applied, or that a newer offer replaced, ends without an entry.

## 6. Tests

The firmware is built against this page when the simulator tests show each of the following on the console:
- an unsigned `sub.start` of `debug` is refused on an enrolled device;
- a signed one receives the history, then a forced Wi-Fi join failure with its raw `code`;
- `debug.list` returns the boot before after a soft reset (held by the native test of the ring: a simulated node restarts as a new process, so no RAM outlives its reset there);
- a BLE pairing, a wrong PIN, a provisioning, a configuration write, a broker session and an update job each leave their entries, in order;
- a direct message leaves `tx` and its `ack` on the sender, `rx` and `ack` on the receiver; a channel message leaves its forward on a Repeater; one that no key opens is a drop that says why;
- no event or answer carries any of the secrets of section 2, the boot-before entries included;
- a signed request over a link that may not carry the class (the open TCP port, a default-PIN BLE link, LoRa) is refused.
