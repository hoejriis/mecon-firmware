# Update and recover

## Signed firmware updates

An update through the device interface needs two signatures:

- **The release manifest**, signed by a release key. It says which board, layout and role the image is for, and the device checks it against the release keys built into its firmware.
- **The install request** (`update.offer`), signed by a manager of the device's Deployment. A device that is not in a Deployment takes it unsigned, but only over the USB cable.

No other caller may install firmware, a BLE link paired with the device's own PIN included.

From [v0.2.0](https://git.deimos.dk/hoejriis/mecon-firmware/releases/tag/v0.2.0), a release attaches its images and manifests, signed with a production key ([release keys](RELEASE_KEYS.md)). v0.1.3 and earlier carry no production keys, so the first step onto them is a flash over a cable, not an update.

### The steps

1. `update.manifest` sends the signed manifest. The device answers what its preflight would decide: the right board, layout and role, a version allowed from the running one, and not below the device's security floor. A downgrade must be signed as one.
2. `update.offer` starts the job, with the image either pushed by the manager in chunks (`update.chunk`) or downloaded by the device from a URL on boards with an IP link.
3. The device checks the image against the manifest, reboots into it, and reports the image it is running.
4. The manager sends `job.confirm` once the new image works. Being reachable is not enough to confirm.

`update.status` shows the open job, the security floor and the staged manifests at any time. The [signed updates](contract/UPDATES.md) contract gives every field, error and resource rule.

### Per board

| Board | Delivery | If the new image fails |
|---|---|---|
| Heltec V3, V4 | pushed over USB or BLE (a manager on MQTT offers it and a bridge pushes it), or downloaded by the device over IP | The image boots on trial. It is reverted unless confirmed in time, and at once after a crash, watchdog or brownout reset. From v0.3.21 an ESP32 dual-slot build can also take a signed offer over LoRa, point to point, as the target; that path has not run between two boards ([availability](AVAILABILITY.md)) |
| T1000-E, Wio Tracker L1 | a signed offer, then the bootloader's serial DFU over USB (by design decision). The Wio Tracker L1 Repeater and Room server also take a pushed or LoRa image into their stage (since v0.4.2) | With the bootloader's DFU there is no previous image to return to. On the Wio Tracker L1 Repeater and Room server, a loader applies a staged image and reverts it at its deadline or after 3 unconfirmed boots (since v0.4.3). The device reports its version. A failed image is replaced over USB. A board left in its bootloader by an update cut after data writing began is recovered from the release's `.uf2` (from v0.3.22; [steps](VERSIONING_AND_RELEASES.md#recovering-an-nrf52-board-from-the-bootloaders-uf2-drive)) |

Stock MeshCore's unsigned Wi-Fi updater (`start ota`) is refused in these builds.

**Battery guard and updates.** On a Companion or Repeater with the opt-in battery guard on, an offer is refused `battery-low` while the battery level is not `ok` (Heltec V3 and V4 since v0.4.0, Wio Tracker L1 and T1000-E since v0.4.1), because a sleep would cut the transfer or the new image's trial ([signed updates](contract/UPDATES.md)).

**Installing for the first time.** A device that has never run this firmware, or does not run v0.3.0 or later, is flashed over a cable once: [install from a signed release](GETTING_STARTED.md#3-install-from-a-signed-release). No board has yet taken a v0.4 release by a signed update.

### What signatures do not protect

No board's bootloader checks signatures, and no secure boot or flash encryption is configured. Anyone with the device and a cable can enter the bootloader and install any image, which then inherits the device's keys and records. Signed updates protect the remote and bridged paths. They do not protect a device in someone else's hands.

## Interrupted work

- **A configuration change sent remotely** (radio, transmit power, connectivity mode, Wi-Fi or broker settings, the management channel) takes effect as a job that must be confirmed. It reverts if it is not confirmed in time, if it is cancelled, or if the device boots twice first ([manage a device](MANAGING.md#changes-that-could-cut-you-off)).
- **A save cut by power loss.** Settings, identity, channels and contacts are written to a temporary copy, checked and swapped in. A cut leaves the previous complete file. A damaged identity is set aside as `<file>.damaged`, not replaced.
- **A torn security floor on an nRF52 board** *(since v0.4.1)*. A power cut while the floor page is written can leave a slot that does not check. The floor then cannot be read, `update.status` reports `security_floor` as `null`, and every install is refused. A manager of the device's Deployment recovers it with a signed `update.floor.recover`: the page is rewritten to the highest of the running image's security version and every floor slot that still checks. If none checks, the floor ends at the running image's version, which can be lower than the floor the device had, until a newer image raises it ([signed updates](contract/UPDATES.md) section 4, "Recovery"). A device that is not in a Deployment cannot recover its floor: enrol it first (provisioning does not depend on the floor), then have a manager send the signed recovery. Reflashing over the cable, by serial DFU or the bootloader's `.uf2` drive, does not clear the page, and neither does a factory reset: the page lies outside the image and every file system.
- **An update cut short.** The job fails with `interrupted`, and the running image is unchanged. On a Heltec board an image already written but not confirmed is reverted. On an nRF52 board a cut after data writing began can leave the board in its bootloader, where a serial DFU may report success and activate nothing: copy the release's `.uf2` onto the bootloader's drive.
- **Results across a disconnect.** A job's result is kept until the manager collects it with `job.get`, across a reboot too.

## Resets

Resets come in explicit, named scopes, so clearing one kind of state does not clear the others. The scopes and what each keeps are in [managed operations](contract/OPERATIONS.md#35-reset-scopes).

| Reset | How | What it does |
|---|---|---|
| Factory reset | Companion: the app's factory reset over USB, or `erase` on the rescue console. Repeater and Room server: `erase` on the console | Erases everything, a new node key and the continuity package included, and returns the device to Normal. It always works over USB in both postures. The audit log records it |
| Rebuild (Companion) | `rebuild` on the rescue console | Rewrites identity, settings, channels and the audit log from memory and rebuilds the contact store. Keeps a Deployment record |
| Leave a Deployment | `deployment.reset` | Removes the Deployment record and the continuity package. Keeps the node key, `device_id`, settings, contacts and channels. For a healthy record: signed, over USB, in Normal. For a corrupt record: the unsigned cable in Normal, or after a local unlock in Hardened |

To enter the rescue console on a Companion, long-press the user button within 8 seconds of the logo screen appearing ([CLI reference](CLI_REFERENCE.md#rescue-console)).

## Locked out

- **Over BLE or Wi-Fi.** Use USB. On a standalone device it is trusted in every posture. On an enrolled device it keeps reads, reboot and the recovery operations ([standalone and enrolled](MANAGING.md#standalone-and-enrolled)). A factory reset over USB always works, and it erases everything.
- **A Hardened Companion in Wi-Fi mode** has no app transport, by design decision. Use USB.
- **A Repeater or Room server refusing a correct password.** The client's clock once ran ahead and left a watermark in the future. A restart of the device clears it and changes no setting ([postures](STANDALONE_POSTURES.md#recovery)).
- **A Companion whose own clock ran ahead.** `clock back <epoch seconds>` over USB sets it right, and its messages carry the right time at once. Peers that hold the contact ignore its adverts for as long as the clock went back, because they refuse an advert no newer than the last they heard. Removing and adding the contact on a peer ends that sooner. A clock left ahead costs the same wait, with the wrong time throughout.
- **A device that ran an earlier, unrelated firmware** may read that firmware's Deployment record as corrupt and refuse changes until it is cleared, through the local unlock and a cable `deployment.reset` ([recovery boundary](contract/SECURITY_AND_AUTHORITY.md#restricted-posture-recovery-boundary)).
