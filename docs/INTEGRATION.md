# Integrating a manager

Links to `github.com/hoejriis` repositories go to mirrors of the source and documentation (security reports are the exception: they go to GitHub private vulnerability reporting). Issues, pull requests and releases of these repositories are on the forge, git.deimos.dk.

A manager is any application that manages mecon-firmware devices through the public contracts: a backend, a desktop tool, a script. None is required, and [mecon-backend](https://github.com/hoejriis/mecon-backend) is one implementation among any others (see [how the device interface relates to the backend contracts](#how-the-device-interface-relates-to-the-backend-contracts)). The normative pages are listed in the [contract index](contract/README.md).

## Start with capabilities

Send `hello` first. It reports the interface version, `device_id` and the node key with a signature binding them, the role, the hardware and the firmware, and lists every operation (by its bare name, `channel.get`) and stream (`stream.<name>`) this device can run. Do not infer behaviour from the board name, role or firmware version. An operation that is not listed answers `unknown-op`, and a listed one can still be `refused` for the caller ([device interface](contract/DEVICE_INTERFACE.md)).

## Paths to a device

| Path | How | Notes |
|---|---|---|
| USB | `0x7F` app frames on a Companion; `mecon> ` lines on the Repeater and Room server console | The trusted local path, and the one used to enrol a device |
| BLE | the same `0x7F` frames, on a Companion | Trusted only when paired with a PIN other than the default |
| MQTT | `mecon/<device_id>/req`, `resp`, `ev/<stream>` and the retained `status` | Every role on the Heltec boards. Only a TLS-verified broker session counts |
| LoRa | point to point, or on the device's management channel | Authenticated operations and compact telemetry ([management over LoRa](contract/LORA_MANAGEMENT.md)) |

**After a restart.** A Heltec Companion answers its first `hello` over USB about 8 to 10 s after a reset, measured on a V3 with a few hundred contacts and on a V4; a device with more stored files takes longer. Before that it reads nothing, so a host that restarts a device (a connectivity mode change, an update, `reboot`) should keep asking for at least 30 s before it reports the link dead, and ask every 1 to 2 s: asking several times a second slows the boot itself (on the V3, a request every 0.3 s put the first answer at about 10 s, one every 2 s at about 8 s). Releases up to v0.4.4 took about 21 s on the V3. The measurements are in [hardware verified](HARDWARE_VERIFIED.md).

A bridge, such as a browser app relaying USB or BLE to a Backend, forwards envelopes verbatim. It adds no authority, and the device's signatures survive it.

## Enrolment and authority

A device with no Deployment follows its posture rules, under which a trusted link may change settings. A device joins one Deployment over the USB cable. From then on, a state-changing request needs a manager's signature, whatever path it takes. A TLS broker login is not a signature, and the unsigned cable keeps only reads, reboot and the recovery operations ([caller kinds](contract/AUTHORITY.md#9-caller-kinds)). The Deployment's authority key decides who the managers are. The device persists a replay watermark per manager and signs its results and events ([management authority](contract/AUTHORITY.md)).

### Enrolling over the cable, step by step

The device has no enrolment command beyond `deployment.provision`. Everything a manager sets up first is an ordinary request, sent unsigned over the USB cable while the device holds no Deployment record, so the posture rules let the cable write it.

1. **Open the link.** On a Companion, interface requests go in `0x7F` frames ([framing](contract/DEVICE_INTERFACE.md)), and the device takes them at once: no `APP_START` or `DEVICE_QUERY` is needed first. The Companion's USB reads only `<`-framed Companion frames and drops other bytes, so a plain console line is ignored there. A console line goes in the native `CMD_RUN_CLI_COMMAND` frame, or, once enrolled, signed in `cli.run`. On a Repeater or Room server the requests go on the `mecon> ` console.
2. **Read the device.** `hello` gives the identity and `device_id_sig`. The Deployment state is not in `hello`: `status.get` carries a `deployment` object once a record exists (`{"state":"corrupt"}` when it cannot be read, absent on a standalone device), and `deployment.get` is the full open read.
3. **Wi-Fi, where the board has it.** `config.apply` with `wifi.profile.<n>.ssid` and `wifi.profile.<n>.pwd` (and `.priority`), indexes from 0. A build without Wi-Fi lists no `wifi.*` key, and `config.apply` of one is `invalid`.
4. **Broker profiles.** `config.apply` with the `mqtt.profile.<n>.*` keys: `type`, `host`, `port`, `tls`, `transport`, `path`, `site`, `user`, `pwd`, `priority`. `config.schema` on the device lists the keys its build has. The cable applies these at once; any other caller needs a `confirm` ([operations](contract/OPERATIONS.md)).
5. **The broker's trust anchor.** `mqtt.profile.anchor` with `{"profile":n}` and the CA as base64 DER (`"ca"`, at most 1,920 characters), or in pieces with `ca_begin`, `ca_add` and `ca_end`, or a certificate `fingerprint`. A manager that holds the anchor as text turns it into these requests; the device takes no other form.
6. **Provision.** `deployment.provision` with its arguments as one object, `args.deployment` ([provisioning](contract/AUTHORITY.md#61-deploymentprovision)). Its `broker_roles` must name profiles that exist by now, else `bad_broker_roles`, so the profiles come first.
7. **Check the read-back.** The answer is read back from storage and signed, since the record is committed before the answer is built. The signature covers the whole result object as sent (`id`, the status, `result`, `op` and `job_id`), over the stream name `result` ([signed results](contract/AUTHORITY.md#34-signed-events-and-results)). Strip the trailing `,"usig":"<88 characters>"}`, put the `}` back, and verify against the node key the read-back names. Record its `device_id` and `node_key` together.

From then on the cable is unsigned and keeps only reads, reboot and recovery. Every later change needs a manager's signature.

## What the firmware does, and what a manager does

| Layer | What it is | Examples |
|---|---|---|
| Generic capability | The firmware does what an authorized manager asks, and reports honestly what happened | Native direct and channel send, with correlated outcomes. Collecting received messages. Contact and channel administration. Supplying a message to the local app without transmitting it. Bounded standing instructions and periodic reports. Compact telemetry |
| Manager orchestration | Policy, which stays in the application | Which gateway to send through and in what order (a user's Companion first, then Repeater Gateways that haven't been heard repeating the packet), which history to catch up on, how a Deployment is run, RF health policy, carrying favourite channels between devices |

The firmware holds no user favourites database and no routing policy. RF health monitoring is built from compact telemetry and standing instructions, not from a telemetry mechanism of its own. The firmware side of signed updates over LoRa (the target's transfer state and a gateway's `rf.bulk`) shipped in v0.3.21 and has not run between two boards, and delegated receive identities on a Companion (receiving and acknowledging for up to four of its owner's other identities) shipped in v0.3.10. A manager that drives a whole update over LoRa is later work. Autonomous outage forwarding is not planned.

[MECON journeys](MECON_JOURNEYS.md) maps connected messaging, backfill and RF health onto these operations, with the states a manager sees, the bounds it must plan for, and what the firmware and the manager each provide.

## Received messages, packet observations and coverage

Three different things are easy to confuse. The firmware provides the first two and not the third.

| | What it is | Where it comes from | What it is not |
|---|---|---|---|
| **The native message queue** | The messages a Companion accepted for itself, decrypted, which the stock app reads. `inbox.list` and `inbox.ack` collect a small RAM copy beside it ([messages](contract/OPERATIONS.md#6-messages)) | The Companion's own message handling | Not every packet the radio heard, and not kept across a reboot |
| **Packet observations** | A record of each frame the radio received, as it was heard: raw bytes, never decrypted, with RSSI, SNR and what this node did with it | The `observations` stream on every role that has the device interface ([telemetry](contract/TELEMETRY.md)); and, on a Companion, the stock app frame that pushes each received raw packet (`PUSH_CODE_LOG_RX_DATA`, 0x88: SNR, RSSI, the raw bytes) to a connected app | Not a statement that a packet was valid, for this node, or sent by a neighbour: a path is a list of relay hashes |
| **Coverage measurements** | A map of where a signal can be received, built from receptions together with the receiver's location and time | A consumer that knows where it was | The firmware measures none. Its `location` stream is the device's own GNSS fix, kept off every other stream |

**What an `observations` event carries.** The fields are in the [telemetry catalogue](contract/TELEMETRY.md#observations): the raw bytes and length, payload type, route and path length, a packet fingerprint (`fp`), the radio settings last applied, `outcome`, RSSI, SNR and `dropped`. The envelope adds `epoch` and `seq`, which order events and show gaps, and `ts`, which is `null` while the device's clock is not set. The stock raw-log push carries only SNR, RSSI and the raw bytes, with no sequence number, timestamp or drop count.

**Loss and bounds.** An observation is sent once the packet has been handled, at most 10 events a second per device, with `dropped` counting what was not sent. An event that finds its transport's queue full is dropped and shows as a gap in `seq`, and a slow or absent consumer costs events, never radio time. The events are not kept: a device stores no observation history. `observations` is not carried over LoRa, where subscriptions are not available ([management over LoRa](contract/LORA_MANAGEMENT.md)).

**Per transport.** The stream is class `read`, so the privilege table decides it for the caller's link ([telemetry access](contract/TELEMETRY.md)): the cable and a BLE link paired with the device's own PIN are trusted, a default-PIN BLE link and the TCP port get no device-interface operation, and over MQTT only a TLS-verified broker session counts, on the Heltec boards. Over LoRa it is not offered. A role or board that cannot produce it does not list `stream.observations` in `hello`. Whether the stock raw-log push is sent on a given link, and in Hardened, was not checked for this page. The fields added in v0.3.9 and v0.3.10 have no hardware row yet ([availability](AVAILABILITY.md)).

**A mobile app can relay a Companion's receptions.** An application on a phone that is connected to a Companion over BLE or USB may forward the observation events or raw-log pushes it receives, over its own Internet connection, to a manager's Backend. This takes no authority and adds no radio traffic. The stream needs only a read permission, relaying receives and sends nothing to the radio, and the device grants the relay nothing it did not already grant the connected app. Which receptions to forward, how to sign or label them, and what they are worth are the application's and the manager's policy: the firmware sends every frame it heard, not only those meant for it. The Backend owns ingestion, deduplication, the coverage computation and the choice of a gateway ([what the firmware does, and what a manager does](#what-the-firmware-does-and-what-a-manager-does)).

[mecon-app](https://github.com/hoejriis/mecon-app) is a public, experimental iOS client built on a third-party MeshCore app, with relaying receptions among its stated goals. It is an independent consumer of these contracts, not a manager this project ships, and it has no published release. What it does has not been checked against a device here.

## Messages and contacts

On a Companion, `message.send` sends one native message, and `message.get` reads what became of it. `inbox.list` collects received messages, beside the native queue the stock app reads. `message.deliver` hands the stock app a message the device missed, marked, and never transmits it. `contact.*` and `channel.*` work on the native tables. On a Repeater, `packet.transmit` puts a native packet the manager built on the air, for example a message under a Companion identity the manager is authorised to use; the Repeater adds no hop and signs nothing.

Each of these is bounded and lives in RAM where the [contract](contract/OPERATIONS.md#6-messages) says so, so plan for a reboot losing what was not collected. An outcome reports what the device knows: `acked` shows the recipient's node had the message, and `timed-out` does not prove it did not. Retries and catching up are the manager's to decide.

## Configuration

Settings are the device's CLI settings, read and written with `config.schema`, `config.get` and `config.apply`. A change that could cut the manager off (radio, transmit power, connectivity, Wi-Fi or broker settings) must ask for confirmation, and reverts unless `job.confirm` follows ([managed operations](contract/OPERATIONS.md)). Wi-Fi profiles, broker profiles and the broker roles a Deployment assigns (local, primary, secondary) are supplied this way or at provisioning. A broker's TLS anchor, a fingerprint or a CA, is set or cleared with `mqtt.profile.anchor`, and a profile is removed with `net.profile.clear`. A site's last anchored discovery profile is never removed remotely (`last-anchor`): rotate by adding the new anchor on a second profile, confirm it with the `sha256` the answer carries, then remove the old one (since v0.4.2; [MQTT.md](MQTT.md#never-zero-and-reading-the-anchor)). Broker credentials are write-only.

## Telemetry and updates

Subscribe to streams with `sub.start` and renew them before their lifetime runs out ([telemetry](contract/TELEMETRY.md)). Install firmware with a release manifest signed by a release key and an offer signed by a manager ([signed updates](contract/UPDATES.md)).

## How the device interface relates to the backend contracts

The device interface (version 1.0, [DEVICE_INTERFACE](contract/DEVICE_INTERFACE.md)) is this firmware's contract with any manager, and it is versioned here. [mecon-backend](https://github.com/hoejriis/mecon-backend) keeps its own contracts under `contracts/<name>/v1`, which describe the backend's side: what it offers its users and its other components. They do not change what a device accepts. A device is gated by the interface version and the capabilities in `hello`, and by the Deployment's authority.

Which backend component consumes the interface:

- The **core** is the component that manages devices. It issues the interface's operations to a device, through the backend's device-management and device-dispatch contracts, and ingests what a device reports.
- The **connector** bridges a locally attached device's USB serial line to the backend, through an MQTT broker or a direct WebSocket hold. In both cases it carries the interface's envelopes unchanged and does not interpret them.
- The **reader** bridges a device's USB or BLE link to the backend the same way and adds no authority; the device's signatures survive it.
- **capture** and **processing** take the received-message and observation streams the device publishes ([received messages](#received-messages-packet-observations-and-coverage)).

This firmware and the native app are external components of the backend: the firmware is not part of its repository, and the backend must not require anything of a device beyond the interface.

## Compatibility

Gate on the interface version and the capabilities in `hello`, never on firmware version numbers. The `upstream` field identifies the MeshCore base. An unknown capability never implies authority. Extension rules belong to each object: in a request envelope or a result, unknown fields are ignored and an unknown operation is refused. Signed objects are verified over their exact bytes, so an added field is either signed or rejected, and a version 1 release manifest refuses any key it does not list. Follow the page that owns the object ([contract principles](contract/README.md#principles)). 
