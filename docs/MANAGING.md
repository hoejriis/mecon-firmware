# Manage a device

This page describes the finished product. Management over LoRa and standing instructions first shipped in v0.2.0 and have run on few boards: see [availability](AVAILABILITY.md).

A device can be managed in two ways, and both are decided by the same privilege table ([command-line engine](CLI.md)):

- **CLI commands**, typed on a console or sent as a CLI line. Every setting is a CLI setting.
- **The device interface**, a versioned JSON request/result interface that a manager application uses. It reads and writes the same settings as the CLI, and adds capability discovery, jobs, telemetry and updates ([device interface](contract/DEVICE_INTERFACE.md)).

## Ways in

| Path | Roles | Trusted, on a standalone device? | Notes |
|---|---|---|---|
| USB | all | always | The recovery path. Companion: app frames. Repeater and Room server: text console |
| BLE | Companion | only when paired with a PIN other than 0 or 123456 | A default-PIN link can message, not manage |
| Wi-Fi TCP companion port | Heltec Companion | never | Messaging and reads only. Not started in Hardened |
| MQTT | Heltec boards, every role | only a TLS-verified broker session | What a broker may change depends on the posture and the profile's `manage` flag ([postures](STANDALONE_POSTURES.md)) |
| LoRa, point to point | all | by authority, not by the link | Authenticated requests from a manager. Repeaters and Room servers also keep stock remote admin login |
| LoRa, management channel | all | by authority, not by the link | Channel membership grants nothing |

Which operations each path carries differs ([what differs, and why](SUPPORTED_HARDWARE.md#what-differs-and-why)), and `hello` lists what this device offers on it.

An operation refused to a caller gets an explicit reply (for an app frame, error 7, `ERR_CODE_NOT_PERMITTED`) and an audit entry. Traffic that fails before its signature is verified over LoRa is different. On the management channel it is dropped without an answer and counted, and on a point-to-point path it gets an answer only within a small shared budget. Otherwise anyone could make the device transmit by sending it junk ([airtime](contract/LORA_MANAGEMENT.md#7-airtime)).

## Standalone and enrolled

| | Standalone (no Deployment) | Enrolled |
|---|---|---|
| Who may change settings | A trusted link, by the table above and the [posture](STANDALONE_POSTURES.md) | A manager's signature, on any path |
| The unsigned USB cable | Anything its posture allows | Reads, reboot and the recovery operations, and no configuration writes. In Hardened it needs a local unlock for reads, and lowering the posture takes a signed `posture.set`. A factory reset always stays with the cable |
| A TLS-verified broker session | Reads, and writes as the posture and profile allow | Reads only |
| A paired BLE link | Management | Messaging, reads and reboot, with no factory reset |

Being trusted describes a link on a standalone device. On an enrolled device, no link grants a change by itself.

## Using the device interface

A request names an operation and carries an id. The result repeats the id:

```json
{"v":1,"id":"r-1","op":"hello"}
{"v":1,"id":"r-2","op":"config.get","args":{"keys":["name","radio"]}}
```

`hello` lists every operation and telemetry stream this build and board support. Read it rather than assume. The interface travels as `0x7F` app frames over USB and BLE, as `mecon> ` lines on the Repeater and Room server console, and on the topics `mecon/<device_id>/req` and `resp` over MQTT. The [device interface](contract/DEVICE_INTERFACE.md) gives the framing and limits, and the [managed operations](contract/OPERATIONS.md) list what exists.

`tools/mecon_iface_hw.py` runs the published request fixtures against a board over `serial`, `ble`, `console` or `mqtt`, and is a quick way to see the interface answer. Some fixtures change settings, so use it on a spare board.

### A snapshot of a board's state

`tools/mecon_snapshot.py <port> [--json out.json]` reads everything a board will tell over the interface into one JSON document: hello, status, the settings, the Deployment record, identity (public parts), clock, update status, channels, BLE bonds, the debug ring, the audit ring and one event of each telemetry stream. `--console` reads a Repeater or Room server console instead of a Companion's USB port. It changes no setting. **This document is what is attached to an acceptance-step comment.**

Passwords, PINs, keys, Wi-Fi names, broker hosts and logins, addresses, positions, message and packet contents, the display's pixels and the contact names are written as `***`; a write-only setting reads `set` or `unset`. The node's name, its public key and device id, and the channel names are kept, so look through the document before posting it where those should not be seen.

`failed` names each read that did not answer and `unsupported` each one the build does not have; the exit code is 0 only when `failed` is empty. A stream that sends only when something happens may read `{"event": null}`. On a board that belongs to a Deployment, the reads that need a member's signature are refused and listed as failed: the tool signs nothing.

### Debugging a device over USB

A device that cannot join its Wi-Fi, reach its broker or finish an update says little on its own. The [debug contract](contract/DEBUG.md) defines what it reports to whoever holds a key to it: the `debug` event stream (the ring of this boot first, then each new entry), `debug.list` for the ring of this boot or the one before, and `diag.wifi.scan` for the networks it hears. On a device that belongs to a Deployment every one of these needs a member's signature, the cable included; a device in no Deployment answers unsigned over the cable only. The ring covers the boot, the Wi-Fi, the BLE link, provisioning, configuration writes, the broker session, update jobs and what became of each message (never its text). **None of this is in a release yet:** the stream and `debug.list` are on `main`, and `diag.wifi.scan` is not built; a build without them answers `unknown-op`, which the tool prints.

`tools/mecon_debug.py` is the host tool for it, over USB, ready for the firmware that carries them:

```
python3 tools/mecon_debug.py /dev/ttyUSB0 --key ~/.mecon/member.json              # the stream, 5 minutes
python3 tools/mecon_debug.py /dev/ttyUSB0 --key ~/.mecon/member.json --list previous
python3 tools/mecon_debug.py /dev/ttyUSB0 --key ~/.mecon/member.json --scan --fresh
python3 tools/mecon_debug.py /dev/ttyACM0 --console --key ~/.mecon/member.json   # a Repeater or Room server console
```

The key file is JSON, mode 600, owned by you: `{"seed_hex": "<64 hex>"}` and, when the member's id is not derived from its key, `"instance_id"`. The tool reads the seed to sign and never prints it; the Deployment id, the authority revision and the member's sequence mark come from the device's own `deployment.get`, so the job numbers continue above the mark. `--test-keys` signs with the public test keys, for test boards only. Each event is one line: the device's time (or its uptime), `sub/ev`, `code`, the event's fields, then `[history]`, `[dropped n]` and `[cut]`. A refusal is printed with the device's reason (`enrolled-unsigned` for a missing signature, `bad_channel_nonce` for a stale link) and the exit code is 2.

Opening the port must not reset the board, or the entries of the boot before are lost: the tool opens it the way the bench tools do (`tools/serial_lines.py`), and on a board whose lines it would set before the open it says so first.

### Settings and actions from the stock CLI

The settings and actions that stock MeshCore offers only on its CLI also run through the interface, on every role:
- **Companion:** the BLE PIN (`ble.pin.set`), the time-zone offset (`tz.offset`), contact auto-add, telemetry sharing and the advert location, the radio preferences, and `contact.capacity`.
- **Repeater and Room server:** the flood limits, the board's readings and battery divider, power saving, sensor and GPS settings, and the server actions: `clock.reset`, `stats.clear`, the packet log, `radio.temp`, `neighbour.*` on a Repeater and `room.post` on a Room server.
- **Every role:** `audit.list` reads the audit log's history, and on builds with Wi-Fi, profiles can be removed and broker anchors set (`net.profile.clear`, `mqtt.profile.anchor`). From v0.3.22, `mqtt.profile.anchor` also takes a CA certificate in pieces (`ca_begin`, `ca_add`, `ca_end`), for a certificate too large for one request over MQTT.

Each runs the CLI line it stands for, as the caller, so the CLI's own permission check decides it. Some are limited to one role or path, such as `log.read` to the console and `clock.back` to the cable: see [what differs](SUPPORTED_HARDWARE.md#what-differs-and-why) and the [managed operations](contract/OPERATIONS.md#51-device-interface-operations).

## Changes that could cut you off

A change to the radio, transmit power, connectivity mode, Wi-Fi or broker settings could lose the link it was sent over. From anything except the cable, such a change must ask for confirmation:

```json
{"v":1,"id":"r-3","op":"config.apply","args":{"set":{"tx":20},"confirm":{"within_s":300}}}
```

The change takes effect as a job in `awaiting-confirm`. Send `job.confirm` with that job once you can still reach the device. If you do not confirm within the time, if you cancel, or if the device boots twice first, the old values come back.

## Managed by a manager: Deployments

On its own, a device follows its posture rules. To have a manager command it, enrol it in a **Deployment**: a management domain whose authority key signs the list of managers. Enrolment is done once, over the USB cable. After that:

- each manager signs its requests, and the device refuses a replayed request, or an unsigned one that changes state. The unsigned cable keeps reads and the recovery operations, not configuration writes;
- results and events are signed by the device;
- a broker login, a BLE pairing, a TLS session or a channel key never grants authority by itself.

An enrolled device in Normal can also hold the Deployment's **continuity package**, the material a manager needs to recover the Deployment, encrypted under a passphrase the device never sees. A manager stores it with a signed `deployment.continuity.put`, and it is read back only over the USB cable (`deployment.continuity.export`). Raising the posture to Hardened, leaving the Deployment and a factory reset destroy it.

The details, including manager rotation, revocation, local unlock and the continuity package, are in [management authority](contract/AUTHORITY.md). Leaving a Deployment is `deployment.reset` ([update and recover](UPDATING_AND_RECOVERY.md#resets)).

## A private management channel

A device can have a **management channel**: the private channel a manager reaches it on over LoRa. A Companion marks one of its own channels, which stays an ordinary channel and still carries messages. A Repeater or Room server holds a single management channel for this purpose only, with the same bind, rotate and remove steps and the same confirmation rule. On a Companion:

1. Create the channel in a free slot: `channel.put` with `slot`, `name` and a 128-bit `secret` (32 hex digits), or with the app.
2. Bind it: `mgmt.channel.bind` with that `slot`.
3. Rotate its key later with `mgmt.channel.rotate` and a new `secret`.
4. Remove the binding with `mgmt.channel.unbind`. Add `"remove": true` to delete the channel too.

From anything but the cable, each of these steps takes a `confirm` and is reverted if not confirmed, so a wrong key cannot strand the device. The public channel cannot be bound, and binding starts no traffic of its own ([management channel](contract/MANAGEMENT_CHANNEL.md)).

*(Since v0.3.9.)* An enrolled Companion or Repeater with a bound management channel answers `ping`, or `ping <device name>`, typed into any app on that channel, with one short readable status message: name, version, uptime, battery, temperature and radio counts, the same in Normal and Hardened, and never a key or a position. Replies are spread over 30 s and limited to one broadcast reply in 5 minutes per device. The Room server does not answer. A ping grants no authority ([ping](contract/MANAGEMENT_CHANNEL.md#7-ping)).

## Over LoRa

A node with no IP link can still be managed over LoRa, point to point or on its management channel. An operation keeps its meaning and authorization there, and LoRa adds no operation and no permission. It carries less than the other paths:

- **Enrolled devices only.** Only a signed request runs, so a device with no Deployment runs nothing on this path. A native remote-admin login to a Repeater or Room server is a separate path, and stays as described in the [CLI reference](CLI_REFERENCE.md).
- **No secrets.** Key material and sensitive operations never go on the air, on either path.
- **What the channel may disclose.** Every member of a management channel can read its replies. So the channel carries only status, job state and the results of changes. Anything that lists or reveals state goes point to point, under a pairwise key.
- **How a request travels.** A Companion manager sends a request along the target's known path when it has one. With none, the request goes zero-hop, which no Repeater forwards, so Repeaters cannot rebroadcast it into the reply. For a stored contact, if a zero-hop try goes unanswered for 20 s, the next request to it floods, and keeps flooding for 30 minutes before zero-hop is tried again. A target that is not a contact is always tried zero-hop.
- **What airtime allows.** The duty cycle limits every frame, so LoRa carries operations and compact telemetry, not subscriptions, full logs, screen snapshots or firmware images.

The [management over LoRa](contract/LORA_MANAGEMENT.md) contract gives the rules for each operation.

## Messages, contacts and channels through a manager

On a Companion, a manager can do what the stock app does, and the two share the device:

- **Send** one native direct or channel message with `message.send`, and follow it with `message.get`. An acknowledgement shows the recipient's node had the message. A timeout does not prove it did not.
- **Collect** received messages with `inbox.list`. This is a copy beside the native queue: neither reader takes messages from the other.
- **Hand a missed message to the stock app** with `message.deliver`. It is marked `[via manager]` and never transmitted.
- **Administer contacts and channels** with `contact.*` and `channel.*`, on the native tables.

The device keeps a few of these in RAM and a reboot loses them, so this is not delivery or history. Bounds and what each field proves are in the [messages contract](contract/OPERATIONS.md#6-messages).

## Standing instructions

A manager can ask the device for a [compact report](contract/TELEMETRY.md) over LoRa now (`report.now`), or on a schedule that the device keeps while the manager is away (`standing.put`). A standing instruction sends a report and does nothing else.

- **What a manager sets:**
  - an `id`;
  - the report's `fields`;
  - a period, `every_s`, from 900 s to 30 days;
  - a destination, either `to` (a node key) or `slot` (a channel). `location` never goes on a channel, where every member could read it.
  - Optionally, `runs`, to stop after that many tries;
  - optionally, `durable: false`, to end it at the next boot.
  A device keeps at most 4, and a put with an existing `id` replaces that instruction.
- **When reports come.** The first comes one period after the put. Each run adds a jitter of up to a tenth of the period, at most 5 minutes. After a boot, the next run comes within that jitter. A run missed while the device was off is not made up.
- **Counting runs.** `runs` counts tries, sent or not. What is left of it is kept across a boot, so a device that reboots does not get its runs back. `standing.list` shows it as `runs_left`.
- **Airtime.** A report goes through the duty window. With no room, it looks again once a minute for 5 minutes. Then it counts as `skipped`, which does not use up a run, and waits for the next period.
- **`report.now` and airtime.** With room, the report goes at once and the answer gives its `seq`. With no room, as soon after a boot, the answer is `duty_held: true` with an estimated `wait_s`, and no `seq`: the device holds the request and sends the report when room comes, within 10 minutes. Otherwise it drops it and counts it in `report_now_expired`. A wait estimated over 10 minutes is refused at once, `busy` / `duty`.
- **Counters and removal.** `standing.list` counts `runs`, `failed` and `skipped` since the last boot, and shows `report_now_held` and `report_now_expired`. `standing.remove` ends an instruction. One set by a member who leaves the authority set is removed the next time it comes due.

- **Keeping reports for later** *(since v0.3.21)*. An instruction put with `keep: true` also keeps every report it sends, as the exact signed bytes, in the device's flash: the last 64, whether or not anyone heard them. `report.list` hands them back page by page and `report.ack` releases them. A report with `location` is listed only to a caller who may read the location. See [Reports kept for later](contract/TELEMETRY.md#reports-kept-for-later).

**In v0.2.0 and v0.2.1,** a new instruction sends its first report at once, and a count set with `runs` starts again at each boot. Both are fixed from v0.3.0.

The full rules are in the [operations contract](contract/OPERATIONS.md#standing-instructions).
