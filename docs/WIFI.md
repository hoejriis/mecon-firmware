# Wi-Fi profiles

The Companion `_wifi` and `_standalone` builds join a network to serve the TCP companion port and, where the MQTT controller is built in, to carry its broker session. The Heltec V3 and V4 Repeater and Room server builds join one for the broker session alone: they have no TCP port for an app. They hold up to **ten profiles** (SSID, password, priority) and a controller that picks among them. The decision logic is platform-free (`src/helpers/wifi/WifiCore.*`, unit-tested natively); `WifiController.*` is a thin layer over the Arduino `WiFi` API that ESP32 and RP2040 share; `WifiProfiles.*` is the profile store and its CLI. Later modules (the MQTT controller, connectivity-mode switching) ask the same controller for the link instead of joining a network themselves.

Upstream also sets `ENABLE_WIFI_INTERFACE` in the Heltec V3 and V4 `_ble` Companion builds, for its own dynamic Wi-Fi (the V3 line is upstream's 590bc23a). This firmware leaves the flag as upstream has it. Those builds are not release targets, carry no MQTT controller, and nothing on this page is tested on them.

What has been checked on real boards is in [hardware evidence](HARDWARE_VERIFIED.md), and what the simulated-board suite covers is in the [test harness](SIMULATION.md).

## Selection and failover

- At start the controller scans and joins the highest-priority profile that was seen and is not cooling down. A higher number is tried first; equal priorities go to the lower profile number.
- A wrong password, a network that is not found, a join that times out (20 s) and a link that drops three times before it has lasted 30 s each put that profile into a cooldown and the next visible profile is tried. A wrong password escalates (2 min, then 4, 8, ... up to 1 h per consecutive failure) so a stale password is not retried every minute; editing the profile forgets the cooldown.
- *(Since v0.4.13.)* A failure is charged to the profile being joined only when the driver's report names that network. The driver can report a failed join again after the next profile's join has started; a report naming another network belongs to the attempt before and is ignored. Two profiles with the same SSID cannot be told apart this way, so the device's own leave (when it switches between them) is recognised by its reason instead.
- A link that is lost is rescanned before anything is chosen, so a vanished network is not retried blindly.
- *(Since v0.4.16.)* When a scan cannot run or never reports, the controller joins blind: the highest-priority profile not cooling down. Blind joins rotate: after one fails, the next goes to another configured profile, until each has had a try; then the round starts over at the top. A link or a profile edit also starts the round over. After a successful scan nothing changes.
- While on a profile that is not the best configured one, the controller rescans every 60 s. It switches up only to a profile that has been seen in every scan for the whole **hold-down time (120 s)**; one missed scan restarts the clock. On the best profile there are no scans at all.
- With nothing reachable it backs off (5 s, doubling to 5 min) and scans again.

The timings are `WifiTiming` defaults in `WifiCore.h`.

## Stack restart, reboot and reboot loops

After an access point restarts, an ESP32 can be left unable to join it again until the Wi-Fi stack starts afresh: the network is in the scan, but every join times out.

- **Stack restart** *(since v0.4.7)*. Three joins in a row that time out against a network the last scan saw turn the Wi-Fi stack off and on again. Before a restart, a scan that sees none of the configured networks ends the count, so a device away from its networks never restarts or reboots. *(Since v0.4.16.)* A blind join (the scan failed, so nothing is known about what is in range) that times out counts the same way, so a driver that can no longer even scan restarts and reboots too; only a scan that ran and saw none of the networks ends the count.
- **Reboot** *(since v0.4.7; since v0.4.10 as described here)*. If no link has come back 10 minutes after the first of those timeouts, with a restart already done, the device reboots. It writes its kept reports first. After a restart, only a link ends the count: a restarted stack that no longer sees the network is the fault itself, not a sign the device has moved. The clock is checked on every pass of the loop, not only when a join times out.
- **Reboot loops** *(since v0.4.11)*. Where the network is broken for good, every boot would end the same way. The device counts these reboots in a row. The first three come after the 10 minutes above. Each one after that waits twice as long as the one before (20 minutes, 40, 80 and so on), up to 6 hours. A link held for 30 minutes ends the run, and the count starts again. The count is kept in memory that a reset leaves alone, never in flash, so a loop does not wear the flash. A power-on starts it again at zero. While a run lasts, the boot event and `status.get` (not over LoRa) carry `reboot_loop` with the count ([TELEMETRY](contract/TELEMETRY.md)).

- **A restart on request** *(since v0.4.12)*. A manager can restart the stack, the broker session or both without a reboot, with `net.restart` ([operations](contract/OPERATIONS.md)): over a link that still works, or over LoRa, signed. It acts 2 s after its answer, so the answer leaves first.
- **On hardware.** None of these has run on a board yet: not the restart after an access point restart, not the reboot, not the back-off, not `net.restart`.

## Scanning

On ESP32 the controller runs the scan itself instead of using Arduino's `scanNetworks(true)`. The first hardware session (a Heltec V3, standalone build in Wi-Fi mode) saw Arduino's asynchronous scan never report: `scanComplete()` gave up after exactly 6 s (Arduino's per-scan timeout is 20 times the per-channel dwell, 300 ms by default), and every later scan, even a blocking one, found nothing.

- **The scan** is `esp_wifi_scan_start` (active, 40 ms minimum and 120 ms maximum dwell per channel, so a sweep of the 2.4 GHz channels takes about 1.5 s) and returns at once; the main loop is never blocked.
- **Its end** is taken from a `WIFI_EVENT_SCAN_DONE` handler the controller registers on the default event loop itself, so the scan does not depend on Arduino's own scan-done path. The results are read from Arduino's table when its handler ran, because it frees the driver's list when it reads it; if Arduino has not filled its table 300 ms after the event, the controller reads the list from the driver (strongest 48 access points).
- **Its bound** is 5 s. A scan that has not ended by then, or was refused by the driver, or ended with an error status, is **stopped in the driver** (`esp_wifi_scan_stop`), so the next scan can run, and counts as a failed scan.
- **A failed scan** says nothing about what is in range. Instead of waiting for the next backoff round, the controller joins the highest-priority profile that is not cooling down directly (equal priorities go to the lower number). This also joins a hidden network when the scan is broken. A direct join that misses cools its profile down for 15 s, so the next attempt takes the next profile. While connected, a failed upgrade scan changes nothing: the link stays and nothing is guessed.
- On RP2040 the controller keeps Arduino's asynchronous scan, with the same 5 s bound and the same failure handling.

The simulated scan hardware can wedge (a scan that never ends, and a driver that refuses another until it is stopped) and can withhold the event from Arduino's tables; the simulated-board suite covers the stop, the direct join, the next scan working and a main loop that is never held up ([Simulated-board test harness](SIMULATION.md)).

## Storage

Profiles are stored with the role's other prefs, so they use the same atomic save. Profile 0 keeps the stock keys (`ssid`, `pwd`, `enabled` in the `wifi` section), so a stock prefs file loads unchanged and the stock commands keep working. Profiles 1 to 9 are `s1`..`s9` (SSID) and `w1`..`w9` (password); every profile has a priority `p0`..`p9` (default 50). With the Wi-Fi section empty the prefs file grows by a few hundred bytes; the whole prefs file with ten profiles of the longest allowed SSID and password is about 1.5 KB. RAM: about 1 KB for the ten profiles (`MECON_WIFI_MAX_PROFILES`, default 10, never below 3).

If profile 0 has no stored SSID the compile-time `WIFI_SSID` / `WIFI_PWD` build defaults apply to it, as in stock.

## Commands

All of them run on a trusted local transport (USB console, or BLE with a non-default PIN); the TCP companion port refuses the CLI, and a remote CLI caller may run the `get` forms only. A broker may run them over MQTT only as the [Command-line engine](CLI.md) allows.

| Command | Effect |
|---|---|
| `set wifi.profile <n> ssid <name>` | `n` is 0 to 9; the SSID may contain spaces; 1 to 32 characters |
| `set wifi.profile <n> pwd <passphrase>` | up to 63 characters; with no value, the profile is an open network |
| `set wifi.profile <n> priority <0-255>` | higher is tried first |
| `set wifi.profile <n> clear` | removes the profile, priority back to the default |
| `get wifi.profile <n>` | `<n>: <ssid> prio=<p> pwd=set\|unset last=<reason>` |
| `get wifi.profiles [from]` | every configured profile, paged with `... next:<n>` |
| `get wifi.status` | `connected profile=<n> ssid=<name> rssi=<dBm> ip=<ip> up=<s>`, `backoff next=<s>s why=<why> last=<reason>[ profile=<n>] scan=<age>s\|failed\|none heard=<n>:<dBm>,...\|none` *(since v0.4.23)*, or the state: `scanning`, `connecting`, `no-profile`, `off` |
| `set wifi.ssid`, `set wifi.pwd`, `set wifi.clear`, `get wifi.ssid`, `get wifi.pwd`, `get wifi.enabled`, `get wifi.ip` | stock commands, profile 0 |

Over the device interface, `config.apply` sets the profile keys and `net.profile.clear` removes a profile ([managed operations](contract/OPERATIONS.md#51-device-interface-operations)).

`last=` is the last failure of that profile: `none`, `not-found`, `auth`, `drops`, `timeout` or `other`. A drop the radio driver reports as an authentication, association or beacon timeout (ESP-IDF reasons 2, 4, 39 and 200) is listed as `timeout`. A drop with any other reason is listed as `other(<n>)`, `<n>` being the driver's own reason code (for example `other(203)`), so the cause can be looked up; `other` alone means no code is known. The serial log prints the reason of every disconnect. A profile edit applies at once (the profile in use is rejoined) with no reboot; `set wifi.enabled` and the first profile on a device that had none still need a reboot to start Wi-Fi.

## Why a board is in backoff

*(Since v0.4.23.)* In backoff, `get wifi.status` says when the next scan comes (`next=`) and why the board is waiting (`why=`):

- `none-heard`: the last scan heard none of the configured networks (the access point is off, out of range or on a band the board cannot use);
- `cooling`: a configured network was heard, but its profile is cooling down after a failure (a wrong password escalates from 2 minutes to an hour);
- `no-profile`: no profile is configured.

`last=` is the most recent failure, with `profile=` the profile it was for, in the same terms as `get wifi.profile`. `scan=` is the age of the last scan, or `failed` when it could not run, or `none` before the first. `heard=` lists the configured profiles that scan heard, as `<slot>:<dBm>` (strongest access point each), or `none`. No network's name appears, so a network that is not configured is never shown. The connectivity block of `status.get` and the connectivity stream carry the same values as `wifi.next_try_s`, `.backoff_why`, `.last_fail_profile`, `.last_raw` and `.last_scan` ([telemetry](contract/TELEMETRY.md)).

## Passwords are write-only

No reply, log line or status carries a password; `get` shows only whether one is set. The only stored copy is in the prefs file: the controller asks the radio not to keep its own copy in flash (`WiFi.persistent(false)`). The simulated-board suite scans every file of the node directory and its log for each password it set.

## Postures

Normal serves the TCP companion port, on a build that has one, on whatever link the controller holds. Hardened never starts the TCP server. It starts Wi-Fi only when MQTT has a profile Hardened permits (TLS static with an anchor, or discovery; the anchor rule dates from v0.4.0), and then only for MQTT; with no such profile it starts no Wi-Fi at all ([Standalone security postures](STANDALONE_POSTURES.md), [MQTT broker profiles](MQTT.md)).

## Known limits

- The controller runs only in the builds named above, and only if a profile exists at boot.
- Editing a Wi-Fi profile makes the controller choose again, which can end the broker session. A request over the broker that edits one can therefore lose its answer; the job it started still runs, and its state is in `job.get`.
- A scan while connected briefly competes with traffic on the radio; it happens once a minute and only while a better profile is configured.
- The RP2040 join blocks inside the core for up to 5 s per attempt, as in stock.
- The hold-down and rescan times are fixed at build time.
