# MQTT broker profiles

A build with Wi-Fi can keep one MQTT session open to a broker. This is transport and broker management only, standalone and independent of any MECON service. The controller sits on the Wi-Fi controller's link ([Wi-Fi profiles](WIFI.md)), holds up to **six broker profiles**, keeps **one session at a time**, fails over by priority and returns to a better profile without flapping. It publishes a retained status message and carries the command line over MQTT ([Command-line engine](CLI.md)). The device interface's topics are defined in the [device interface](contract/DEVICE_INTERFACE.md).

What has been checked on real boards is in [hardware evidence](HARDWARE_VERIFIED.md), and what the simulated-board suite covers is in the [test harness](SIMULATION.md). The ESP32 mDNS query has run on a Heltec V3 setup. On v0.4.18 discovery found a broker only when the responder answered by unicast. Since v0.4.21 the browse asks for unicast answers, and a standard responder (python-zeroconf, unchanged) was then found on the first browse (see known limits below). RP2040 is not supported (see [Platforms](#platforms)).

## The MQTT client library

`PubSubClient` 2.8.0 (`knolleary/PubSubClient`, MIT), pinned to that exact version in the Heltec V3 and V4 builds with Wi-Fi, and in the simulated builds with the controller.

- **Heap.** One packet buffer allocated once: 512 bytes, or 1,600 bytes in a build with the device interface (a result page of up to 1,536 bytes and its topic). A received message larger than the buffer is dropped and, on ESP32, the connect worker's 10 KiB stack, allocated when the first connect attempt starts and kept (see "The connect runs on a worker"). No queue. The connection object belongs to the platform, so the TLS context exists only while a session is open.
- **TLS and portability.** It speaks MQTT 3.1.1 through the Arduino `Client` interface, so the same code runs over `WiFiClient` and over `WiFiClientSecure` (mbedTLS) on ESP32, and compiles natively for the simulated board with three small shims (`Client.h`, `IPAddress.h`, two macros in `Arduino.h`) and a socket-and-OpenSSL `Client`. Nothing in the library knows about TLS, so the certificate check is ours and identical in the simulator and on the device.
- **Maintenance.** The last release is 2.8 (2020). The library is small, stable and very widely deployed; its protocol subset (3.1.1, QoS 0 and 1, no MQTT 5) is all this stage needs. If it ever has to be replaced, the controller touches it in three calls (`connect`, `loop`, `publish`).
- **Alternatives considered.** `esp-mqtt` (ESP-IDF) brings its own task, its own TLS stack and no native build, and does not exist on RP2040. `AsyncMqttClient` is ESP-only and depends on AsyncTCP. `arduino-mqtt` (lwmqtt) is comparable and more actively maintained, with a larger footprint and no advantage here.
- **Known limits of the library.** `connect()` blocks until CONNACK or the socket timeout (6 s here), which is why the controller runs it on a worker; there is no MQTT 5; a received message above the packet buffer is dropped (512 bytes since the command line over MQTT; 256 before).

## The connect runs on a worker

DNS, the TCP connect, the TLS handshake and the MQTT CONNECT/CONNACK wait are each bounded (about 6 s for the transport and 6 s for the CONNACK) and, run inline, held the main loop for the whole attempt: no mesh packet was processed and the console did not answer. They now run as one job on a worker the platform provides, and the main loop only starts the job, polls for it and takes its result.

- **ESP32.** One FreeRTOS task (`mqttconn`), created when the first attempt starts and reused for every later one, pinned to the core that does not run the Arduino loop, priority 1 (the loop task's). It sleeps on a task notification between jobs. **Stack: 10,240 bytes**, an estimate, not a measurement: the same sequence ran before on the loop task's 8 KiB stack, the mbedTLS handshake is its deepest part and its large buffers are on the heap, so 8 KiB plus 25 %. The task's stack high-water mark is printed after every job in builds with `MESH_DEBUG` (`mqtt worker stack: N of 10240 bytes unused at its deepest`) so the hardware run can replace the estimate. The stack is internal heap taken at the first attempt and never freed; if the task cannot be created the attempt fails (cools down like a failed connect) and the next attempt tries again.
- **Simulated board.** One thread with the same shape (created on first use, reused, one job at a time), so the asynchrony is testable ([Simulated-board test harness](SIMULATION.md)).
- **Hand-over.** The job works on a copy of the profile taken when it starts (host, port, TLS, anchor, credentials), so a profile edited meanwhile is never read by it. While it runs it owns the transport, `PubSubClient` and the name lookup; the main loop touches none of them. It publishes its result through a release store that `MqttNet::asyncIdle()` reads with acquire. A successful job leaves the transport open and `PubSubClient` connected; the main loop then subscribes and publishes the status, and from then on `PubSubClient::loop()`, every publish and the command line over MQTT stay on the main loop as before. Never two attempts at once: nothing new is started while a job is unfinished.
- **Cancellation.** A profile edit that changes credentials, a lost Wi-Fi link, `set mqtt.enabled 0` and a posture that now forbids the profile being connected all raise a flag; the job reads it between its steps (after the lookup, after the transport opens, before CONNECT), closes what it opened and stops. It is never interrupted inside a blocking call, so no client is freed under it and none is leaked, but a cancelled attempt can take up to the remaining time of the call it is in (about 6 s) to wind down, and nothing new starts until it has. A result nobody wants any more (the core has left Connecting, or the attempt was cancelled) is dropped, and a session it did open is closed with a clean DISCONNECT. A posture cancel costs the profile no cooldown.
- **What is still blocking.** `WiFi.hostByName`, the TLS handshake and CONNECT block the worker, not the loop. The mDNS browse was already asynchronous. Publishing from the main loop to a broker that has stopped reading can still block on the socket write for the library's socket timeout; that was true before and is unchanged.

## Profiles

Up to six, each with a priority (0 to 255, default 50; higher is tried first, equal priorities go to the lower profile number) and optional credentials. On a device with a Deployment record, the record's broker roles come before the priorities: a `local` profile is tried first, then `primary`, then `secondary`, then any profile with no role, and the priority orders the profiles within each of those groups ([AUTHORITY](contract/AUTHORITY.md) section 6.1). A profile has one of two kinds.

| Kind | Fields | Rule |
|---|---|---|
| **Static** | host name or IPv4 address, port (default 8883 with TLS, 1883 without; 443 and 80 over WebSocket), TLS on or off (default on), optional anchor, transport `tcp` (default) or `ws` with a path ([WebSocket](#websocket)) | The name is resolved again on **every** connect attempt, so a dynamic-DNS name keeps working when its address changes. With TLS and an anchor the broker is authenticated; with TLS and no anchor the link is encrypted but **unauthenticated** and status says `tls=unverified`; without TLS status says `tls=plain`. |
| **Discovery** (an enrolled LAN broker) | site ID, anchor | The device browses mDNS for `_secure-mqtt._tcp` and `_mqtt._tcp`. A responder qualifies **only** if its TXT record carries `site=<site ID>` **and** the TLS certificate it presents satisfies the anchor. Always TLS. **Plain MQTT is never used for a discovered broker:** a responder that advertises `_mqtt._tcp` is recorded as `last=plain` and never contacted. **Only a LAN address is a candidate** (since v0.4.1): an IPv4 private address (10/8, 172.16/12, 192.168/16). Any other address, link-local 169.254/16 and carrier-grade NAT 100.64/10 included, is recorded as `last=address` and never contacted. |

### The anchor

A profile has at most one **anchor**, of one of two kinds. `get mqtt.profile` shows `anchor=fingerprint`, `anchor=ca` or `anchor=unset`; setting one kind replaces the other.

| Kind | What the broker must present | Renewing the broker certificate |
|---|---|---|
| **Fingerprint** | the one certificate whose SHA-256 fingerprint is the anchor (the DER bytes of the certificate it presents; 64 hex digits, colons and capitals accepted). No chain is validated and no name is checked. | Every device must be reconfigured with the new fingerprint. |
| **CA certificate** | a certificate chaining to the CA certificate stored in the profile (the broker may send intermediates; the CA itself is the only trust anchor). | Nothing to do: any certificate from the same CA is accepted. |

An mDNS answer is unauthenticated; the anchor check is what makes a broker enrolled, so a rogue broker on the same LAN that copies the site ID cannot capture the device. Either kind refuses it, and a refused candidate cools down on its own (see below).

**What a CA anchor checks.**

- The chain from the presented certificate to the stored CA: signatures, validity dates, and the CA constraints.
- **The host name, for a static profile whose host is a name.** The certificate must carry that name (a DNS subject alternative name, or the common name when it has none; a leading wildcard label is honoured). A certificate for another name from the right CA is refused, so a broker with a valid certificate for a different service cannot stand in for this one.
- **Chain only, with no name check, for a static profile whose host is an IPv4 literal and for a discovery profile without a broker name.** A literal has no name to check against (the ESP32's TLS library does not match an IP subject alternative name). A discovery profile learns the address from an mDNS answer, and the instance and host names in that answer are chosen by whoever answers: checking the certificate against them would prove nothing. What the profile relies on instead is the private CA and the site ID. The consequence is real and should be planned for: **any certificate issued by that CA is accepted by a discovery profile**, so use a CA dedicated to the site's brokers, not one that also issues other certificates.
- **A discovery profile with a provisioned broker name** *(since v0.4.1)*. `set mqtt.profile <n> name <host name>` gives the profile the name its broker's certificate carries. It is provisioned, never taken from the mDNS answer. The connect sends it as the TLS server name (SNI), and with a CA anchor the certificate must carry it as a subject alternative name, as a static profile's host name must. A certificate from the same CA for another name is then refused as `last=pin`, before any MQTT packet or credential is sent, and that candidate cools down. With a fingerprint anchor the pinned certificate decides, and the name only goes out as SNI, as for a static profile. Without a name nothing changes.
- An expired or not-yet-valid certificate is refused. **A device whose clock has never been set by a real source cannot judge validity dates, so for it only the date check is skipped**; the chain, the signatures and the name are still checked. Once the clock is set the dates count.

**SNI.** The host name is sent as the TLS server name with every TLS static profile that has one, whatever the anchor (none, fingerprint or CA), so a broker that serves several names behind one address presents the right certificate. A literal address and a discovery profile send none. A fingerprint anchor still checks no name: pinning the certificate is the whole decision. A profile whose host is an address literal, and a discovered broker, have no name and send no SNI (RFC 6066 section 3 does not allow an address there).

**A refusal is reported as `last=pin`** for both kinds (the certificate does not satisfy the anchor: wrong fingerprint, wrong CA, wrong name, expired, or a stored CA that does not parse), and cools down for 5 minutes doubling to 1 hour, as a fingerprint mismatch always did.

**Limits of the stored CA.** One certificate per profile (not a bundle). At most 1,920 base64 characters, which is 1,440 DER bytes: enough for an RSA-4096 root (about 1,400 bytes; the test suite generates one) and every EC and RSA-2048 CA; a certificate larger than that is refused at `ca end`. It is kept in the heap only for profiles that have one (about 600 bytes for an EC P-256 CA, up to 1.9 KB for the largest) and a copy for the connect worker lives only while an attempt runs. A CA certificate is public material, not a secret; the listing prints its kind and not the body only to stay short.

### Setting a CA anchor over the console

A CA certificate is 600 to 1,900 characters and the console line takes 79, so it is sent in pieces and installed whole. `tools/mqtt_ca_commands.py <profile> <ca.pem>` prints the commands from a PEM file (the certificate itself, not the key; `openssl x509 -in ca.pem` extracts it from a bundle): a `ca begin`, one `ca add <48 base64 characters>` per piece (about 15 to 40), and a `ca end`. Paste or send them line by line.

- `ca begin` allocates a staging buffer (1.9 KB, heap) for that profile; `ca add` appends to it. Nothing is saved, and the profile's current anchor is untouched, until `ca end`.
- `ca end` decodes the text and installs it only if it is one complete DER certificate (a SEQUENCE whose declared length is exactly what arrived), so a damaged or truncated paste is refused with `ERR: ca is not one complete base64 DER certificate; the profile is unchanged`. It then saves the prefs and replaces any fingerprint anchor. That check proves the shape; it does not prove the certificate is the right one or parses as X.509, which the connect finds out (and reports as `pin`).
- A pasted `-----BEGIN CERTIFICATE-----` line is skipped, so the lines of a PEM file can be sent as they are. `ca begin` starts again; `ca clear` and `anchor clear` remove a CA; `set mqtt.profile <n> clear` removes the profile and its CA and drops its staging buffer. A second profile may stage only after the first finishes: there is one staging buffer.

- Two optional forms serve the device interface below. `ca begin <DER bytes> <64 hex SHA-256>` also records the certificate's size and hash, and `ca end` then refuses a certificate that has another. `ca add @<offset> <base64>` is refused with nothing appended unless `<offset>` is the number of characters staged so far. A staging buffer that has had no `ca begin` or `ca add` for 10 minutes is freed, so a forgotten begin does not hold 1.9 KB.

### Setting an anchor over the device interface

A manager sets the anchor in one request with `mqtt.profile.anchor`: a fingerprint, a whole CA certificate as base64 DER (checked whole, as `ca end` checks it), or `clear`. `net.profile.clear` removes a profile. Any caller but the cable is refused (`in-use`) for the profile its own session runs on ([managed operations](contract/OPERATIONS.md#51-device-interface-operations)).

**A CA in pieces.** A whole CA, signed and enveloped, can pass the 1,551 bytes a request over a broker may have, and the console's `ca begin`, `ca add` and `ca end` have no signed path of their own. So the same operation takes the CA in several requests, which run those console lines as the caller (the same staging buffer, the same whole-certificate check, the same class and callers):

1. `{"profile":n, "ca_begin":{"size":<DER bytes>, "sha256":"<64 hex of the DER>"}}` opens the staging buffer for that profile and states what the certificate must be. A new begin restarts it; nothing changes yet.
2. `{"profile":n, "ca_add":{"offset":<characters staged so far>, "data":"<base64 piece>"}}`, in order. An `offset` that is not the staged length is refused, and nothing is appended, so a lost or repeated request is found and resent rather than corrupting the text. The answer carries `staged`, the characters held.
3. `{"profile":n, "ca_end":true}` decodes the text and installs it only if it is one complete DER certificate (as `ca end` checks it) with the size and SHA-256 from the begin. Otherwise it is refused and the profile keeps its anchor. The buffer is freed either way.

**Refusals, and resuming.** Each refusal is `invalid` with an error that says what to do next:
- `not-staged`: there is no stage for this profile. It was never begun, it was ended, it timed out, the device rebooted, or another profile's begin replaced it. Start again with `ca_begin`. Staged pieces never survive a reboot.
- `offset`: the `offset` is not the staged length. Nothing was appended, and the stage is kept. Every accepted begin or add answers `staged`, so the manager knows the length after its last confirmed piece. A refusal can only follow a piece whose answer was lost. If resending that piece is refused `offset`, it had landed: continue at its offset plus its length. If the next one is refused too, start again.
- `ca-mismatch`: at `ca_end`, the certificate is not the size and SHA-256 given at the begin. The profile is unchanged and the stage is freed.
- `bad-ca`: a piece that is not base64, or would pass 1,920 characters. Nothing is appended.

**Piece size.** Send pieces of **768 base64 characters**. A signed `ca_add` of that size, with a 31-character request id and a 10-digit job number, is about 1,340 bytes in its envelope, inside the 1,551 bytes of a request over a broker; the operation itself accepts up to 1,024 characters, which only the larger limits of a cable carry. The longest CA (1,920 characters) is three pieces, and the console's 48-character lines are not needed. The same limits apply as for a whole `ca`: at most 1,920 characters in all.

### Never zero, and reading the anchor

_(Since v0.4.2.)_ A site's trust set is its discovery profiles, each with one anchor. A rotation adds a second anchored profile for the site, checks that the device holds it, and then removes the old one.

**Never zero.** A caller other than the cable may not leave a site with no anchored discovery profile. These changes are refused when they would take away a site's last one:
- `set mqtt.profile <n> clear`;
- `anchor clear`, and `ca clear` of a CA anchor;
- `type static`;
- `site <another>`.

The CLI answers `ERR: profile <n> is the last anchored discovery profile of site <id>; add another first`. Over the device interface, `net.profile.clear` and `mqtt.profile.anchor` refuse with `refused` / `last-anchor`, and a `config.apply` of such a key reports the key `failed`. Re-anchoring the profile (a new fingerprint or CA) is not a removal, so it is allowed.

Only configured discovery profiles count, which is to say those with a site and an anchor. A profile serving no site yet, a static profile and other sites do not count. The rule applies to the change, one line at a time, so a `config.apply` that swaps two profiles' sites is refused at the first line that would empty a site.

The cable may make any of these changes. That is the local recovery path, as for `in-use`.

**Reading the anchor.** `get mqtt.profile <n> anchor` answers with:
- `fingerprint <64 hex>`;
- `ca <64 hex>`: the SHA-256 of the CA's DER, the hash `ca_begin` states;
- `unset`;
- `ca unreadable` for a stored CA that does not decode.

The answer to `mqtt.profile.anchor` carries the same hash as `sha256` whenever an anchor is held. So a manager can confirm that every device holds the new anchor before it removes the old one.

**Rules that do not change.** The buffer is the one `ca begin` uses (1.9 KB of heap, allocated only while staging, and one certificate for one profile at a time); it is freed by `ca end`, by a new begin, after 10 minutes without a begin or an add, and at reboot. `in-use` applies to every step: only the cable may stage or end a CA for the profile its own session runs on. The staging is not saved to the prefs: only `ca end` changes the profile.

### WebSocket

A static profile with `transport ws` speaks MQTT 3.1.1 over WebSocket (RFC 6455, subprotocol `mqtt`), for a broker served only that way, typically behind a reverse proxy on port 443. With TLS on it is WSS. Nothing about authentication changes:
- **The order.** The TCP connection, the TLS handshake and the anchor check (fingerprint or CA, with the host-name check and SNI as above) run first. The upgrade request goes out only after the anchor has passed, inside that connection, so a broker that fails the anchor never sees it. `tls=verified` still means the anchor passed; the WebSocket layer adds no trust of its own. A `ws` profile without TLS is plain, shown as `tls=plain` and refused in Hardened, like plain TCP.
- **The upgrade.** `GET <path> HTTP/1.1` with `Host` (the profile's host as written, with `:<port>` when it is not 80, or 443 with TLS), a random `Sec-WebSocket-Key`, version 13 and `Sec-WebSocket-Protocol: mqtt`. The answer must be `101` with `Upgrade: websocket`, a `Connection` that carries `upgrade`, the `Sec-WebSocket-Accept` the key calls for, `Sec-WebSocket-Protocol: mqtt`, and no extension. Anything else (another status, a wrong accept, no subprotocol, an answer over 512 bytes or slower than the open timeout) ends the attempt as `last=ws`.
- **Frames.** Each write is one masked binary frame. From the server, binary frames, fragmented or not, carry the MQTT bytes; a ping is answered with a pong carrying its payload; a close is answered and ends the session. A text frame, a masked frame, a reserved bit or opcode, a fragmented or oversized control frame, or a continuation out of order is a protocol error: the device sends a close (1002) and the session ends.
- **Path.** `/mqtt` unless set; at most 63 characters, starting with `/`, of the characters a URL path allows (no query or fragment). `get mqtt.profile <n> path` reads it; the listing shows only `transport=ws`, because a 63-character host and path together would outgrow the 150-byte reply.
- **Not supported:** discovery profiles over WebSocket (a discovered broker is always MQTT over TLS), extensions such as compression, and HTTP authentication on the upgrade (MQTT's own user and password are sent as usual, inside the session).

## Selection, failover and return

Timings are `MqttTiming` defaults in `MqttCore.h`.

- The device uses the highest-priority profile that is available. A static profile is available unless it is cooling down. A discovery profile is available while a responder with its site ID is visible and not cooling down.
- It **falls back** on a failed connect (DNS, TCP, TLS, certificate not matching the anchor, credentials refused, timeout), on a session that drops, on a session that has gone silent ([probe](#silent-upstream-probe), [beacon](#backend-beacon)), and when the posture forbids the profile in use.
- **A responder that disappears from a browse does not end the session** (since v0.4.1; before, the session ended as `lost` and the device fell back). mDNS is lossy, and a quiet browse is no sign the broker is gone: only a real drop ends a session. The vanished responder is no longer a candidate for a new connect: after a drop, it is used again only once a browse sees it, and the hold-down applies to it from that browse.
- A failed profile **cools down**: 15 s after a failed connect, doubling per consecutive failure up to 5 min; 2 min doubling to 1 h after refused credentials; 5 min doubling to 1 h for a certificate that does not match. A session that lasted at least 30 s and then dropped is retried after 5 s; one that died younger counts as a failure. A candidate that fails the certificate check cools down **on its own**, so a rogue broker carrying the right site ID does not shut out the real one. A refused candidate (profile, address and port) that leaves the browse **keeps its cool-down** (since v0.4.1): it is remembered until its cool-down has ended and one hour after, so if it answers again it is still cooling down and its next refusal escalates. Before, it was forgotten at the first browse that missed it, so a rogue that answered only in alternate browses was retried with no escalation. The memory is bounded in number too: it shares the six candidate slots, and a remembered candidate is the first to give up its slot to a responder that answers.
- **Return to a better profile** only when the current session is at least the **hold-down (60 s)** old and the better profile is not cooling down; a discovery responder must also have been seen in every browse for the whole hold-down (one missed browse restarts the clock). That bounds the cost of a flapping better broker at one interruption per hold-down. The first connect after boot or after a lost link is immediate. An edit you make with the CLI skips the hold-down, once.
- **Discovery runs only while the device is not on the best available profile.** On the best profile there is no browse at all. Otherwise one browse starts at link-up (before any lower-priority fallback is chosen) and then every 60 s. The browse is asynchronous and never blocks the main loop: since v0.4.21, on ESP-IDF 5 it runs on a small browse task of its own (3 KiB), which asks for each service type in turn with the unicast-response bit set (a QU question, RFC 6762 section 5.4), so a responder answers the device directly; the main loop polls that task. When the browse task is still busy with an abandoned browse, or on ESP-IDF 4, the browse falls back to the component's asynchronous query, which asks as QM (multicast answers). Before this change every browse was that QM query; the mDNS responder is started once and kept initialised between browses. A browse that never reports is abandoned after 10 s. The status suffix counts what the last completed browse returned: `found` is the answers the platform handed up, of which `cand` became candidates and the rest were dropped for a site ID that matches no discovery profile (`site`), an address that is not a private LAN address (`addr`) or a plain-MQTT service (`plain`); `raw` and `noaddr` come from the platform's mDNS results before any filtering (every result returned by both queries, and those with no IPv4 address); `found=0` means no answer reached the stack, while a `found` above `cand` means answers arrived and were filtered.
- A lost Wi-Fi link ends the session without penalty to the profile; the same profile is used when the link returns.
- **A switch does not reopen what already ran.** The device interface's request-id record and the Deployment's job marks belong to the device, not the session. So after a failover or a return:
  - an unsigned request sent again with the same id, through the new broker, is answered from the record and not run again;
  - a signed request sent again is refused as `replay` below the mark, or answered from the record at the mark.

  Only a session's channel nonce and its subscriptions lapse with it. Simulated-board cases cover both paths; a reboot is another matter (the record is in RAM).

## Credentials and postures

- **Passwords are write-only** on every transport: no reply, status, log line or topic carries one, and the user name is shown only as `set` / `unset`. The only stored copy is the prefs file. The simulated-board suite scans every file of the node directory and its log for the password and the user name it set.
- **Normal** allows plain MQTT on a static profile (shown as `tls=plain`). **Hardened** refuses it twice: `set mqtt.profile <n> tls off` is refused, and a stored plain profile (set while Normal) is never used; if the posture rises while a plain session is up, the session is closed. **Hardened** also uses a static TLS profile only when it has an anchor (a fingerprint or a CA certificate): TLS without an anchor connects unverified, encrypted but not authenticated, so it is never used (since v0.4.0). Discovery profiles are unchanged in Hardened (TLS-pinned already).
- In Hardened the Wi-Fi link is kept only when MQTT has a profile Hardened permits (TLS static with an anchor, or discovery); the TCP companion server stays off either way ([Standalone security postures](STANDALONE_POSTURES.md)). Without such a profile Hardened starts no Wi-Fi, as before.

## Commands

All of them run on a trusted local transport; the TCP companion port refuses the CLI, and a remote CLI caller may run the `get` forms only. A broker may run them over MQTT only as the [Command-line engine](CLI.md) allows.

| Command | Effect |
|---|---|
| `set mqtt.profile <n> type static\|discovery` | `n` is 0 to 5 |
| `set mqtt.profile <n> host <name-or-ipv4>` | static only; 1 to 63 characters: letters, digits, `.` `-` `_` |
| `set mqtt.profile <n> port <0-65535>` | 0 means the default for the TLS setting |
| `set mqtt.profile <n> tls on\|off` | static only; `off` is refused in Hardened, and a TLS profile with no anchor is not used in Hardened |
| `set mqtt.profile <n> transport tcp\|ws` | static only: MQTT over the connection, or over WebSocket ([above](#websocket)) |
| `set mqtt.profile <n> path <path>` | the WebSocket path, `/mqtt` by default; kept when the transport is `tcp`, used only with `ws` |
| `set mqtt.profile <n> anchor <64 hex>\|clear` | the SHA-256 fingerprint of the broker certificate; replaces a CA anchor; `clear` removes either kind |
| `set mqtt.profile <n> ca begin` / `ca add <base64>` / `ca end` / `ca clear` | a CA certificate as the anchor, in pieces ([above](#setting-a-ca-anchor-over-the-console)); replaces a fingerprint |
| `set mqtt.profile <n> site <id>` | discovery only; 1 to 23 characters |
| `set mqtt.profile <n> name <host name>\|clear` | discovery only: the broker name the certificate must carry ([above](#the-anchor)); a host name of 1 to 63 characters (letters, digits, `.` and `-`), never an address; no value or `clear` removes it; read with `get mqtt.profile <n> name` *(since v0.4.1)* |
| `set mqtt.profile <n> user <name>` / `pwd <secret>` | with no value, cleared; write-only |
| `set mqtt.profile <n> priority <0-255>` | higher is tried first |
| `set mqtt.profile <n> manage on\|off` | lets this broker manage the device over MQTT even in Hardened ([Command-line engine](CLI.md)); only a local caller sets it, off by default, shown in the listing only when on |
| `set mqtt.profile <n> clear` | removes the profile and its credentials; a caller other than the cable may not remove a site's last anchored discovery profile ([never zero](#never-zero-and-reading-the-anchor)) |
| `get mqtt.profile <n>` | `<n>: static <host>:<port> tls=on\|off [transport=ws] anchor=fingerprint\|ca\|unset prio=<p> user=set\|unset pwd=set\|unset last=<reason>`, or the discovery form |
| `get mqtt.profile <n> path` | the WebSocket path, `/mqtt` when none is set |
| `get mqtt.profile <n> anchor` | `fingerprint <64 hex>`, `ca <64 hex>` (the SHA-256 of the CA's DER) or `unset` ([above](#never-zero-and-reading-the-anchor); since v0.4.2) |
| `get mqtt.profiles [from]` | every configured profile, paged with `... next:<n>` |
| `get mqtt.status` | `connected profile=<n> broker=<ip>:<port> tls=verified\|unverified\|plain up=<s>`, or the state: `idle`, `connecting`, `backoff`, `no-link`, `off`, with ` browsing` while a browse runs. Once a browse has completed, a suffix ` browse=<age_s>s found=<n> cand=<n> [full=<n>] site=<n> addr=<n> plain=<n> raw=<n> noaddr=<n>` follows: seconds since it ended, and what it returned |
| `set mqtt.enabled 0\|1`, `get mqtt.enabled` | stop or resume without losing the profiles |

`last=` is the last failure of that profile: `none`, `dns`, `tcp`, `tls` (the TCP or TLS connect failed), `pin` (the certificate does not satisfy the anchor), `ws` (the WebSocket upgrade was refused or not understood), `auth`, `timeout`, `dropped`, `lost` (the discovered candidate was gone when the attempt started), `posture` (Hardened forbids it), `plain` (a discovery profile saw only a plain responder), `address` (a discovery profile saw a responder whose address is not an IPv4 private address; since v0.4.1) or `silent` (the session stopped echoing its probe, or, since v0.4.23, stopped hearing the Backend's beacon; see below). A profile edit applies at once (a session on it is redone) with no reboot, as long as the controller is running; the controller starts at boot when Wi-Fi does.

## Status topic

On every connect, and again every 5 minutes, the device publishes a retained message (QoS 0) on `mecon/<device_id>/status`, where `device_id` is the device's 32-hex-digit id (in a build without the device interface, `mecon/<node id>/status`, with the node id the first four bytes of the public key as 8 hex digits), for example `{"online":true,"profile":1,"tls":"verified"}` with `tls` one of `verified`, `unverified`, `plain`. The broker publishes the last will `{"online":false}` on the same topic, retained, if the session ends without a DISCONNECT. A planned reboot (`device.reboot` on any transport, `device.reset`, the reboot after an update, the Wi-Fi reboot net and its back-off, the `reboot` command) ends the session with a DISCONNECT first, so no last will is published and the retained `{"online":true}` stands until the new boot connects *(Since v0.4.17.)*; a watchdog or panic reset, or a power loss, still leaves the will to the broker. The client id is `mecon-<node id>`; the session is clean. This topic is a Stage A placeholder: it is not part of the MECON contract and carries no secret.

## Silent-upstream probe

*(Since v0.4.11; the remembered arming and the silent cool-down since v0.4.14. Run on a board, v0.4.14: a broker that echoed and then went silent was left after three misses, the device came back to it only when the 5-minute cool-down ended, left it again after three misses, and stayed away for 10 minutes. A broker that does not grant the topic never arms the probe, and the session stays up.)*

A broker can keep the TCP session up and answer keepalives while it no longer delivers anything. The device would then sit on a dead session for good, since nothing drops. The probe finds that and fails over.

- **The topic.** On connect the device subscribes to its own `mecon/<device_id>/probe` (`mecon/<node id>/probe` in a build without the device interface). Every **5 minutes** (`MqttTiming.probe_period_ms`) it publishes a fresh 16-hex-digit random nonce there, QoS 0, not retained. A message on that topic counts only if it carries the nonce now outstanding.
- **Armed by the first echo, then remembered.** A session counts misses only after one of its probes has come back. A broker that does not grant the topic (a broker contract before the probe rule, or an ACL that leaves it out) never arms it, and nothing changes for that session. Once a profile's broker has echoed a probe, every later session on that profile starts armed (the miss count still starts at 0 in each session), so a broker that went silent cannot be rejoined and then hold the device for good. The memory is per profile and lives in RAM only: a profile edit or clear forgets it, and so does a reboot.
- **Three misses.** Once armed, a probe still unanswered when the next one is due is a miss; **3 in a row** (`MqttTiming.probe_misses`) end the session as `last=silent`. An echo resets the count. The device sends a DISCONNECT, the profile cools down and escalates as after a failed connect (15 s doubling to 5 min), and the next available profile is tried. No reboot. So a dead session is left about 15 to 20 minutes after the broker stopped delivering.
- **Silent cool-down.** A profile left as `silent` is not chosen again for **5 minutes** (`MqttTiming.silent_cooldown_ms`), doubling with each further silent exit up to **1 hour** (`silent_cooldown_max_ms`). It is an extra gate on top of the failed-connect cool-down; the static-profile cool-down and the return-to-better rule are unchanged. A good session on that profile resets it; a good session is one with at least one echo. An edit or clear of the profile, or a reboot, also clears it. With a single profile the device waits out the cool-down with no session.
- **Trade-off.** The device cannot tell a silent broker from an operator who withdrew the probe topic's grant from a broker that granted it before: both look like no echo. After such a withdrawal a device fails over about every 20 minutes (with 5 minutes to 1 hour on the fallback) until it is rebooted or the profile is edited. A broker that has never echoed is unaffected.
- **Not in the first period, not during an update.** No probe goes out until a session is one period old. While an update transfers an image, no probe is sent and none is counted: the probe outstanding when the transfer starts is dropped, not counted as a miss, and probing resumes one period after the transfer ends.
- Either timing at 0 turns the probe off.

## Backend beacon

*(Since v0.4.23.)* The probe's echo comes from the broker the device is connected to. A local broker whose own link to the Backend is dead still echoes, so the probe cannot see that. A message only the Backend sends can.

- **The topic.** On connect the device also subscribes to `mecon/<device_id>/beacon` (`mecon/<node id>/beacon` in a build without the device interface). The Backend, or any bridge that carries its traffic, publishes there. A bridge between a local broker and the Backend must carry the topic toward the device.
- **The payload.** A JSON object of at most 128 bytes with `"period_s"`, a whole number of seconds from 1 to 86400: how often the publisher sends it, for example `{"v":1,"period_s":300}`. Other members are ignored. Anything else is ignored too: it neither arms the watch nor counts as a beacon. The device holds the stated period to between 10 s and 1 hour.
- **Armed by the first beacon of each session.** Until a beacon comes, nothing is watched, so a Backend that sends none, or a broker that does not grant the topic, changes nothing. Unlike the probe, the arming is not remembered across sessions.
- **Five periods.** Once armed, 5 stated periods with no beacon (`MqttTiming.beacon_periods`) end the session as `last=silent`, the same failure as a silent probe, with its cool-down. With a 5-minute beacon that is 25 minutes. A beacon clears the profile's silent cool-down, as an echo does.
- **Not during an update.** While an update transfers an image, the count is held, and it starts again when the transfer ends.
- `MqttTiming.beacon_periods` at 0 turns the beacon watch off.

**What it cannot see.** The echo comes from the broker the device is connected to. A local broker that still delivers, but has lost its own link to the Backend, echoes as before, so that case is not caught here.

## Storage

The profiles are saved in the Companion prefs file under `mqtt` (`en` and, per profile `i`, the keys `k<i>` kind, `p<i>` priority, `t<i>` TLS, `o<i>` port, `h<i>` host, `s<i>` site, `a<i>` fingerprint anchor, `u<i>` user, `w<i>` password, `x<i>` WebSocket transport, `r<i>` WebSocket path, `n<i>` discovery broker name, and for a CA anchor `c<i><nn>` its base64 in pieces of 96 characters, only the pieces that exist, because one prefs token holds 127 characters), so they use the same atomic save. A prefs file without them loads with no profile. The whole prefs file is 1,021 bytes with no MQTT profile and 2,851 bytes with six profiles of the longest allowed host, site ID, anchor, user name, password and WebSocket path (measured by the unit test). **A CA anchor adds its base64 text plus about 9 bytes of key and quotes per 96 characters**: 664 bytes for an EC P-256 CA (450 DER bytes), and 2.1 KB for the largest CA the profile accepts (1,440 DER bytes); six of the largest add 12.5 KB (measured: 13,501 bytes in all). A profile without a CA adds nothing to the file, so a device that does not use the feature keeps the sizes above. RAM: 1,968 bytes for six profiles (328 bytes each on ESP32) plus about 300 bytes for the controller state and about 300 bytes for the WebSocket client, in builds that have MQTT.

## Memory

Measured when MQTT was first added, by compiling the Heltec V3 and V4 Wi-Fi builds at that change and at its base (the Wi-Fi controller). Later builds differ; each release's notes give its current flash and RAM:

| Build | RAM before | RAM with MQTT | Flash before | Flash with MQTT |
|---|---|---|---|---|
| Heltec V3 (`Heltec_v3_companion_radio_wifi`) | 174,056 B | 179,360 B (+5,304 B) | 1,117,761 B | 1,284,301 B (+166,540 B, 38.4 % of the app partition) |
| Heltec V4 (`heltec_v4_companion_radio_wifi`) | 174,020 B | 179,340 B (+5,320 B) | 1,116,089 B | 1,282,541 B (+166,452 B, 19.6 % of the app partition) |

**CA anchors and SNI, measured the same way against the base of this change:** Heltec V3 +112 B RAM and +3,220 B flash (1,302,481 to 1,305,701 B); Heltec V4 +112 B RAM and +3,236 B flash (RAM 114,020 to 114,132 B, flash 1,300,753 to 1,303,989 B). The static RAM is the connect job's host-name field and CA pointer; the CA text itself is heap, allocated only for a profile that has one (strlen + 1, 600 B to 1.9 KB), plus a copy of it for the duration of each connect attempt, plus 1.9 KB while a `ca begin` is open, plus about 1.5 KB briefly on the worker's heap for the decoded DER and the parsed CA during the chain check (the worker's stack is untouched by it). The effect on the TLS handshake's peak heap is not measured on hardware.

RAM is the static figure PlatformIO reports (data and bss): the profiles (1.5 KB), the controller and PubSubClient, and mbedTLS' static state. Flash grows by about 163 KB, almost all of it the TLS client and the mDNS component, which the Wi-Fi builds did not link before.

**TLS heap while a session is open (estimate, not measured on hardware).** This estimate was made for Arduino-ESP32 2.0.17 (ESP-IDF 4.4); the Heltec V3 and V4 now build on 3.1.3 / ESP-IDF 5.3 ([PLATFORM](PLATFORM.md)), where the measured heap rows in [HARDWARE_VERIFIED](HARDWARE_VERIFIED.md) are what counts. That core (2.0.17) is built with `CONFIG_MBEDTLS_SSL_MAX_CONTENT_LEN=16384`, `CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN` off and `CONFIG_MBEDTLS_DYNAMIC_BUFFER` off, so mbedTLS keeps a 16 KiB input and a 16 KiB output record buffer (about 33 KB) for as long as the session lives, plus roughly 10 to 15 KB of handshake state that is released after the handshake (an ECDSA P-256 server certificate; an RSA-2048 certificate costs more during the handshake). The Espressif mbedTLS documentation ("Reducing heap usage") gives the same order of magnitude, 40 to 50 KB at the peak. The controller allocates the TLS client only when a session opens and frees it when it ends, so a device on a plain profile pays nothing. The cost of reducing the record buffers (`CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN`) needs a different core build and is not done here. Whether the free heap of the Companion Wi-Fi build leaves room for this at runtime next to the Wi-Fi stack is exactly what the hardware run has to show.

**WebSocket, measured the same way against main:** RAM +864 B on the Heltec V3 and V4 Wi-Fi and standalone builds (the profiles' path and transport, the connect job's copy of them, and the WebSocket client's 128-byte receive buffer and 125-byte control-frame buffer); flash +5,308 B (V3 Wi-Fi), +5,388 B (V4 Wi-Fi), +5,888 B (V3 standalone) and +5,808 B (V4 standalone). A session over WebSocket adds no standing heap: incoming frames are unmasked through those fixed buffers, and an outgoing frame takes one short-lived block of its own size. It goes out as one write, and in pieces of up to 142 bytes only when no block can be had. Small pieces are costly: each is a TLS record and a TCP segment holding buffers until acknowledged, and they took a Heltec V3 to about 3 KB free for one reply.

## Platforms

- **ESP32 family** (Heltec V3 and V4 Wi-Fi builds): implemented in `MqttNetEsp32.cpp` over `WiFiClient` / `WiFiClientSecure` (both anchors are checked after a handshake that skips the library's own validation: a fingerprint with `WiFiClientSecure::verify`, a CA with `mbedtls_x509_crt_verify` on the peer's chain, with the host name when there is one; the connect uses `WiFiClientSecure::connect(ip, port, host, ...)` to reach the resolved address while presenting the name as SNI; the whole sequence runs on the worker task described above) and the ESP-IDF mDNS component: `mdns_query_generic` with `MDNS_QUERY_UNICAST` on the browse task, `mdns_query_async_*` for the fallback. Other ESP32 Wi-Fi builds opt in with `-D ENABLE_MQTT`, `+<helpers/mqtt/*.cpp>` and the library line.
- **RP2040: unsupported in this change.** The Companion builds for it keep working as before. The platform adapter would be a `MqttNet` over `WiFiClientSecure` (BearSSL, `setFingerprint`) and the core's LEAmDNS service query; neither is written, and the RP2040 mDNS responder cannot browse asynchronously the way this controller needs.
- Simulated boards: `sim_companion_wifi` and `sim_companion_wifi_usb`. The WebSocket tests reach a real Mosquitto through `sim/ws_front.py`, an independent WebSocket front (plain or TLS) that forwards to the broker's plain listener, because Ubuntu's Mosquitto is built without WebSocket listeners.

## Known limits

- A connect attempt (DNS, TCP, TLS handshake, CONNACK) takes up to about 12 s on the worker; the main loop is not blocked and `get mqtt.status` reads `connecting` meanwhile. Cancelling it (see above) waits for the worker to reach its next step.
- IPv4 only: the address comes from the A record, so IPv6 is out of scope for discovery. A discovery responder is identified by address and port; at most six candidates are tracked (remembered refusals included), so a LAN that advertises many responders with the right site ID can delay discovery (each failed candidate cools down alone) but cannot make the device connect to one whose certificate does not match.
- On v0.4.18 (v0.4.19 and v0.4.20 browse the same way), on a Heltec V3 on a private test access point, the device took a responder's answer only when it came **unicast** to its query port; answers sent by multicast, as Avahi and python-zeroconf send them to the device's QM queries, were never taken, so a LAN broker might not be found by discovery (a static profile reaches it). Since v0.4.21 the browse asks for unicast answers (QU), and on the same kind of setup python-zeroconf with its default behaviour answered the QU question unicast and the device connected on the first browse. Not yet run: a consumer access point or router, and Avahi as the responder; both should answer a QU question the same way (RFC 6762 section 5.4).
- A discovery responder that vanishes is noticed by a browse, which runs only while a better discovery profile exists. Either way the session ends only when it drops.
- A remembered refusal is forgotten at the first browse that misses it after its memory ends; a lost Wi-Fi link, `set mqtt.enabled 0` and a profile edit forget every candidate of the controller (or of that profile) at once.
- The simulator's brokers listen on loopback addresses (127.0.0.N), so the simulated board alone also takes 127/8 as its LAN; no hardware build does.
- No client certificates. One CA certificate per profile, not a CA store or bundle (see "The anchor"). The CA anchor's validity-date check is skipped on a device whose clock has never been set.
- Besides the retained status, the device subscribes to its own command-line request topic and answers on its response topic ([Command-line engine](CLI.md)), and, with the device interface, to `mecon/<device_id>/req`, answering on `/resp` and publishing events on `/ev/<stream>`. It subscribes to nothing else.
