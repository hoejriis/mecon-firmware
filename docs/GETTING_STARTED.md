# Install and set up a device

From choosing a board to one useful result. This page is for operators. Contributor checks, such as the simulator and unit tests, are in [contributing](../CONTRIBUTING.md#build-and-test), and you do not need them to use the firmware.

> **Availability.** Releases are signed, with images attached ([releases page](https://git.deimos.dk/hoejriis/mecon-firmware/releases); [availability](AVAILABILITY.md) says what has run where). Section 3 installs from a release's own files, section 4 builds from source. Both are described only as far as they have been run: each step says where it has not. Some features on these pages have run on few boards: see [availability](AVAILABILITY.md).

## 1. Choose a board and role

[Supported hardware](SUPPORTED_HARDWARE.md#boards-and-roles) lists each board, its roles and the environment name to build. Use a spare board the first time, and keep a USB cable to hand: USB is the recovery path on every board.

Pick the role by the file name in a release, which is the board and role: for example `Heltec_v3_repeater` is a Heltec V3 Repeater. The Heltec boards have one Companion build, `companion_radio_standalone`, which carries Bluetooth, Wi-Fi, MQTT and USB. The nRF52 boards (Wio Tracker L1, SenseCAP T1000-E) have two: `companion_radio_usb` (USB) and `companion_radio_ble` (Bluetooth). In the v0.4.0 board check a T1000-E BLE Companion could not be read over USB and was read over Bluetooth, so plan to reach a BLE build over Bluetooth (the Wio Tracker L1 BLE build was not checked this way). The Room server is the upstream role and is not a managed profile ([README](../README.md#fleet-profiles)).

**Not supported, whatever the file name:** a board that is not one of the four listed in [supported hardware](SUPPORTED_HARDWARE.md#boards-and-roles); the Heltec `_usb`, `_ble` and `_wifi` Companion builds, which have no managed-device interface and cannot take a signed update; and the Wio-E5 mini Companion, which has no release build because its 1.19.0 image is larger than the board's 224 KB app area ([availability](AVAILABILITY.md)).

## 2. Keep what is on the device

Decide what you would lose before you install. What a backup can do depends on the board:

| Board | Backup | Restoring it | Installing over existing data |
|---|---|---|---|
| Heltec V3, V4 | A full flash dump with `esptool read-flash`, which reads every setting, key and record | Puts back the whole device, but also rolls back its counters. A manager that has seen a later boot rejects its signed messages until the device has booted past that point, and replay marks go back too | Writing the application alone over an earlier build of this firmware kept the identity, name, PIN and contacts, checked on both boards. PlatformIO's upload steps over a stock Companion kept the identity and name on a V3, and also the radio settings, a contact and a channel on a V4. BLE bonds do not carry over from a build on the older BLE stack: pair again |
| T1000-E, Wio Tracker L1 | No full dump: the bootloader's serial DFU cannot read flash. Save what the device will report: contacts and channels through an app, settings with `get`, and the private key if it is not enrolled | Set the saved values again. An enrolment cannot be saved: re-enrol the device | The Wio USB Companion build over stock, then stock again, kept all 27 settings checked. The identity survived too. A T1000-E Companion booted on the private firmware's data with all 350 contacts and 40 channels, and a later build over an earlier one kept them and its key |

Some things hold on every board:

- **The private key.** `get prv.key` works on the USB console in Normal, before enrolment. On a Companion, use the app's export: its command line has no such command. Keep the key safe: it is the device's identity. Hardened refuses the export.
- **A change of role is not a clean swap.** A Companion and a Repeater share a settings file, so going from one to the other and back can change the radio and other settings. Compare with `get` afterwards.
- **A stock contact file** migrates at the first boot ([contacts](CONTACTS.md)), except on the T1000-E Companion, which keeps the stock table.
- **A board that ran an earlier, unrelated firmware** may read that firmware's Deployment record as corrupt, and refuse changes until it is cleared ([recovery boundary](contract/SECURITY_AND_AUTHORITY.md#restricted-posture-recovery-boundary)).

These are results from particular runs, not a guarantee for your device. If you cannot lose it, back it up first and compare afterwards. A factory reset erases everything, the node key included.

## 3. Install from a signed release

This is the shortest path to a device, and the one this project releases. Download the files for your board and role from the [releases page](https://git.deimos.dk/hoejriis/mecon-firmware/releases). A release lists 14 variants (since v0.3.0). Each file is named `<variant>-v1.19.0-mecon.<tag>.<ending>`. A release may also list some of these files a second time as `<variant>.<ending>`, without the version: the images uploaded before signing. Use the versioned files, which the manifests name. What each ending is:

| Ending | Board | What it is | Use |
|---|---|---|---|
| `.bin` | Heltec V3, V4 | The application image | Written to the board over USB for a first flash (below), or the image of a signed update |
| `.manifest.json` | all | The signed release manifest for that image | Only for a signed update. The device checks it against the release keys built into its firmware ([release keys](RELEASE_KEYS.md)) |
| `.factory.bin`, `.factory.manifest.json` | Heltec V3, V4 | The full-flash image (bootloader, partition table, boot selector and application) and its signed manifest, of kind `factory` (the image since v0.4.19, the manifest since v0.4.20) | First flash or a flash after an erase, written at offset 0 ([below](#heltec-v3-and-v4-over-usb)). A device refuses the manifest as an update |
| `.deflate`, `.deflate.manifest.json` | Heltec V3, V4 | The compressed transfer, and its manifest, for an update over LoRa | Not for flashing. That path has not run between two boards ([availability](AVAILABILITY.md)) |
| `.zip` | Wio Tracker L1, T1000-E | The signed package for the bootloader's serial DFU | The normal install on these boards |
| `.uf2` | Wio Tracker L1, T1000-E | An unsigned copy of the same application for the bootloader's USB drive | Recovery only, [below](#recovering-a-board-left-in-its-bootloader) |
| `.stage.bin`, `.stage.manifest.json`, `.stage.deflate`, `.stage.deflate.manifest.json` | Wio Tracker L1 Repeater, Room server | The main image alone, without the apply loader, and its manifests, for an update a manager pushes into the board's stage | Not for flashing: written at 0x27000 it would leave the board without its loader. The `.zip` and `.uf2` of these two roles carry the loader and main together ([LoRa updates](contract/LORA_UPDATES.md) section 12) |
| `update-set.json` | all | The release's index of every file with its SHA-256 | Check a download against it |

### First flash, or a signed update

- **A signed update** is for a device that already runs this firmware v0.3.0 or later. A manager signs the install request, or, on a device that is in no Deployment, the cable takes it unsigned ([update and recover](UPDATING_AND_RECOVERY.md)). A manager is needed for the signed path, and this project publishes none. No board has taken a v0.4 release by a signed update: each is signed for that path from v0.3.0, but the release notes say it was not run.
- **A first flash over a cable** is for everything else: a board on stock MeshCore, on an earlier build of this firmware, or on a device that is not enrolled. A cable flash installs whatever it is given and checks no signature, so check the file against `update-set.json` first.

### Heltec V3 and V4 over USB

Write the release's `.bin` alone to the application slot, at `0x10000`, as in the source-build section below: `esptool --port <port> write-flash 0x10000 <variant>-v1.19.0-mecon.<tag>.bin`. This was run for v0.4.0 on a Heltec V3 Companion and a Heltec V4 Repeater that ran v0.3.27, and both kept their node key. What has not been run: a release `.bin` over stock MeshCore or a blank board. The `.bin` carries no bootloader, partition table or boot selector, so on a board that does not already have them, use the release's `.factory.bin` instead, or take those from a source build (section 4), and take a flash dump first. The `.factory.bin` is written at offset 0, over an erased board or to a first flash: `esptool --port <port> write-flash 0 <variant>-v1.19.0-mecon.<tag>.factory.bin`. It replaces everything on the board, the node key and settings included. Check its SHA-256 and size against `.factory.manifest.json` (signed, see [release keys](RELEASE_KEYS.md)) and `update-set.json` before writing it. Verification: for v0.4.20, the Heltec V3 Companion factory image was written to a fully erased test board, its hash matched the signed manifest, it booted in 3.8 s, and its radio was set before anything else was asked of it (a Companion sends no advert at boot; the air was not monitored). No other factory image has been written to a board.

### Wio Tracker L1 and SenseCAP T1000-E over USB

Put the board in its bootloader and send the release's `.zip` with `adafruit-nrfutil dfu serial --package <variant>-v1.19.0-mecon.<tag>.zip -p <port> -b 115200 --singlebank --touch 1200`, as in section 4. Confirm the version afterwards: `Device programmed.` is no evidence, since a serial DFU can report success and activate nothing ([recovery](VERSIONING_AND_RELEASES.md#recovering-an-nrf52-board-from-the-bootloaders-uf2-drive)). For v0.4.0 this was run on a Wio Tracker L1 USB Companion and on a T1000-E BLE Companion, the Wio from v0.3.27 and the T1000-E from a version that could not be read, and the Wio kept its node key. On the T1000-E the earlier node key could not be read, so whether it was kept is not established. A release `.zip` over stock firmware has not been walked.

### After the flash

Go to [check the device](#5-check-the-device). `hello` reports the version, and `upstream` reads `v1.19.0`. Settings and the node key are kept only as step 2 describes, so compare afterwards.

### Recovering a board left in its bootloader

An nRF52 board that an interrupted update left in its bootloader is recovered by copying the release's `.uf2` onto the bootloader's USB drive, after checking that the drive names SoftDevice S140 7.3.0. The steps and their limits are in [versioning and releases](VERSIONING_AND_RELEASES.md#recovering-an-nrf52-board-from-the-bootloaders-uf2-drive). A UF2 made by hand from earlier packages recovered a Wio Tracker L1 four times. A release `.uf2` itself has not been copied to a board. An ESP32 board has no UF2: write its `.bin` again over USB.

## 4. Build from source and install

Use this when you change the firmware, or when no release covers your board and role. Build inside the project container rather than on your computer:

```sh
docker build -t mecon-firmware-dev .
sim/run.sh bin/idf5_libs.sh Heltec_v3_companion_radio_standalone
sim/run.sh pio run -e Heltec_v3_companion_radio_standalone
```

Replace the environment name with the one for your board and role. The image lands in `.pio/build/<env>/`. The container's user is uid 1000, so the checkout must be writable by that uid. Under rootless Docker the build stops with `Path '/workspaces/mecon-firmware' is not writable`. There, run the build as `SIM_DOCKER_ARGS="--user 0 -e HOME=/home/dev" sim/run.sh pio run -e <env>`.

On a Heltec V3 or V4, run `bin/idf5_libs.sh <env>` before the first build, and again after building another board in the same PlatformIO directory. It rebuilds that board's ESP-IDF libraries (6 to 25 minutes depending on the machine, and seconds when nothing changed), and without it the build stops at once and says so. It is idempotent and prints "nothing to do" for any environment that does not need it, so running it before every build is safe. Keeping each board in its own PlatformIO directory (`PLATFORMIO_CORE_DIR=<dir>`) avoids the rebuild when you switch ([runtime platform](PLATFORM.md#building)).

Flashing happens on your computer, because the container does not see USB. Install the tools there with `pip install adafruit-nrfutil esptool pyserial`, then write the image. On the Heltec boards, the first time over stock:

```sh
sim/run.sh cat /home/dev/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin > boot_app0.bin
esptool --port <port> --baud 460800 write-flash 0x0 .pio/build/<env>/bootloader.bin 0x8000 .pio/build/<env>/partitions.bin 0xe000 boot_app0.bin 0x10000 .pio/build/<env>/firmware.bin
```

Over an earlier build of this firmware, write the application alone: `esptool --port <port> write-flash 0x10000 .pio/build/<env>/firmware.bin`. On the nRF52 boards:

```sh
adafruit-nrfutil dfu serial --package .pio/build/<env>/firmware.zip -p <port> -b 115200 --singlebank --touch 1200
```

`--touch 1200` restarts the board into its bootloader. If the tool says the board is not in DFU mode, wait a few seconds and run it again. With PlatformIO installed on your computer, `pio run -e <env> -t upload` also works. On a Heltec board that upload also writes the bootloader, the partition table and the boot selector. Those steps were run by hand with `esptool` on one V3, over stock, and kept what step 2 says, so take a dump first if the data matters.

## 5. Check the device

Reach it over USB:

- **Repeater and Room server.** Open the USB serial console and type commands.
- **Companion.** Its USB port speaks the app protocol, so use the MeshCore app over USB, or send CLI lines in app frames with `python3 tools/bench/serial_cli.py --port <port> frames "ver"`. Add `--dtr` on the nRF52 boards, which stay silent without it. For a plain text console, use the **rescue console**: long-press the user button within 8 seconds of the logo screen appearing ([CLI reference](CLI_REFERENCE.md#rescue-console)).

Before a device is enrolled, the cable can change anything below. Then check, and set what you need:

| What | Command | Check or set |
|---|---|---|
| Firmware | `ver` | The version you built, with the upstream base first. The build date beside it is fixed in the source, so it is not the day you built |
| Identity | `get public.key`. On a Companion, the app's public key, or `node_key` from `hello` (step 6) | The same key as before, if you kept the data |
| Name | `set name <name>` | |
| Radio | `get radio`, `set radio <freq>,<bw>,<sf>,<cr>` | Applied at the next reboot. Choose a frequency and bandwidth that are legal where you are |
| Duty cycle | `get dutycycle` | The band, the regulatory floor for your channel, your own limit and the airtime used. Just after a boot the airtime reads close to the limit on purpose: the hour before the boot counts as full, and room returns as time passes |
| BLE PIN (Companion) | `set pin <6 digits>` | BLE manages the device only when paired with a PIN other than 0 or 123456. Boards with a screen show a per-session PIN; boards without one need this |
| Admin password (Repeater, Room server) | `password <new>` | Remote administration stays off while the password is the default or empty |
| Posture | `get posture`, `set posture hardened` | Optional. Hardened closes more paths: see [postures](STANDALONE_POSTURES.md) |

The full command list, with who may run each command and from where, is the [CLI reference](CLI_REFERENCE.md).

Then check ordinary MeshCore operation, which needs no manager: send a message to, or get an advert from, a node on the same radio settings. On a Repeater, `discover.neighbors` and, some seconds later, `neighbors` list the nodes that answered. A Room server has neither command: `advert` sends its advert, for another node to hear. A stock app works on a Companion.

## 6. Choose how to run it, and see one result

**On its own.** Nothing more is needed. The device follows its posture rules, and you manage it over a trusted link. A first useful result is to ask it about its own state in the structured form a manager would use. On a Repeater or Room server, type this on the console, including `mecon>`, which is part of the command and not a prompt:

```text
mecon> {"v":1,"id":"r-1","op":"status.get"}
```

The answer is one `mecon> {...}` line. A Companion takes the same request as a `0x7F` app frame ([device interface](contract/DEVICE_INTERFACE.md)):

```sh
python3 tools/bench/serial_cli.py --port <port> iface '{"v":1,"id":"r-1","op":"status.get"}'
```

Add `--dtr` on the nRF52 boards. To reach the device over the network, [connect it to Wi-Fi and MQTT](CONNECTING.md) (Companion, Repeater and Room server on the Heltec boards). To see what else it reports, read [monitor a device](MONITORING.md).

**With a manager.** Managed workflows need an application that implements the [public contracts](contract/README.md). The backend is [mecon-backend](https://github.com/hoejriis/mecon-backend), whose Reader is the browser and USB/BLE bridge to it ([availability](AVAILABILITY.md#what-only-a-manager-brings)). Enrol the device once, over the USB cable, as that manager describes, then check one result from the manager:

1. `hello` reports the `device_id` and node key you recorded.
2. A read such as `status.get`, or a stream such as `health`, arrives with the device's signature.

After enrolment, a change needs a manager's signature, so the unsigned cable keeps reads and the recovery operations only, and in Hardened it needs a local unlock for most reads ([manage a device](MANAGING.md#standalone-and-enrolled)).

## Next

- [Connect to Wi-Fi and MQTT](CONNECTING.md)
- [Manage a device](MANAGING.md)
- [Monitor a device](MONITORING.md)
- [Update and recover](UPDATING_AND_RECOVERY.md)
