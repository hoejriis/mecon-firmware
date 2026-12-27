# Debugging a device over its link

> **Status: version 1 (2026-12-25), partly built, on `main` and in no release yet.** Built: the ring, the `debug` stream, `debug.list`, the rules of section 1 and every event of section 5. Not built: `diag.wifi.scan`. The platform codes of the `dns`, `tls` and `mqtt` events have run in the simulator only, not on a board. Each part loses its mark when a release carries it.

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
- A new subscription starts the history again from the oldest entry of this boot, marked `history`. A transport that was already subscribed receives that replay too, marked the same way, and can tell an entry it has by its `seq`.
- Entries the device could not send are still in `debug.list` while the ring holds them.

## 5. Events (first set)

| `sub` | `ev` | Fields |
|---|---|---|
| `boot` | `reset` | `code` (the platform's reset reason), `name` |
| `wifi` | `scan` | `heard` (networks), `profiles` (the configured slots heard, each `{"profile","rssi"}`; the channels are in `diag.wifi.scan`), `ms` |
| `wifi` | `join` | `profile`, `ssid`, `blind` (no scan could say whether it is in range). The driver picks the access point, so the entry names none |
| `wifi` | `joined` | `profile`, `rssi`, `ip`, `ms` (from `join`) |
| `wifi` | `drop` | `profile` (`null` when no join was under way), `code` (the ESP-IDF disconnect reason), `name` (`not-found`, `auth`, `timeout`, `other`, or `left` for the device's own leave) |
| `wifi` | `backoff` | `ms` (until the next attempt), `why` (`none-heard`, `cooling`, `no-profile`) |
| `dns` | `result` | `host`, `ok`, `code` (the resolver's answer when the lookup failed), `ms` |
| `mqtt` | `connect` | `profile`, `host`, `port`, `tls` (an attempt starts; `host` is the profile's name or address, never a path or a query) |
| `tls` | `result` | `profile`, `ok`, `code` (the mbedTLS error code), `verify` (`verified`, `anchor-mismatch`, `expired`, `no-anchor`; `null` when the handshake failed before any check) |
| `mqtt` | `session` | `profile`, `ok`, `code` (the MQTT connect return code: 0 accepted, 1 to 5 the broker's refusal; a negative number is the client library's own state when no answer came; `null` when the attempt ended before the MQTT CONNECT), `ms` (from `connect`) |
| `mqtt` | `drop` | `profile`, `code` (the client library's state when the session was found dead), `name` (`dropped`) |
| `mdns` | `browse` | `found`, `cand`, `site`, `addr`, `plain` (the counts of `mqtt.status`) |
| `update` | `step` | `job`, `step` (`accepted`, `connected`, `verified`, `staged`; on a failure the job's error, such as `digest-mismatch`), `ok`, `code` (the HTTP status of a refused download; else `null`) |

The connect worker never writes the ring: the controller writes the `dns`, `tls` and `mqtt session` entries when it takes the attempt's result, in the order the steps ran. No entry holds a broker user name, password or client id, or a URL's path or query; a field longer than its room is left out and the entry says `cut`.

On the stream, each entry's object also carries `dropped`, and `history` when it was written before the subscription; `cut` marks an entry a member was left out of. More events are added as their subsystems need them. An event that a build cannot produce never appears, and a field the platform cannot give is `null`, not absent.

## 6. Tests

The firmware is built against this page when the simulator tests show each of the following on the console:
- an unsigned `sub.start` of `debug` is refused on an enrolled device;
- a signed one receives the history, then a forced Wi-Fi join failure with its raw `code`;
- `debug.list` returns the boot before after a soft reset (held by the native test of the ring: a simulated node restarts as a new process, so no RAM outlives its reset there);
- no event or answer carries any of the secrets of section 2, the boot-before entries included;
- a signed request over a link that may not carry the class (the open TCP port, a default-PIN BLE link, LoRa) is refused.
