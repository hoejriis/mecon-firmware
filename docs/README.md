# mecon-firmware documentation

mecon-firmware is MeshCore 1.19.0 with secure management, diagnostics and signed updates added. Start with the [project README](../README.md) for what it does and how it compares with stock MeshCore. These pages describe the finished product. For what you can get today, see [availability](AVAILABILITY.md). A managed fleet usually puts each device in one of three [fleet profiles](../README.md#fleet-profiles).

## Using it, task by task

1. [Choose hardware and a role](SUPPORTED_HARDWARE.md): what each board and role can do, and its limits.
2. [Install and set up a device](GETTING_STARTED.md): keep what is on the device, install from a signed release or build from source, check it, and get one useful result.
3. [Connect to Wi-Fi and MQTT](CONNECTING.md): Wi-Fi profiles, broker profiles and TLS, and BLE or Wi-Fi mode.
4. [Manage a device](MANAGING.md): over USB, BLE, MQTT and LoRa, with a private management channel, and sending and collecting messages through a manager.
5. [Monitor a device](MONITORING.md): telemetry streams, logs and screen snapshots.
6. [Update and recover](UPDATING_AND_RECOVERY.md): signed updates, confirm-or-revert, resets and recovery.

## Reference

- [CLI reference](CLI_REFERENCE.md): every stock and mecon-firmware command, who may run it, and from where
- [Command-line engine](CLI.md): one privilege table for every way a command reaches the device
- [Security postures](STANDALONE_POSTURES.md): Normal and Hardened, the audit log, recovery
- [Wi-Fi profiles](WIFI.md), [MQTT broker profiles](MQTT.md), [connectivity mode](CONNECTIVITY_MODE.md)
- [Contact memory](CONTACTS.md)
- [Screens and buttons](UI.md)
- [Availability](AVAILABILITY.md): what you can get today, and what is not yet proven
- [Hardware evidence](HARDWARE_VERIFIED.md): what has been checked on real boards
- [Conformance matrix](CONFORMANCE_MATRIX.md): that evidence by board, role, transport and capability

## Integrating a manager

- [Contract index](contract/README.md): which document is normative for what
- [Device interface](contract/DEVICE_INTERFACE.md): the wire contract over USB, BLE and MQTT, with [schemas](contract/schema) and [fixtures](contract/fixtures)
- [Management authority](contract/AUTHORITY.md), [managed operations](contract/OPERATIONS.md), [telemetry](contract/TELEMETRY.md), [signed updates](contract/UPDATES.md), [management channel](contract/MANAGEMENT_CHANNEL.md), [management over LoRa](contract/LORA_MANAGEMENT.md)
- [Integration guide](INTEGRATION.md) and [security model](SECURITY_MODEL.md)
- [MECON journeys](MECON_JOURNEYS.md): messaging, backfill and RF health, from the device's side

## Developing

- [Contributing](../CONTRIBUTING.md)
- [Architecture](ARCHITECTURE.md) and [why mecon-firmware](WHY_MECON_FIRMWARE.md)
- [Simulated-board test harness](SIMULATION.md)
- [Runtime platform](PLATFORM.md): framework, ESP-IDF and BLE stack per target
- [Upstream delta register](UPSTREAM_DELTA.md) and [upstream and porting](UPSTREAM_AND_PORTING.md)
- [Versioning and releases](VERSIONING_AND_RELEASES.md)

## Historical notes

The migration notes for a Backend moving from an older, private protocol ([backend migration](migration/BACKEND_MIGRATION.md), [contract adjustments](migration/CONTRACT_MIGRATION_NOTES.md), [legacy contract audit](migration/LEGACY_CONTRACT_AUDIT.md)) were written in October 2026 against MeshCore 1.18.0. They are kept as dated history, not as current instructions. [Design notes](design/oled-ascii.md) describe a design that is not the shipped behaviour.

## Upstream MeshCore documents

MeshCore's own documents in this folder ([companion protocol](companion_protocol.md), [CLI commands](cli_commands.md), [packet format](packet_format.md), [FAQ](faq.md), [payloads](payloads.md), [KISS modem protocol](kiss_modem_protocol.md), [stats frames](stats_binary_frames.md), [QR codes](qr_codes.md), [radio presets](radio_presets.md), [number allocations](number_allocations.md), [Companion CLI](companion_cli.md), [terminal chat CLI](terminal_chat_cli.md) and [nRF52 power management](nrf52_power_management.md)) are kept as upstream wrote them, with the few additions listed in the [upstream delta register](UPSTREAM_DELTA.md) and the `since v0.4.0` notes in the CLI page. They describe stock MeshCore, and some of their version notes refer to older upstream releases. Where mecon-firmware changes behaviour, the pages above say so.
