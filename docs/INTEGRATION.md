# Integrating a manager

A manager is any application that manages mecon-firmware devices through the public contracts: a Backend, a desktop tool, a script. None is required, and MeshContinuum is one implementation among any others. The normative pages are listed in the [contract index](contract/README.md).

## Start with capabilities

Send `hello` first. It reports the interface version, `device_id` and the node key with a signature binding them, the role, the hardware and the firmware, and lists every operation (by its bare name, `channel.get`) and stream (`stream.<name>`) this device can run. Do not infer behaviour from the board name, role or firmware version. An operation that is not listed answers `unknown-op`, and a listed one can still be `refused` for the caller ([device interface](contract/DEVICE_INTERFACE.md)).

## Paths to a device

| Path | How | Notes |
|---|---|---|
| USB | `0x7F` app frames on a Companion; `mecon> ` lines on the Repeater and Room server console | The trusted local path, and the one used to enrol a device |
| BLE | the same `0x7F` frames, on a Companion | Trusted only when paired with a PIN other than the default |
| MQTT | `mecon/<device_id>/req`, `resp`, `ev/<stream>` and the retained `status` | Every role on the Heltec boards. Only a TLS-verified broker session counts |
| LoRa | point to point, or on the device's management channel | Authenticated operations and compact telemetry ([management over LoRa](contract/LORA_MANAGEMENT.md)) |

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

## Messages and contacts

On a Companion, `message.send` sends one native message, and `message.get` reads what became of it. `inbox.list` collects received messages, beside the native queue the stock app reads. `message.deliver` hands the stock app a message the device missed, marked, and never transmits it. `contact.*` and `channel.*` work on the native tables. On a Repeater, `packet.transmit` puts a native packet the manager built on the air, for example a message under a Companion identity the manager is authorised to use; the Repeater adds no hop and signs nothing.

Each of these is bounded and lives in RAM where the [contract](contract/OPERATIONS.md#6-messages) says so, so plan for a reboot losing what was not collected. An outcome reports what the device knows: `acked` shows the recipient's node had the message, and `timed-out` does not prove it did not. Retries and catching up are the manager's to decide.

## Configuration

Settings are the device's CLI settings, read and written with `config.schema`, `config.get` and `config.apply`. A change that could cut the manager off (radio, transmit power, connectivity, Wi-Fi or broker settings) must ask for confirmation, and reverts unless `job.confirm` follows ([managed operations](contract/OPERATIONS.md)). Wi-Fi profiles, broker profiles and the broker roles a Deployment assigns (local, primary, secondary) are supplied this way or at provisioning. A broker's TLS anchor, a fingerprint or a CA, is set or cleared with `mqtt.profile.anchor`, and a profile is removed with `net.profile.clear`. A site's last anchored discovery profile is never removed remotely (`last-anchor`): rotate by adding the new anchor on a second profile, confirm it with the `sha256` the answer carries, then remove the old one (on main, not yet in a release; [MQTT.md](MQTT.md#never-zero-and-reading-the-anchor)). Broker credentials are write-only.

## Telemetry and updates

Subscribe to streams with `sub.start` and renew them before their lifetime runs out ([telemetry](contract/TELEMETRY.md)). Install firmware with a release manifest signed by a release key and an offer signed by a manager ([signed updates](contract/UPDATES.md)).

## Compatibility

Gate on the interface version and the capabilities in `hello`, never on firmware version numbers. The `upstream` field identifies the MeshCore base. An unknown capability never implies authority. Extension rules belong to each object: in a request envelope or a result, unknown fields are ignored and an unknown operation is refused. Signed objects are verified over their exact bytes, so an added field is either signed or rejected, and a version 1 release manifest refuses any key it does not list. Follow the page that owns the object ([contract principles](contract/README.md#principles)). A Backend moving from the private reference firmware has a [migration guide](migration/BACKEND_MIGRATION.md).
