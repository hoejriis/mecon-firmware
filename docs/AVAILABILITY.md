# Availability

The other pages describe the finished product. This page says what you can get today and how far each capability has been checked. [Hardware evidence](HARDWARE_VERIFIED.md) says what has run on which board, and the [conformance matrix](CONFORMANCE_MATRIX.md) lays it out per board and role.

**As of 8 December 2026.** The latest release is [v0.4.0](https://github.com/hoejriis/mecon-firmware/releases/tag/v0.4.0). The [releases page](https://github.com/hoejriis/mecon-firmware/releases) is the current source: if it shows a newer tag, the table below has not been reviewed against it. Each release's notes say what it contains and what was and was not run.

## What you can get

- **Source, under MIT.** You can build it yourself ([install and set up a device](GETTING_STARTED.md)).
- **Signed pre-releases.** Every release from v0.2.0 to v0.4.0 is a pre-release. No supported release exists, and no date is announced for one. Source-only pre-releases (v0.1.0 to v0.1.3) came before them.
- **Images for 14 board variants** in each release since v0.3.0: every build of the Heltec V3, Heltec V4, Wio Tracker L1 and SenseCAP T1000-E that carries the managed-device interface. A device on v0.3.0 or later takes the next release by a signed update ([updating](UPDATING_AND_RECOVERY.md)). A device on an earlier build is flashed once over a cable. Since v0.3.22, each of the 8 nRF52 variants also has a `.uf2` recovery file beside its signed package (v0.4.0 has 49 files in all: each variant's image or package and manifest, a deflate transfer and manifest for each Heltec variant, the `.uf2` files and the index `update-set.json`), for a board stuck in its bootloader after an interrupted update ([recovery](VERSIONING_AND_RELEASES.md#recovering-an-nrf52-board-from-the-bootloaders-uf2-drive)). It is not a signed update.
- **Heltec V3 and V4 `_usb`, `_ble` and `_wifi` Companions** were signed only in v0.2.0 and v0.2.1. They are upstream builds without the managed-device interface and cannot take a signed update. Use the standalone build.

## Where each capability stands

"Released" means the capability is in a release, with the first tag that has it. "Hardware-verified" names the board and path of a recorded check. A capability with no hardware row is not claimed on hardware. Boards other than these four (Heltec V3, Heltec V4, Wio Tracker L1, SenseCAP T1000-E) get compile and simulator checks only.

| Capability | Released | Hardware-verified | Not yet confirmed |
|---|---|---|---|
| Human-readable `ping` on the management channel | Companion and Repeater from v0.3.9, Room server from v0.3.10 | None recorded. Unit and simulator tests pass | A stock app asking and reading the reply on a real device |
| Device interface over LoRa, point to point and on the management channel | From v0.2.0, with limits | Repeater and Room server on a Heltec V4 and on the Wio Tracker L1 and SenseCAP T1000-E, with a Companion as the manager's radio. SenseCAP T1000-E Companion as the target, one hop, both paths | A Heltec or Wio Companion as the target, a flood across a hop, a retry that completes. A Repeater as the manager's radio (from v0.4.12, point to point): simulator tests only. Frames are lost on the air more often on flooded paths |
| Telemetry: compact reports, standing instructions, observations and counters | Reports and standing instructions from v0.2.0. Observations and counters grew in v0.3.9 and v0.3.10 | Compact report and standing instruction over LoRa on a Heltec V4 Repeater and a Wio Tracker L1 Companion. Paged inventory over USB on a Heltec V3 and a SenseCAP T1000-E. Signed log stream over MQTT on a Heltec V3. `status.get` battery and LoRa counters on a Heltec V4 and a SenseCAP T1000-E | The screen stream over Bluetooth or a broker. The observation fields added in v0.3.9 and v0.3.10 have no hardware row |
| Delegated receive identities (Companion only) | From v0.3.10 | None recorded | Receiving and acknowledging for a delegated identity on a board, and how a stock app shows it |
| Signed updates over the cable, Bluetooth, a broker or HTTPS | From v0.2.0 | Companion: USB on a Heltec V3 and V4, bootloader update over USB on a Wio Tracker L1 and SenseCAP T1000-E (nRF52 boards update this way only), Bluetooth on a Heltec V3 and V4, broker push on a Heltec V3, HTTPS download on a Heltec V4. Console on a Heltec V4 Repeater and Room server | Server-role updates by broker or HTTPS on boards other than those named |
| Signed updates over LoRa | The target and gateway side, in v0.3.21: ESP32 dual-slot builds only, point to point only. A reference manager is in `tools/` | None recorded. Fixtures and simulator tests pass | A whole image sent between two boards over the radio |
| Console request line of 4,096 bytes | From v0.3.21. A console `hello` reports `limits.line_bytes`; a console with none reads 1,600 | Heltec V4 Repeater: a 1,951-byte signed re-enrolment accepted, `limits.line_bytes` 4096 | An nRF52 console run |
| Reports kept while unreachable (`keep`, `report.list`, `report.ack`) | From v0.3.21. A flash ring of 64; `every_s` at least 900 | A Heltec V4 Repeater, on a main build: a kept report listed across reboots with a verified signature, then acknowledged and released | The nRF52 batching path on a board |
| Companion notifications only for direct messages and favourite channels | From v0.3.21. A Companion stays quiet for channel traffic until a channel is marked favourite | `channel.list` carries `favourite` on a Heltec V3 standalone Companion | The buzzer and screen acting on a real device |
| CA anchor in pieces (`ca_begin`, `ca_add`, `ca_end`) | From v0.3.22 | None recorded. Simulator tests pass against a broker | A verified session after a CA installed in pieces over a real broker |
| nRF52 hardware watchdog (120 s) | From v0.3.20 | SenseCAP T1000-E Repeater | A Wio Tracker L1 or a RAK4631 |
| Recovery of an nRF52 board from its bootloader's UF2 drive | `.uf2` per variant from v0.3.22 | A Wio Tracker L1 USB Companion, four times, with a UF2 made by hand from the v0.3.20 and v0.3.21 packages. A release `.uf2` itself has not been copied to a board | Why a serial DFU after a cut past the erase activates nothing is not explained |
| Sleep (battery guard) | Setting, CLI and dry run from v0.3.16. Opt-in and off by default. From v0.4.0 an armed guard on the Heltec V3 and V4 sleeps at a confirmed critical level and wakes on a timer. From v0.4.1, on the Wio Tracker L1 and the T1000-E it enters SYSTEMOFF, woken by USB power, the button or reset, and on the Wio also by the battery comparator; the T1000-E recovers only when charged | Heltec V3 and V4: display and LED dark in sleep, a wake by the PRG button, a timer wake below the recovery voltage | Current, wake time and rail state in sleep are not measured. The busy gate has run in the simulator only. On the nRF52 boards nothing has run on hardware yet: no SYSTEMOFF entry, wake or current |
| One signed console line (`cli.run`) | From v0.4.0, in every build with the device interface, not over LoRa | Heltec V3 over USB: 30 of 30 checks | Any other board, and Bluetooth, a broker and the Repeater and Room server consoles, on a board |
| nRF52 recovery from a damaged file system (boot guard, `fs_recovery`) | From v0.4.0, nRF52 Companion, Repeater, Room server and Sensor | Wio Tracker L1: the second file system formatted after 3 boots and InternalFS after 5, by driving the assert path | A file system damaged by a real cut write. The T1000-E |
| Signed update to v0.4.0 from an earlier release | v0.4.0 is signed for the path from v0.3.0 to v0.3.27 | None: the four test boards were flashed over the cable | A signed update onto v0.4.0 on any board |
| Cross-device sends | `packet.transmit` on the Repeater from v0.3.6. `message.send` on the Companion | `packet.transmit` on a Heltec V4 Repeater, and on Wio Tracker L1 and SenseCAP T1000-E Repeaters, received on a Companion. `message.send` over USB on a Heltec V3 | A manager's coordinated send across several gateways. That is the manager's feature, not the firmware's, and no end-to-end run is recorded |

Other limits:

- `main` is v0.4.9: no change is in `main` and in no release. A change that is in `main` before the release that carries it is marked "on `main`, not yet in a release" on its page, and the mark is replaced by its release when one ships it.

- Since v0.4.0: the Wio-E5 mini (STM32WLE5) Companion has no release build for now. Built on MeshCore 1.19.0 its image is larger than the board's 224 KB app area, and which builds each board gets is still to be decided. No command was removed to make it fit.
- Since v0.4.0: the firmware is built on upstream MeshCore 1.19.0 (before, 1.18.0), with upstream's fixes and its new commands ([CLI reference](CLI_REFERENCE.md)). A Heltec V3 Companion, a Heltec V4 Repeater, a Wio Tracker L1 USB Companion and a T1000-E BLE Companion boot the release and answer `hello`; the first three kept their node keys.
- Since v0.4.0: nRF52 builds compute signatures on the 8 KB worker task instead of the loop task. No signed operation has been run on a board with it.
- Heltec V3 with a TLS broker session: since v0.3.21 the heap-floor check allows for the session's own input buffer, so `heap_low` no longer reads set only because of it. The fix has not run on a board.
- The management authority's contract is still being refined, so it can still gain detail.

## What only a manager brings

Managed use needs a manager, and this project publishes none. The device contracts are public ([contracts](contract/README.md)), so any manager can implement them independently. [MeshContinuum](https://github.com/hoejriis/MeshContinuum) publishes one, and its [capabilities page](https://github.com/hoejriis/MeshContinuum/blob/main/docs/CAPABILITIES.md) says what is available there. Standalone use needs no manager.

Backend-coordinated messaging (the gateway sequence described in the [README](../README.md#fleet-profiles)), backfill, RF health monitoring and firmware-image delivery over LoRa from the manager's side are later work, outside the product these pages describe ([what the firmware leaves to a manager](INTEGRATION.md#what-the-firmware-does-and-what-a-manager-does)). Autonomous outage forwarding is not planned.
