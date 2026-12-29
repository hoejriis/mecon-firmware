# CLI reference

Every command line this firmware accepts, on every role, with where it works, who may run it and how it differs from stock MeshCore 1.19.0. The privilege engine behind the "who" columns is described in [Command-line engine](CLI.md); the stock commands are described in upstream's [CLI commands](cli_commands.md).

This page is checked against the source: `sim/tests/test_cli_reference_sync.py` fails when a command registered in `src/helpers/cli/CliRegistry.h`, or a `mecon.` command or a MECON Wi-Fi, MQTT, posture, audit, connectivity or contacts command in the source, has no row below, and when a row marked MECON names a command the source no longer has. It checks names, not behaviour: the prose in the Notes column is maintained by hand.

What has been checked on real boards is in [hardware evidence](HARDWARE_VERIFIED.md), and what the simulated-board suite covers is in the [test harness](SIMULATION.md). The Sensor role runs in the simulated-board suite for boot, its CLI and `get dutycycle`; the rest of its commands are stock and not exercised.

## How a command reaches the device

| Path | Roles | Caller class | Notes |
|---|---|---|---|
| USB / UART serial console | Repeater, Room server, Sensor | **cable** | A line typed at the serial port. The Companion's serial port speaks the binary app protocol instead; its text console is the rescue console below. |
| Companion app frame `CMD_RUN_CLI_COMMAND` (66), reply `RESP_CODE_CLI_REPLY` (29) | Companion | **cable** over USB, **paired phone** over BLE (a PIN other than 0 and 123456), **untrusted** over the Wi-Fi/Ethernet TCP server and over BLE with a default PIN | The frame itself is gated as a `read`; the line inside is then classified. A line may carry a three-character prefix such as `ab\|` that is reflected in the reply. |
| Rescue console | Companion | **cable** | Entered by a long press of the user button in the first 8 seconds after the UI starts, on boards that have one. The UI starts at the end of setup, when "Loading..." gives way to the logo screen; a press made earlier is not seen. Runs the Companion CLI plus a few file commands, see the last table. |
| Remote LoRa admin | Repeater, Room server, Sensor | **remote admin** (login with the admin password), **guest** | A client logs in with the admin, read-only or guest password and sends CLI text; only an admin login reaches the CLI (the read-only and guest logins reach the role's requests, as stock). While the admin password is the stock default no admin login is accepted, on the Sensor too. `get acl`, `erase`, `stats-*`, `log` and `set freq` are console only at the handler level whatever the caller. |
| Remote LoRa CLI from a flagged contact | Companion | **flagged contact** | A contact the user flagged for remote CLI sends a CLI text message. Reads and `reboot` in Normal, nothing in Hardened. |
| MQTT request topic `mecon/<node id>/cli/req` | Companion (Wi-Fi + MQTT builds), Heltec Repeater and Room server | **MQTT, TLS verified** or **plain / unverified** | JSON request, JSON reply on `.../cli/resp`; see [CLI.md](CLI.md#the-command-line-over-mqtt). Runs only on a TLS-verified session. |
| Ethernet TCP console (RAK4631 `_ethernet` builds) | Repeater, Room server | **untrusted** until `login <admin password>`, then **Ethernet admin** | A plain-text line protocol on the network, so never the cable. Every line is refused and audited until the connection sends `login`; the login needs Normal posture and an admin password that has been set. Logged in, the connection has the remote admin's rights (not the key, `erase`, `poweroff`, posture or audit). Hardened turns it off. See [CLI.md](CLI.md#the-ethernet-console). |
| Device button | Companion | **device button** | Not a command line; it only reaches the connectivity-mode switch. |

## Who may run what: the privilege table

A compact copy of the table in [Command-line engine](CLI.md#the-table), where the reply texts and the reasons are. Each cell is `Normal / Hardened`; `-` means allowed. The class of each command is the **Class** column of the tables below.

| Caller | read | write | secret | posture | destructive | reboot | private |
|---|---|---|---|---|---|---|---|
| cable (USB / UART) | - / - | - / - | - / refused | - / - | - / - | - / - | - / - |
| paired phone (BLE, own PIN) | - / - | - / - | - / refused | - / - | - / refused | - / - | - / - |
| untrusted (TCP port, default-PIN BLE, Ethernet console before login, unset context) | refused | refused | refused | refused | refused | refused | refused |
| remote admin (LoRa, password set) | - / - | - / refused | local only / refused | refused | local only / refused | - / - | refused |
| remote admin, default password | refused | refused | refused | refused | refused | refused | refused |
| Ethernet console, logged in | - / off | - / off | local only / off | refused / off | local only / off | - / off | refused / off |
| guest (LoRa) | refused | refused | refused | refused | refused | refused | refused |
| flagged contact (Companion) | - / off | limited / off | limited / off | refused / off | limited / off | - / off | refused / off |
| MQTT, TLS verified | - / - | - / flag | refused | refused | refused | - / flag | - / - |
| MQTT, plain or unverified | refused | refused | refused | refused | refused | refused | refused |
| device button | refused | refused | refused | allowed | refused | refused | refused |

*limited*: a flagged contact reads and reboots only. *off*: Hardened turns the remote CLI off, reads included. *flag*: allowed only when the broker profile is flagged for management (`set mqtt.profile <n> manage on`). *local only*: refused for the remote caller (explicit reply, audited). A command nobody registered is `write`. Lowering the posture (`set posture normal confirm`) and any `set posture` argument other than `hardened` additionally need the **cable**, whatever the cell says.

Classes: `read` changes nothing; `write` changes settings or transmits (also every unregistered command); `secret` is private-key material; `posture` is the posture, the audit log, the connectivity mode and the broker-management flag; `destructive` erases or powers off, and also covers `start ota`, the cable-only `clock back` and the cable-only `gps guard accept`; `reboot` is exactly `reboot`; `private` is a position (`gps fix`, `gps ref`), as the device interface's private telemetry. A cell reading `read / write` lists a getter and a setter.

In the tables below *Origin* is **stock** (upstream 1.19.0, unchanged), **stock, behaviour changed** (upstream command, different behaviour here, see [Changed from stock](#changed-from-stock)) or **MECON** (added by this project). *console only* means the command handler itself runs the command only for the local console, over and above the class.

## Companion

The commands the Companion CLI accepts, reached by the app frame, the rescue console, a flagged contact over LoRa, or MQTT. Build-dependent rows say so. Commands this role does not have (`advert`, `clock`, `neighbors`, `region`, ...) are not here: the Companion does those through app frames.

<!-- table: companion -->
| Command and syntax | What it does | Origin | Class | Notes |
|---|---|---|---|---|
| `reboot` | Restart the device. | stock | reboot | No reply. Exactly `reboot`. |
| `poweroff` | Power the device off. | stock, behaviour changed | destructive | Cable and (Normal) paired phone only; never a flagged contact or a broker. Matched by prefix. |
| `shutdown` | Same as `poweroff`. | stock, behaviour changed | destructive | As `poweroff`. |
| `ver` | Firmware version and build date. | stock, behaviour changed | read | Full MECON identity, `v1.19.0-mecon.<tag>[+<n>.g<hash>][.dirty] (Build: <date>)`; stock printed `v1.19.0`. |
| `board` | Manufacturer / board name. | stock | read |  |
| `get name` / `set name <name>` | Node name. | stock | read / write | `Error, bad chars` for invalid names. |
| `set pin <n>` | Set the BLE pairing PIN. | stock | write | The reply shows the new PIN. Only 0 or six digits are accepted, as `CMD_SET_DEVICE_PIN` accepts (anything else is refused with `Error: PIN must be 0 or six digits`; since v0.4.0). A PIN of 0 or 123456 is a published default: a BLE session paired with it is treated as untrusted. The app frame `CMD_SET_DEVICE_PIN` is the same class. |
| `get tz.offset` / `set tz.offset <-12..14>` | Time-zone offset in hours; fractions such as `5.5` or `5.75` are kept. | stock | read / write | `Error, must be from -12 to +14`. |
| `get adc.multiplier` / `set adc.multiplier <0-10>` | Battery-reading fine tuning; 0 = board default. | stock | read / write | `Error: unsupported` on boards without it. |
| `get ble.name` / `set ble.name [name]` | The name BLE advertises: by default the `MeshCore-` prefix and the node name; a name set here is advertised in full, without the prefix. No name returns to the default. | stock | read / write | Applies at the next BLE start (reboot). Changes the advertised name only: pairing, the PIN rules and the trust of a BLE link are unchanged. |
| `get buzzer` / `set buzzer on\|off` | The buzzer, on boards with one. | stock | read / write |  |
| `get ui.show_clock` / `get ui.auto_off_delay` / `get ui.auto_off_blank` / `get ui.auto_off_keep_msgs` / `get ui.backlight_delay` / `get ui.backlight_on_keys` / `get ui.backlight_on_msgs` / `get ui.gps_action` / `get ui.max_partial` / `get ui.nd_name` / `set ui.<setting> <value>` | Screen settings: the clock on the home page, when the screen goes off, the backlight, what the GPS page's button does, e-paper partial refreshes, names on the discovery page. | stock | read / write | Builds with a screen. The privacy rules of the screen apply whatever these say ([UI](UI.md#screen-privacy)). |
| `gps` / `gps period` / `gps firstfix` / `gps fix_stats` / `gps guard` / `gps fence` | GPS state and diagnostics. | stock | read | Builds with a GPS receiver. |
| `gps fix` / `gps ref` | The current fix, and the GPS guard's reference point. | stock, behaviour changed | private | A position: the cable, a paired phone, a TLS-verified broker or a signed request; never a flagged contact. |
| `gps diag` / `gps on` / `gps off` / `gps once [-s]` / `gps period <time>` / `gps firstfix <s>` / `gps sync` / `gps guard on` / `gps guard off` / `gps fence <m>` | The receiver's diagnostics (a write, as before, so that the device interface's `gps.get` leaves it to callers that may write); switch the receiver, take one fix, periodic mode, first-fix limit, time sync, the GPS guard. | stock | write |  |
| `gps guard accept` | Set the clock to the GPS time the guard flagged. | stock, behaviour changed | destructive | The cable only, as `clock back`: the time can go back. |
| `get channel.favourites` / `set channel.favourite <slot> on\|off` | Companion (builds with channels): which channel slots notify the screen and buzzer. | MECON | read / write | `> 0,3` (slot numbers) or `> none`. Only a favourite channel's messages notify; direct messages always do ([UI](UI.md#notifications-direct-messages-and-favourite-channels)). The device interface sets the same with `favourite` on `channel.put`. `Error, empty slot` for a slot with no channel; `Error, usage: set channel.favourite <slot> on\|off`. Saved with the channel table. Not on the Wio-E5 mini Companion build. |
| `get battery.guard` / `set battery.guard <fields>` | Battery guard settings: `enabled=on\|off low=<mV> critical=<mV> margin=<mV> wake=<s>`. Off by default. | MECON | read / write | *(Since v0.3.12.)* On the Heltec V3 and V4 *(since v0.4.0)* an armed guard puts the device into a timed protective sleep at a confirmed critical level and checks the battery at each wake ([OPERATIONS](contract/OPERATIONS.md)); on the other boards the settings only classify the level and answer the dry run. Nothing changes in the radio or in routing while it is awake. One value of `enabled=on\|off`, `low=<mV>`, `critical=<mV>`, `margin=<mV>` and `wake=<s>`, any of them in a request, each at most once, checked together with the stored ones as one whole: `low` is at least 100 above `critical` (`critical` 2500-4000, `low` 2600-4100), `margin` 50-500, `wake` 300-3600. Defaults: off, 3550, 3400, 100, 900. A refused request changes nothing and answers `Err - <reason>` (`bad-format`, `critical-out-of-range`, `low-out-of-range`, `low-not-above-critical`, `margin-out-of-range`, `wake-out-of-range`, `would-sleep-now`). `enabled=on` is refused `would-sleep-now` while the battery level is `critical`. Saved across reboots. Only on the Heltec V3 and V4, the Wio Tracker L1 and the T1000-E builds of the Companion and the Repeater: other boards and roles do not have the lines. Details in [OPERATIONS](contract/OPERATIONS.md). |
| `get battery.guard.dry [<fields>]` | Dry run of the battery guard. | MECON | read | *(Since v0.3.12.)* What the guard would do now with the stored settings, or with the fields given, changing nothing: `> accepted=yes level=ok would_sleep=no reason=guard-off`, or `accepted=no refusal=<reason>`. `would_sleep` says what the guard decides from the level; the protective sleep also waits for three critical windows and for nothing to hold it ([OPERATIONS](contract/OPERATIONS.md)). |
| `battery test offset [<0-2000>]` | Bench builds only: the battery guard reads the battery this many mV lower. | MECON | destructive | *(Since v0.4.0.)* Only in a build with `-D MECON_BATTERY_TEST_OFFSET`, which no release environment sets (a simulator test checks it). From the USB cable only: a paired BLE link, a signed request and any remote caller are refused. Without an argument it reads the offset (`> 500`). Kept in RTC memory, so it survives a protective sleep and a reboot, not a power-on. It moves the level and the guard, not the `battery_mv` the board reports; the health stream's `battery_guard.test_offset_mv` shows it. For a bench run of the protective sleep without a variable supply. |
| `battery test systemoff [0\|1]` | Bench builds on the nRF52 boards only: whether the protective sleep really enters SYSTEMOFF. | MECON | destructive | *(Since v0.4.1.)* Only in a build with `-D MECON_BATTERY_TEST_OFFSET`, on the Wio Tracker L1 and the T1000-E, from the USB cable only. `0` (the default) stops a sleep just before SYSTEMOFF: the console prints the threshold it would arm, and the guard reports `blocked:bench-dry`. `1` lets it enter SYSTEMOFF, which takes the board off the USB bus until USB power is re-plugged, the button or reset. Without an argument it reads the setting. Kept in retained RAM. In such a build an offset above 0 also makes the guard ignore the board's USB power, or a board on its cable could never sleep; the comparator's threshold rises by the offset, so the real cell sits under it. |
| `battery test arm [0\|1]` | Bench builds only: the battery guard acts as armed, in RAM only. | MECON | destructive | *(Since v0.4.1.)* Only in a build with `-D MECON_BATTERY_TEST_OFFSET`, from the USB cable only: a paired BLE link, a signed `cli.run` (over any transport) and every remote caller are refused. `1` makes the guard act as if `battery.guard` were `enabled=on`, answering `OK - armed in RAM, not saved (bench build)`; the stored setting is never written, so `get battery.guard` and the health stream's `enabled` keep the stored value; `battery test arm` reads the arm back. `0` hands the decision back to the stored setting. Without an argument it reads it (`> 1`). Kept beside the offset (RTC memory on the Heltecs, retained RAM on the nRF52 boards), so it survives a protective sleep, a SYSTEMOFF wake and a reboot, not a power-on. For a bench run on an enrolled board, where only a signed request may change the stored setting. |
| `clock back <epoch-seconds>` | Companion: set a clock that ran ahead back. Peers that hold this contact ignore its adverts for as long as the clock went back, and the reply says how long. | MECON | destructive | Over the cable only; audited as `clock-back`. |
| `get contacts.capacity` | Contact store figures: kind, used/capacity, cache, pinned, favourites, evictions, refusals, loads, damaged, write errors, RAM. | MECON | read | Companion builds with the adaptive contact store ([CONTACTS](CONTACTS.md)). `> adaptive store <used>/<cap> cache <n>/<n> ...` or `ram-only`. |
| `get contacts.manual_add` / `set contacts.manual_add <on or off>` | Companion (builds with the device interface): on, a heard advert is stored only for the types auto-added below; off, every new sender is stored. | MECON | read / write | The app sets the same bit with frame 38 (`CMD_SET_OTHER_PARAMS`). `Error, on or off`. |
| `get contacts.autoadd.chat` / `set contacts.autoadd.chat <on or off>` / `get contacts.autoadd.repeater` / `set contacts.autoadd.repeater <on or off>` / `get contacts.autoadd.room` / `set contacts.autoadd.room <on or off>` / `get contacts.autoadd.sensor` / `set contacts.autoadd.sensor <on or off>` / `get contacts.autoadd.overwrite` / `set contacts.autoadd.overwrite <on or off>` / `get contacts.autoadd.max_hops` / `set contacts.autoadd.max_hops <0-64>` | Companion (builds with the device interface): with manual add on, which advert types are still stored, whether the oldest non-favourite is overwritten when full, and the most hops a stored advert may come over (0: no limit). | MECON | read / write | Frame 58 (`CMD_SET_AUTOADD_CONFIG`) sets the same. `Error, 0 to 64`. |
| `get telemetry.base` / `set telemetry.base <deny, flags or all>` / `get telemetry.location` / `set telemetry.location <deny, flags or all>` / `get telemetry.environment` / `set telemetry.environment <deny, flags or all>` | Companion (builds with the device interface): who may request each telemetry class: nobody, contacts with the flag, or anyone. | MECON | read / write | Frame 38 sets the same. |
| `get advert.location` / `set advert.location <none or share>` | Companion (builds with the device interface): whether the self advert carries the position. | MECON | read / write | Frame 38 sets the same. |
| `get dutycycle` | Duty cycle report: the regulatory band the radio is tuned to, the limit in force, the regulatory floor, the user's own setting and the airtime used in the trailing hour. | stock, behaviour changed | read | Stock printed only the user's setting (`> 50.0%`). Now `> band <lo>-<hi> MHz, limit <p>%, floor <p>%, user <p>%, used <ms> ms (<p>%)`; `band none` and `floor none` outside a regulated band. On the Sensor role the stock reply is unchanged. |
| `get prv.key` / `set prv.key` | Registered as `secret`, but the Companion CLI has no such command. | stock | secret | Answers `Unknown command` once allowed. The key moves through the app frames `CMD_EXPORT_PRIVATE_KEY` (23) and `CMD_IMPORT_PRIVATE_KEY`, which carry the `secret` class: refused in Hardened on every transport, and for an untrusted transport (`ERR_CODE_NOT_PERMITTED`). |
| `get posture` | Show the posture. | MECON | read | `> normal` or `> hardened`; a flagged contact may read it (Normal). |
| `set posture hardened` | Raise the posture to Hardened. | MECON | posture | Cable, or a paired phone. Remote callers, the TCP port and a default-PIN BLE session are refused and audited. |
| `set posture normal confirm` | Lower the posture to Normal. | MECON | posture | Cable only (the paired phone is refused too). Without `confirm` nothing changes. On an enrolled device the cable is refused too, and lowering takes a signed `posture.set`. |
| `get audit [start]` | Read the audit log. | MECON | posture | Cable or paired phone. Two entries per reply, newest first. |
| `get connectivity.mode` | `> ble` or `> wifi`. | MECON | read | Builds with `ENABLE_CONNMODE`. |
| `set connectivity.mode ble\|wifi` | Switch the Companion between BLE and Wi-Fi; saves and restarts. | MECON | posture | Cable, paired phone, the device button, or a request a Deployment member signed, on any transport. Never an unsigned remote caller; on a device that belongs to a Deployment, only a signed request or the button switches it. Audited. `OK - connectivity.mode <mode>, restarting`, or `OK - already <mode>`. |
| `get wifi.profile <n>` | One Wi-Fi profile: `<n>: <ssid> prio=<p> pwd=set\|unset last=<reason>` (`<reason>` may read `other(<code>)`, the driver's own reason code; see [Wi-Fi](WIFI.md)). | MECON | read | `n` is 0 to 9. Wi-Fi builds (`ENABLE_WIFI_INTERFACE`). |
| `get wifi.profiles [from]` | Every configured profile, paged with `... next:<n>`. | MECON | read |  |
| `set wifi.profile <n> ssid <name>` | SSID of a profile (1-32 characters, spaces allowed). | MECON | write | Applies at once; the profile in use is rejoined. |
| `set wifi.profile <n> pwd [passphrase]` | Passphrase of a profile (at most 63 characters); no value = open network. | MECON | write | Write-only: no reply carries it. |
| `set wifi.profile <n> priority <0-255>` | Higher is tried first. | MECON | write |  |
| `set wifi.profile <n> clear` | Remove a profile. | MECON | write |  |
| `get wifi.ssid` | SSID of profile 0. | stock, behaviour changed | read | `> (not set)` when empty. |
| `set wifi.ssid <name>` | SSID of profile 0. | stock, behaviour changed | write | Stock single-network command, now profile 0 of the list; applies without a reboot. |
| `set wifi.pwd <pw>` | Passphrase of profile 0. | stock, behaviour changed | write | Reply `> wifi.pwd updated`. |
| `get wifi.pwd` | Stock returned the passphrase. Now always `> wifi.pwd is write-only`. | stock, behaviour changed | read | Answered by the engine for every caller; no reply on any transport carries a Wi-Fi secret. |
| `set wifi.clear` | Clear profile 0. | stock, behaviour changed | write |  |
| `set wifi.enabled 0\|1` / `get wifi.enabled` | Switch Wi-Fi off or on. | stock | read / write | Reboot to apply. |
| `get wifi.status` | `connected profile=<n> ssid=<name> rssi=<dBm> ip=<ip> up=<s>`, or `connecting profile=<n> ssid=<name>`, or `backoff next=<s>s why=<why> last=<reason>[ profile=<n>] scan=<age>s\|failed\|none heard=<n>:<dBm>,...\|none` *(since v0.4.23; see [Wi-Fi](WIFI.md#why-a-board-is-in-backoff))*, or `scanning`, `no-profile`, `off`. | stock, behaviour changed | read | Stock answered only `> connected` or `> disconnected`. |
| `get wifi.ip` | Current IP address. | stock | read |  |
| `get mqtt.profile <n>` | One broker profile: `<n>: static <host>:<port> tls=on\|off anchor=fingerprint\|ca\|unset prio=<p> user=set\|unset pwd=set\|unset last=<reason>`, or the discovery form. | MECON | read | `n` is 0 to 5. MQTT builds (`ENABLE_MQTT`, which needs Wi-Fi). `manage=on` appears only when set. |
| `get mqtt.profile <n> anchor` | The anchor held and its SHA-256: `fingerprint <64-hex>`, `ca <64-hex>` (of the CA's DER) or `unset`. | MECON | read | Since v0.4.2. |
| `get mqtt.profiles [from]` | Every configured broker profile, paged with `... next:<n>`. | MECON | read |  |
| `set mqtt.profile <n> type static\|discovery` | A fixed broker, or one found by mDNS for a site. | MECON | write |  |
| `set mqtt.profile <n> host <name-or-ipv4>` | Static profile: broker host (1-63 characters). | MECON | write |  |
| `set mqtt.profile <n> port <0-65535>` | Broker port; 0 = 8883 with TLS, 1883 without (443 and 80 over WebSocket). | MECON | write |  |
| `set mqtt.profile <n> transport tcp\|ws` | The broker connection: plain MQTT over TCP, or MQTT over WebSocket. | MECON | write | `get mqtt.profile <n>` shows `transport=ws` only for a WebSocket profile. |
| `set mqtt.profile <n> path <path>` | WebSocket path: `/` and then URL path characters, at most 63. | MECON | write | Read it with `get mqtt.profile <n> path`; the profile line leaves it out. |
| `set mqtt.profile <n> tls on\|off` | TLS for a static profile. | MECON | write | `off` is refused in Hardened for every caller (`ERR: plain MQTT is refused in the Hardened posture`). A discovery profile is always TLS. In Hardened a static profile is also used only when it has an anchor (a fingerprint or a CA); TLS without an anchor is encrypted but not authenticated, so it is never connected (since v0.4.0). |
| `set mqtt.profile <n> anchor <64-hex>\|clear` | Pin the broker by the SHA-256 fingerprint of its certificate; replaces a CA anchor. | MECON | write | Colons and capitals are accepted. `clear` removes either kind of anchor. A caller other than the cable may not remove the anchor of a site's last anchored discovery profile, nor clear, retype or move that profile (since v0.4.2; [MQTT.md](MQTT.md#never-zero-and-reading-the-anchor)). |
| `set mqtt.profile <n> ca begin` / `set mqtt.profile <n> ca add <base64>` / `set mqtt.profile <n> ca end` / `set mqtt.profile <n> ca clear` | Trust a CA certificate instead of a fingerprint, sent in pieces and installed whole. | MECON | write | Nothing changes until `ca end` has seen one complete DER certificate. `tools/mqtt_ca_commands.py` prints the lines from a PEM file. The device interface sends two more forms of the same lines: `ca begin <DER bytes> <64 hex SHA-256>`, after which `ca end` also checks the size and the hash, and `ca add @<offset> <base64>`, which is refused, with nothing appended, unless the offset is the length staged so far. An idle staging buffer is freed after 10 minutes. |
| `set mqtt.profile <n> site <id>` | Discovery profile: site ID (1-23 characters). | MECON | write |  |
| `set mqtt.profile <n> name <host name>` / `set mqtt.profile <n> name clear` | Discovery profile: the provisioned broker name, sent as SNI and, with a CA anchor, checked against the certificate. | MECON | write | A host name of 1-63 characters, never an address. No value or `clear` removes it. `get mqtt.profile <n> name` reads it. *(Since v0.4.1.)* |
| `set mqtt.profile <n> user [name]` / `set mqtt.profile <n> pwd [secret]` | Broker credentials; no value clears. | MECON | write | Write-only: the listing shows only `set` or `unset`. |
| `set mqtt.profile <n> priority <0-255>` | Higher is tried first. | MECON | write |  |
| `set mqtt.profile <n> manage on\|off` | Let this broker manage the device over MQTT while Hardened. | MECON | posture | Only a caller that may change the posture (cable, paired phone); a broker cannot flag itself. Audited as `mgmt-flag` when refused. |
| `set mqtt.profile <n> clear` | Remove the profile and its credentials and CA. | MECON | write |  |
| `set mqtt.enabled 0\|1` / `get mqtt.enabled` | Stop or resume MQTT without losing the profiles. | MECON | read / write |  |
| `get mqtt.status` | `connected profile=<n> broker=<ip>:<port> tls=verified\|unverified\|plain up=<s>`, or `connecting`, `backoff`, `no-link`, `idle`, `off`; after a browse, with ` browse=<age_s>s found=<n> cand=<n> [full=<n>] site=<n> addr=<n> plain=<n> raw=<n> noaddr=<n>`; `raw` and `noaddr` come from the platform's mDNS results before any filtering. | MECON | read |  |
| `get mecon.mem` | Heap free now, largest allocatable block and lowest free since boot, and the state of the heap floor check. | MECON | read | `> heap free=<n> largest=<n> min_free=<n> heap_low=0\|1 floor=<bytes>[ psram_free=<n>][ loop_stack_free=<n>]`; the figures are internal RAM, and `psram_free` is added on a board with PSRAM (Heltec V4), whose PSRAM would otherwise hide internal RAM running out; `min_free` on nRF52 is the least free heap seen at a look (once a second and at the end of each piece of work), so a peak between two looks is missed; `min_free=0` where the platform does not track it, `> heap: not measurable on this platform` where there is no heap API. `heap_low=1` while the largest block is below `floor`, counting the input buffer of an open TLS session as free, since the session itself holds it ([Heap floor](CONNECTIVITY_MODE.md#heap-floor)); `floor=0` on a platform that runs no check (every build that is not ESP32; the ESP32 Repeater and Room server run it when built with the device interface). `loop_stack_free`: the least free stack, in bytes, the Arduino loop task has had since it started; every CLI command runs there. On ESP32 always; on nRF52 once a device-interface request has run, since the 8 KB worker that runs those requests records the loop task then ([PLATFORM](PLATFORM.md#nrf52-worker-interface-requests-and-received-packets)). |
| `get mecon.heaplow` | What was running when the largest free block, and the free heap, were at their lowest since boot, and when. | MECON | read | `> largest=<n> by=<what> at=<s>s min_free=<n> by=<what> at=<s>s[ loop_stack_free=<n> by=<what> at=<s>s]`; `none` before the first look. The last part is on nRF52 only: the loop task's least free stack and what was running when it was reached (the work since the stack was last looked at, `idle` between pieces of work). `<what>` is an operation's name, `request`, `stream.<name>`, `mqtt.connect`, `mqtt.request`, `mqtt.publish` or `idle`. |
| `get mecon.lasthang` | nRF52 only: what the main loop was doing when the previous boot ended in a watchdog reset or a CPU lockup, or `none`. | MECON | read | `> scope=<what> section=<what> phase=<where> loop_age_ms=<n> uptime_s=<n>`; `none` after any other kind of reset. `scope` and `section` read `-` when none was running; `phase` is `serial_tx`, `worker`, `flash`, `radio_tx`, `radio_rx` or `none`. The same record is `last_hang` in `status.get` and in the runtime stream's boot event. It is not a command on a build that keeps no such record (ESP32 reports its own panic and reset reasons). |
| `get mecon.slowpass` | The longest main-loop pass from a minute after boot, and the section of it that took longest (the mesh, the interfaces, sensors, the screen, the board, Wi-Fi or MQTT), and when. A pass that long keeps the port and the radio waiting. | MECON | read | `> pass=<ms>ms by=<section> section=<ms>ms at=<s>s`; `none` before the first pass ends. `by` is `unscoped` when no named section ran. |
| `get mecon.slowsections` | Each named section's longest single run, from a minute after boot: `mesh` (inside it `mesh.radio`, `mesh.audit`, `mesh.serial`, `mesh.iface`, `mesh.contacts`), `interfaces`, `sensors`, `screen`, `board`, `wifi`, `mqtt` (inside it `mqtt.request` and `mqtt.publish`). Shows a slow section even inside a pass another section made longer. | MECON | read | `> <section>=<ms> ...` in the order first seen, for the sections that reached 10 ms; `all under 10ms` when none did; `none` before the first counted pass. |
| `get mecon.version` | The build's full identity and the upstream base. | MECON | read | `> <full version> (describe <git describe>, upstream <base>)`. |
| `get mecon.boot` | When boot reached each stage, in ms since reset: contact store and prefs loaded, mesh started, end of setup. | MECON | read | `> store_ms=<n> mesh_ms=<n> setup_ms=<n>`; a stage the role does not mark reads `n/a` (the Repeater and Room server have no separate store stage). |
| `get mecon.cli.who` | How the engine sees this caller: transport, authentication, posture and principal. | MECON | read | `> transport=usb auth=cable remote=0 posture=normal principal=cable`; `mgmt=on` is appended for a MQTT session whose broker profile is flagged for management. |
| `get mecon.cli.check <line>` | What the privilege table says to `<line>` for this caller, without running it and without an audit entry. | MECON | read | `> class=write remote-limited`: the class, then `allowed` or the reason. |
| `get radio` / `set radio <freq>,<bw>,<sf>,<cr>` | Show or set frequency (MHz, 150-2500), bandwidth (kHz, 7-500), spreading factor (5-12), coding rate (5-8). | stock | read / write | `OK - reboot to apply`. Saved at once, applied at reboot. |
| `get freq` | Show the frequency. | stock | read |  |
| `get af` / `set af <0-9>` | Airtime factor: after a transmission the node stays silent for `af` times its airtime. | stock | read / write | A duty cycle of `1/(1+af)`. The regulatory floor can make the effective limit stricter, see `get dutycycle`. |
| `set dutycycle <1-100>` | Set the duty-cycle limit in percent (stored as an airtime factor). | stock | write | The command is unchanged; the limit that applies is the stricter of this value and the regulatory floor of the band in use. |
| `get int.thresh` / `set int.thresh <n>` | Interference threshold (dB) for channel-busy detection. | stock | read / write |  |
| `get cad` / `set cad on\|off` | Hardware channel-activity detection. | stock | read / write |  |
| `get radio.rxgain` / `set radio.rxgain on\|off` | Boosted receive gain (SX12xx, LR1110). | stock | read / write | `Error: unsupported` on a radio without it. |
| `get tx` / `set tx <dBm>` | Transmit power. | stock | read / write |  |
| `get rxdelay` / `set rxdelay <0-20>` | Receive-delay base for flood traffic (experimental). | stock | read / write |  |
| `get agc.reset.interval` / `set agc.reset.interval <seconds>` | How often the receiver AGC is reset (rounded to 4 s steps, 0 = never). | stock | read / write |  |
| `get path.hash.mode` / `set path.hash.mode 0\|1\|2` | Size of the path hash in adverts and packets. | stock | read / write |  |
| `get multi.acks` / `set multi.acks <n>` | Extra acknowledgements for direct messages. | stock | read / write |  |
| `get txdelay` / `set txdelay <0-2>` | Retransmit delay factor, flood traffic. | stock | read / write |  |
| `get direct.txdelay` / `set direct.txdelay <0-2>` | Retransmit delay factor, direct traffic. | stock | read / write |  |

The Companion also accepts `get`/`set` lines of the **board** (vendor commands a board class adds through `handleCommand`); those are tried after the MECON commands and are not described here.

### Rescue console

<!-- table: rescue -->
| Command and syntax | What it does | Origin | Class | Notes |
|---|---|---|---|---|
| `(every Companion CLI command above)` | The rescue console runs the same handler as the app frame, as the cable. | stock | as listed | Posture and class rules are those of the cable row. |
| `rebuild` | Rewrite identity, prefs, channels and audit from memory and rebuild the contacts from the persistent store. | stock, behaviour changed | write | Stock reformatted and re-saved. With the adaptive contact store it does not format; damaged buckets are kept as `/ct<N>.bad` ([CONTACTS](CONTACTS.md)). |
| `erase` | Format the file system. | stock, behaviour changed | destructive | Also returns the posture to Normal and writes a factory-reset audit entry. |
| `ls [path]` | List files (`UserData/...`, `ExtraFS/...`). | stock | write | Refused on a device that belongs to a Deployment or is Hardened: use `rebuild` or `erase`. |
| `cat <path>` | Print a file in hex. | stock | write | Path must start with `UserData/` or `ExtraFS/`. Refused on a device that belongs to a Deployment or is Hardened: use `rebuild` or `erase`. |
| `rm <path>` | Remove a file. | stock | write | Refuses an empty path and `/`. Refused on a device that belongs to a Deployment or is Hardened: use `rebuild` or `erase`. |
| `reboot` | Restart. | stock | reboot |  |

## Repeater, Room server and Sensor

These three roles share one command set (`CommonCLI`, with `MyMesh`/`SensorMesh` in front). The first table is common to all three; the next tables are what only a role adds. "Repeater" below includes any build of the repeater firmware, wherever the command is gated by compile flags it says so.

### Common

<!-- table: common -->
| Command and syntax | What it does | Origin | Class | Notes |
|---|---|---|---|---|
| `reboot` | Restart the node. | stock | reboot | No reply is sent. Only the exact line `reboot` is the reboot class; the handler also reboots on a line that merely starts with `reboot` (for example `reboot now`), and that line is classified `write`. |
| `poweroff` | Power the board off. | stock, behaviour changed | destructive | Stock let any remote admin run it. Now the cable only; a remote admin gets `ERR: not permitted`. Needs someone on site to power the board on again. Matched by prefix. |
| `shutdown` | Same as `poweroff`. | stock, behaviour changed | destructive | As `poweroff`. |
| `clkreboot` | Reset the clock to 15 May 2024 and reboot. The clock then counts as not set. | stock | write | Classified `write`, not `reboot`: refused for a Hardened remote admin. |
| `advert` | Send a flood advert. | stock | write | Matched by prefix (any line starting `advert` that is not `advert.zerohop`). |
| `advert.zerohop` | Send a zero-hop advert. | stock | write |  |
| `clock` | Show the time (UTC). | stock | read | Exactly `clock`. |
| `clock sync` | Set the clock from the sender's timestamp; the clock only moves forward. | stock | write | Meant for a remote admin. From the console the sender timestamp is 0 and the answer is `ERR: clock cannot go backwards`. |
| `time <epoch-seconds>` | Set the clock; forward only. | stock | write | `(ERR: clock cannot go backwards)` otherwise. |
| `start ota` | Start the board's over-the-air update mode. | stock | destructive | Off unless the build defines `ENABLE_WIFI_OTA`, and always refused on device-interface and nRF52 builds. An opted-in ESP32 build protects its Wi-Fi access point and every updater page with a credential drawn at each start and shown only in the reply. It stops after 10 minutes with no page request and no upload, and a second `start ota` while it runs reports the same session. |
| `erase` | Format the file system (factory reset). | stock, behaviour changed | destructive | Console only (the handler requires the local console, a remote caller gets `ERR: not permitted`). Now also returns the posture to Normal and writes a factory-reset audit entry after the format. |
| `ver` | Firmware version and build date. | stock, behaviour changed | read | Stock printed `v1.19.0 (Build: <date>)`; now the full MECON identity, `v1.19.0-mecon.<tag>[+<n>.g<hash>][.dirty] (Build: <date>)`. |
| `board` | Manufacturer / board name. | stock | read | Exactly `board`. |
| `power` | Battery voltage, USB, solar and charger state. | stock | read | Exactly `power`. |
| `password <new>` | Change the admin password. | stock | write | The reply is `password now set` and never echoes the password (stock echoed it; since v0.4.0). While the admin password is the stock default (`password`, the build's own default, or empty) remote admin is off entirely; setting it here switches remote admin on. |
| `clear stats` | Reset the statistics counters. | stock | write |  |
| `stats-core` | Core statistics: battery, uptime, queue, debug flags. | stock | read | Console only: the handler refuses a remote caller. Exactly `stats-core`; with trailing words it is classed `write`. A read, so an enrolled device answers it on the unsigned cable. *(Since v0.3.7. Before it, `write`, refused on an enrolled device's cable.)* |
| `stats-radio` | Radio statistics: noise floor, RSSI/SNR, airtime, receive errors. | stock | read | As `stats-core`. |
| `stats-packets` | Packet counters. | stock | read | As `stats-core`. |
| `log start` | Start capturing the receive log to storage. | stock | write |  |
| `log stop` | Stop capturing. | stock | write |  |
| `log erase` | Erase the captured log. | stock | write |  |
| `log` | Print the captured log to the serial console. | stock | write | Console only. |
| `neighbors` | List nearby repeaters heard. | stock | read | Repeater only; the room server and the sensor answer `not supported`. Exactly `neighbors`. |
| `neighbor.remove <pubkey-hex>` | Forget a neighbor. | stock | write | Repeater only in effect. |
| `tempradio <freq>,<bw>,<sf>,<cr>,<minutes>` | Use other radio parameters for a number of minutes, then return to the saved ones. | stock | write | Comma-separated, like `set radio` (corrected 2026-10-29: this row said space-separated, which the CLI answers with `Error, invalid params`). |
| `setperm <pubkey-hex> <permissions>` | Add, change or (permissions 0) remove an ACL entry. | stock | write | Handled by each role's own front end. |
| `get acl` | Print the ACL to the serial console. | stock | read | Console only; the output goes to the serial port, the reply is empty. |
| `get public.key` | This node's public key (hex). | stock | read |  |
| `get role` | The firmware role (repeater, room_server, sensor). | stock | read |  |
| `get device.id [nonce]` | The device interface's `device_id` (32 hex), the same value `hello` reports, and the node key's signature binding it: `> <device_id> <sig>`, or `> <device_id> <sig> <nonce>` with a nonce of 1 to 32 `[0-9A-Za-z._-]` ([authority contract](contract/AUTHORITY.md) section 3.5). | MECON | read | Every role and CLI path: the console, BLE and USB, remote admin, and on the Companion the MQTT `cli/req` topic. `Error: bad nonce` for any other nonce, or a space with none; refused to untrusted callers (the TCP port, BLE on a default PIN); `Error: unsupported` on a build without the device interface. |
| `get prv.key` | Print the private key (hex). | stock, behaviour changed | secret | Console only. Stock already restricted it to the console; now also refused for every caller in Hardened (`ERR: key export is refused in hardened posture`), the cable included. A remote admin: `ERR: not permitted`. |
| `set prv.key <hex>` | Replace the node identity; reboot to apply. | stock, behaviour changed | secret | Local console, Normal posture only. Stock let a remote admin do this. Remote: `ERR: prv.key can only be set from the local console` (explained, not audited); Hardened: `ERR: key import is refused in hardened posture`. |
| `get name` / `set name <name>` | Node name. | stock | read / write | `Error, bad chars` for names with characters the advert format does not allow. |
| `get lat` / `set lat <deg>` | Latitude. | stock | read / write |  |
| `get lon` / `set lon <deg>` | Longitude. | stock | read / write |  |
| `get repeat` / `set repeat on\|off` | Forward other nodes' packets. | stock | read / write | Room server: `set repeat on` answers `ERR - repeat now deprecated`. |
| `get allow.read.only` / `set allow.read.only on\|off` | Room server: let guests read without posting. | stock | read / write |  |
| `get guest.password` / `set guest.password <pw>` | Guest password. | stock | read / write | Not write-only: `get guest.password` returns it in clear, but only on the local console outside Hardened, as `get prv.key` does; a remote admin gets `ERR: guest.password can only be read from the local console` and, in Hardened, `ERR: guest.password cannot be read in hardened posture` (since v0.4.0; stock returned it to any caller allowed to read). |
| `get ro.password` / `set ro.password [pw]` | Read-only password: a login with it gets read-only access to the role's requests (status, telemetry), no CLI. No value clears it, which turns read-only logins off. | stock | read / write | Used by the Repeater's and the Sensor's logins; the Room server accepts the setting and does not use it. Read back in clear only as `get guest.password` is: the local console outside Hardened (since v0.4.0). Must differ from the admin and guest passwords. |
| `get advert.loc` / `set advert.loc none\|share\|prefs` | Whether the advert carries a position: none, the GPS fix, or the stored `lat`/`lon`. | stock | read / write | The same setting as `gps advert`, in builds without a GPS too. |
| `get owner.info` / `set owner.info <text>` | Owner text shown to clients; `\|` stands for a line break. | stock | read / write |  |
| `get advert.interval` / `set advert.interval <minutes>` | Zero-hop advert interval; 0 = off, otherwise 60-240. | stock, behaviour changed | read / write | Repeater and Room server: the schedule is stretched so the node's own adverts take at most a quarter of the duty limit; the setting is kept as set. See [the advert's share](#the-adverts-share-of-the-duty-limit). |
| `get flood.advert.interval` / `set flood.advert.interval <hours>` | Flood advert interval; 0 = off, otherwise 3-168. | stock, behaviour changed | read / write | Stretched like the zero-hop advert, Repeater and Room server. |
| `get flood.max` / `set flood.max <0-64>` | Hop limit for flood messages. | stock | read / write |  |
| `get flood.max.unscoped` / `set flood.max.unscoped <0-64>` | Hop limit for unscoped flood messages. | stock | read / write |  |
| `get flood.max.advert` / `set flood.max.advert <0-64>` | Hop limit for advert floods. | stock | read / write |  |
| `get loop.detect` / `set loop.detect off\|minimal\|moderate\|strict` | Loop detection strength. | stock | read / write |  |
| `get region.neutral` / `set region.neutral on\|off` | Repeater: forward a scoped flood whose transport code matches no configured region. Off by default. | MECON | read / write | *(Since v0.3.9.)* Opt-in flood-scope neutrality for unknown scopes only, not promiscuous repeating. A code that matches a configured region keeps that region's rule, so an explicit `region denyf` still drops it; unscoped floods keep the wildcard rule; hop, duplicate, loop and duty-cycle limits all still apply. It adds airtime on a mesh with many scopes. Not on the Room server. |
| `get region.neutral.count` | Repeater: floods forwarded only because `region.neutral` is on, since boot. | MECON | read | *(Since v0.3.9.)* Not saved. |
| `get battery.guard` / `set battery.guard <fields>` | Battery guard settings: `enabled=on\|off low=<mV> critical=<mV> margin=<mV> wake=<s>`. Off by default. | MECON | read / write | *(Since v0.3.12.)* On the Heltec V3 and V4 *(since v0.4.0)* an armed guard puts the device into a timed protective sleep at a confirmed critical level and checks the battery at each wake ([OPERATIONS](contract/OPERATIONS.md)); on the other boards the settings only classify the level and answer the dry run. Nothing changes in the radio or in routing while it is awake. One value of `enabled=on\|off`, `low=<mV>`, `critical=<mV>`, `margin=<mV>` and `wake=<s>`, any of them in a request, each at most once, checked together with the stored ones as one whole: `low` is at least 100 above `critical` (`critical` 2500-4000, `low` 2600-4100), `margin` 50-500, `wake` 300-3600. Defaults: off, 3550, 3400, 100, 900. A refused request changes nothing and answers `Err - <reason>` (`bad-format`, `critical-out-of-range`, `low-out-of-range`, `low-not-above-critical`, `margin-out-of-range`, `wake-out-of-range`, `would-sleep-now`). `enabled=on` is refused `would-sleep-now` while the battery level is `critical`. Saved across reboots. Repeater only here, on the same boards; details in [OPERATIONS](contract/OPERATIONS.md). |
| `get battery.guard.dry [<fields>]` | Dry run of the battery guard. | MECON | read | *(Since v0.3.12.)* What the guard would do now with the stored settings, or with the fields given, changing nothing: `> accepted=yes level=ok would_sleep=no reason=guard-off`, or `accepted=no refusal=<reason>`. `would_sleep` says what the guard decides from the level; the protective sleep also waits for three critical windows and for nothing to hold it ([OPERATIONS](contract/OPERATIONS.md)). |
| `set freq <MHz>` | Set the frequency, applied at reboot. | stock | write | Console only (`unknown config: freq ...` over the air). Use `set radio` for the full set. |
| `get adc.multiplier` / `set adc.multiplier <f>` | Battery-reading fine tuning; 0 = board default. | stock | read / write | `Error: unsupported` on boards without it. |
| `get extra.sf` / `set extra.sf <sf>[ <sf>...]` | Extra spreading factors to listen on (LR2021 builds only). | stock | read / write |  |
| `get bootloader.ver` | Bootloader version (nRF52 only). | stock | read | `Error: unsupported` elsewhere. |
| `get pwrmgt.support` / `get pwrmgt.source` / `get pwrmgt.bootreason` / `get pwrmgt.bootmv` | nRF52 power management: support, source, boot/shutdown reason, boot voltage. | stock | read | `ERROR: Power management not supported` where the build has none, except `bootreason`, which answers everywhere; nRF52 reports the real reset reason with or without power management. |
| `get bridge.type` / `get bridge.enabled` / `set bridge.enabled on\|off` / `get bridge.delay` / `set bridge.delay <ms>` / `get bridge.source` / `set bridge.source rx\|tx` / `get bridge.baud` / `set bridge.baud <bps>` / `get bridge.channel` / `set bridge.channel <1-14>` / `get bridge.secret` / `set bridge.secret <text>` | Packet bridge to RS-232 or ESP-NOW; present only in builds with a bridge. | stock | read / write | `get bridge.secret` returns the secret in clear (stock). Not available in the MECON default builds. |
| `powersaving` / `powersaving on\|off` | Show or set power saving. | stock | read / write | Exactly `powersaving` is `read`; `on` and `off` are `write`. nRF52 and ESP32 only. |
| `gps` / `gps period` / `gps firstfix` / `gps fix_stats` / `gps guard` / `gps fence` | GPS state and diagnostics. | stock | read | Only in builds with GPS. |
| `gps fix` / `gps ref` | The current fix, and the GPS guard's reference point. | stock, behaviour changed | private | A position: the cable, a paired phone, a TLS-verified broker or a signed request; never a remote admin over LoRa or the Ethernet console. |
| `gps diag` / `gps on` / `gps off` / `gps once [-s]` / `gps period <time>` / `gps firstfix <s>` / `gps sync` / `gps guard on` / `gps guard off` / `gps fence <m>` / `gps setloc` / `gps advert [none\|share\|prefs]` | The receiver's diagnostics (a write, as before, so that the device interface's `gps.get` leaves it to callers that may write); switch the receiver, take one fix, periodic mode, first-fix limit, time sync, the GPS guard, copy the fix to the node position, advert location policy. | stock | write | A bare `gps advert` reads the policy but is unregistered, so `write`. |
| `gps guard accept` | Set the clock to the GPS time the guard flagged. | stock, behaviour changed | destructive | The cable only, as `clock back`: the time can go back. |
| `sensor get <key>` / `sensor set <key> <value>` / `sensor list [start]` | Read, set and list the sensor board's settings. | stock | read / write | `sensor get` and `sensor list` are `read`; `sensor set` is `write`. |
| `region` / `region get <name>` / `region list allowed\|denied` | List the region tree, show a region, list allowed or denied regions. | stock | read / write | Exactly `region` and `region get <name>` are `read`. `region list ...`, `region home`, `region default` (the queries without an argument too) are `write`, so a Hardened remote admin cannot ask them. |
| `region load` / `region save` / `region put <name> [parent]` / `region remove <name>` / `region allowf <name>` / `region denyf <name>` / `region home [name]` / `region default [name\|<null>]` | Edit the region tree, flood permissions, home and default scope. | stock | write | `region load` reads the following lines until a blank one. |
| `region def <segment> [<segment> ...]` | Define a branch of the region tree in one line. Each segment is `name` or `name\|jump` (a comma works as the bar). Starting at the wildcard `*`, each name is added, or moved, under the current region with floods allowed, and becomes the current region; with a jump, the region named after the bar (an existing one, matched by prefix) becomes the current region instead. | stock | write | Example: `region def #eu #dk #cph\|#dk #odense` puts `#eu` under `*`, `#dk` under `#eu`, then `#cph` and `#odense` both under `#dk`. The answer is the tree as `region` lists it, cut at 160 characters. Not saved until `region save`. Limits: 32 regions besides the wildcard, names up to 30 characters, a console line of at most 158 characters. Stops at the first bad segment (`Err - empty name`, `Err - empty jump`, `Err - put failed: <name>`, `Err - unknown jump: <name>`); the segments before it stay in the tree. |
| `eth.status` | Ethernet address and port. | stock | write | RAK4631 `_ethernet` builds of the repeater and room server only. Not registered, hence `write` for the gate: the Ethernet console answers it only after `login`, the serial console as the cable. |
| `get radio` / `set radio <freq>,<bw>,<sf>,<cr>` | Show or set frequency (MHz, 150-2500), bandwidth (kHz, 7-500), spreading factor (5-12), coding rate (5-8). | stock | read / write | `OK - reboot to apply`. Saved at once, applied at reboot. |
| `get freq` | Show the frequency. | stock | read |  |
| `get af` / `set af <0-9>` | Airtime factor: after a transmission the node stays silent for `af` times its airtime. | stock | read / write | A duty cycle of `1/(1+af)`. The regulatory floor can make the effective limit stricter, see `get dutycycle`. |
| `set dutycycle <1-100>` | Set the duty-cycle limit in percent (stored as an airtime factor). | stock | write | The command is unchanged; the limit that applies is the stricter of this value and the regulatory floor of the band in use. |
| `get int.thresh` / `set int.thresh <n>` | Interference threshold (dB) for channel-busy detection. | stock | read / write |  |
| `get cad` / `set cad on\|off` | Hardware channel-activity detection. | stock | read / write |  |
| `get radio.rxgain` / `set radio.rxgain on\|off` | Boosted receive gain (SX12xx, LR1110). | stock | read / write | `Error: unsupported` on a radio without it. |
| `get tx` / `set tx <dBm>` | Transmit power. | stock | read / write |  |
| `get rxdelay` / `set rxdelay <0-20>` | Receive-delay base for flood traffic (experimental). | stock | read / write |  |
| `get agc.reset.interval` / `set agc.reset.interval <seconds>` | How often the receiver AGC is reset (rounded to 4 s steps, 0 = never). | stock | read / write |  |
| `get path.hash.mode` / `set path.hash.mode 0\|1\|2` | Size of the path hash in adverts and packets. | stock | read / write |  |
| `get multi.acks` / `set multi.acks <n>` | Extra acknowledgements for direct messages. | stock | read / write |  |
| `get txdelay` / `set txdelay <0-2>` | Retransmit delay factor, flood traffic. | stock | read / write |  |
| `get direct.txdelay` / `set direct.txdelay <0-2>` | Retransmit delay factor, direct traffic. | stock | read / write |  |
| `get dutycycle` | Duty cycle report: the regulatory band the radio is tuned to, the limit in force, the regulatory floor, the user's own setting and the airtime used in the trailing hour. | stock, behaviour changed | read | Stock printed only the user's setting (`> 50.0%`). Now `> band <lo>-<hi> MHz, limit <p>%, floor <p>%, user <p>%, used <ms> ms (<p>%)`; `band none` and `floor none` outside a regulated band. On the Sensor role the stock reply is unchanged. |
| `get mecon.mem` | Heap free now, largest allocatable block and lowest free since boot, and the state of the heap floor check. | MECON | read | `> heap free=<n> largest=<n> min_free=<n> heap_low=0\|1 floor=<bytes>[ psram_free=<n>][ loop_stack_free=<n>]`; the figures are internal RAM, and `psram_free` is added on a board with PSRAM (Heltec V4), whose PSRAM would otherwise hide internal RAM running out; `min_free` on nRF52 is the least free heap seen at a look (once a second and at the end of each piece of work), so a peak between two looks is missed; `min_free=0` where the platform does not track it, `> heap: not measurable on this platform` where there is no heap API. `heap_low=1` while the largest block is below `floor`, counting the input buffer of an open TLS session as free, since the session itself holds it ([Heap floor](CONNECTIVITY_MODE.md#heap-floor)); `floor=0` on a platform that runs no check (every build that is not ESP32; the ESP32 Repeater and Room server run it when built with the device interface). `loop_stack_free`: the least free stack, in bytes, the Arduino loop task has had since it started; every CLI command runs there. On ESP32 always; on nRF52 once a device-interface request has run, since the 8 KB worker that runs those requests records the loop task then ([PLATFORM](PLATFORM.md#nrf52-worker-interface-requests-and-received-packets)). |
| `get mecon.heaplow` | What was running when the largest free block, and the free heap, were at their lowest since boot, and when. | MECON | read | `> largest=<n> by=<what> at=<s>s min_free=<n> by=<what> at=<s>s[ loop_stack_free=<n> by=<what> at=<s>s]`; `none` before the first look. The last part is on nRF52 only: the loop task's least free stack and what was running when it was reached (the work since the stack was last looked at, `idle` between pieces of work). `<what>` is an operation's name, `request`, `stream.<name>`, `mqtt.connect`, `mqtt.request`, `mqtt.publish` or `idle`. |
| `get mecon.lasthang` | nRF52 only: what the main loop was doing when the previous boot ended in a watchdog reset or a CPU lockup, or `none`. | MECON | read | `> scope=<what> section=<what> phase=<where> loop_age_ms=<n> uptime_s=<n>`; `none` after any other kind of reset. `scope` and `section` read `-` when none was running; `phase` is `serial_tx`, `worker`, `flash`, `radio_tx`, `radio_rx` or `none`. The same record is `last_hang` in `status.get` and in the runtime stream's boot event. It is not a command on a build that keeps no such record (ESP32 reports its own panic and reset reasons). |
| `get mecon.slowpass` | The Companion's longest loop pass and its longest section; not measured on these roles. | MECON | read | `> none`. |
| `get mecon.slowsections` | The Companion's section times; not measured on these roles. | MECON | read | `> none`. |
| `get mecon.version` | The build's full identity and the upstream base. | MECON | read | `> <full version> (describe <git describe>, upstream <base>)`. |
| `get mecon.boot` | When boot reached each stage, in ms since reset: contact store and prefs loaded, mesh started, end of setup. | MECON | read | `> store_ms=<n> mesh_ms=<n> setup_ms=<n>`; a stage the role does not mark reads `n/a` (the Repeater and Room server have no separate store stage). |
| `get mecon.cli.who` | How the engine sees this caller: transport, authentication, posture and principal. | MECON | read | `> transport=usb auth=cable remote=0 posture=normal principal=cable`; `mgmt=on` is appended for a MQTT session whose broker profile is flagged for management. |
| `get mecon.cli.check <line>` | What the privilege table says to `<line>` for this caller, without running it and without an audit entry. | MECON | read | `> class=write remote-limited`: the class, then `allowed` or the reason. |

### Repeater and Room server (posture and audit)

The posture and audit commands are handled in the Repeater and Room server front door only. The **Sensor has none of them**: `get posture` answers `??: posture` and the Sensor has no posture to set.

<!-- table: admin -->
| Command and syntax | What it does | Origin | Class | Notes |
|---|---|---|---|---|
| `get posture` | Show the posture. | MECON | read | `> normal` or `> hardened`; a remote reader may ask. |
| `set posture hardened` | Raise the posture to Hardened. | MECON | posture | Cable. Remote callers are refused and audited (`ERR: not permitted`). Saved atomically with its audit entry. |
| `set posture normal confirm` | Lower the posture to Normal. | MECON | posture | Cable only. Without `confirm` the reply is `ERR: lowering the posture needs: set posture normal confirm` and nothing changes. An argument other than `hardened` or `normal` gives `ERR: set posture hardened \| set posture normal confirm`. On an enrolled device the cable is refused too, and lowering takes a signed `posture.set`. |
| `get audit [start]` | Read the audit log: two entries per reply, newest first, `... next:<n>` continues. | MECON | posture | `> <n> entries` then `<time> <event> <caller> <what> x<count>`. `<time>` is 0 for an entry recorded while the clock was not set. Cable only on these roles; every remote caller is refused (`ERR: not permitted`). |
| `get wifi.pwd` | Always `> wifi.pwd is write-only`. | MECON | read | Answered by the engine. On every other build, a line with no handler. |

The Heltec V3 and V4 Repeater and Room server builds also take the Companion's Wi-Fi and MQTT commands (`set|get wifi.*`, `set|get mqtt.*`), with the same replies and the same classes. They have no `connectivity.mode`: a server has no BLE to choose between.

### Repeater only

<!-- table: repeater -->
| Command and syntax | What it does | Origin | Class | Notes |
|---|---|---|---|---|
| `discover.neighbors` | Send a zero-hop discovery request. | stock | write | Takes no options (`Err - discover.neighbors has no options`). |
| `login <admin password>` / `logout` | Ethernet console only: log this connection in as the Ethernet admin, or out again. | MECON | read | Not a handler command and not registered: the Ethernet console answers it before the gate. Refused in Hardened (`ERR: the Ethernet console is off in hardened posture`) and while the admin password is the stock default or empty; a wrong password answers `ERR: wrong password` and is audited as `login-fail net` without the attempt; five wrong attempts lock logins for a minute. The login ends with the connection. |
| `eth.status` | Ethernet address and port (RAK4631 `_ethernet` builds). | stock | write | On the Ethernet console only after `login` (class `write`); on the serial console as the cable. |
| `battery test offset [<0-2000>]` | Bench builds only: the battery guard reads the battery this many mV lower. | MECON | destructive | *(Since v0.4.0.)* As on the Companion: a build with `-D MECON_BATTERY_TEST_OFFSET` only, typed on the USB console only (a line from the device interface, the Ethernet console or LoRa never reaches it). Kept in RTC memory. |
| `battery test systemoff [0\|1]` | Bench builds on the nRF52 boards only: whether the protective sleep really enters SYSTEMOFF. | MECON | destructive | *(Since v0.4.1.)* As on the Companion: a bench build only, the USB console only, kept in retained RAM. |
| `battery test arm [0\|1]` | Bench builds only: the battery guard acts as armed, in RAM only. | MECON | destructive | *(Since v0.4.1.)* As on the Companion: a bench build only, the USB console only. |

### Room server only

<!-- table: room -->
| Command and syntax | What it does | Origin | Class | Notes |
|---|---|---|---|---|
| `room.post <text>` | Post a system message to the room. | stock | write | `ERR empty message` for an empty text. |
| `login <admin password>` / `logout` | Ethernet console only: log this connection in as the Ethernet admin, or out again. | MECON | read | Not a handler command and not registered: the Ethernet console answers it before the gate. Refused in Hardened (`ERR: the Ethernet console is off in hardened posture`) and while the admin password is the stock default or empty; a wrong password answers `ERR: wrong password` and is audited as `login-fail net` without the attempt; five wrong attempts lock logins for a minute. The login ends with the connection. |
| `eth.status` | Ethernet address and port (RAK4631 `_ethernet` builds). | stock | write | On the Ethernet console only after `login` (class `write`); on the serial console as the cable. |

### Sensor only

<!-- table: sensor -->
| Command and syntax | What it does | Origin | Class | Notes |
|---|---|---|---|---|
| `io [r\|s\|t] <hex>` | Read the board GPIO word, or write it (value, `r` reset bits, `s` set bits, `t` toggle bits). | stock | write | Handled by the sensor's own front end; the reply is the word after the write. |

## Changed from stock

Every stock command whose behaviour differs. Commands that only exist here are in the tables above, marked MECON.

| Command | Stock 1.19.0 | This firmware |
|---|---|---|
| any command, any role | Each path (serial, app frame, remote text, repeater admin) had its own checks. | One gate, one table ([CLI.md](CLI.md)). A refusal is an explicit reply and an audit entry. An unregistered command is `write`. |
| admin login (Repeater, Room server) | The default password `password` logged in. | Refused while the admin password is the stock default, the build's default, or empty; every remote admin command is refused too. The attempted password is never logged. |
| `poweroff`, `shutdown` | Any remote admin could power the board off. | `destructive`: the cable only (and a paired phone in Normal); a remote admin gets `ERR: not permitted`. |
| `erase` | Console only; formats the file system. | Also returns the posture to Normal and records a factory-reset audit entry. A remote `erase` now answers `ERR: not permitted` and is audited (stock: unknown command). |
| `get prv.key` | Console only. | Console only, and refused in Hardened for every caller including the cable. Remote: `ERR: not permitted`. |
| `set prv.key <hex>` | No caller check: a remote admin could replace the identity. | Local console only, Normal only. Remote: `ERR: prv.key can only be set from the local console` (not audited); Hardened: refused everywhere. |
| remote admin in Hardened | n/a | Reads and `reboot` only; every `write` is `ERR: not permitted in hardened posture`. |
| Companion remote CLI (flagged contact) | Any command the CLI had. | Reads and `reboot` in Normal; off in Hardened. Settings, secrets and `poweroff` are refused. |
| `get wifi.pwd` (Companion) | Printed the passphrase. | `> wifi.pwd is write-only` for every caller. |
| `set wifi.ssid`, `set wifi.pwd`, `set wifi.clear`, `get wifi.ssid` (Companion) | One network. | Profile 0 of a list of ten; applies at once, no reboot. |
| `get wifi.status` (Companion) | `> connected` or `> disconnected`. | Profile, SSID, signal, address and uptime when connected; otherwise the state (`connecting`, `scanning`, `backoff`, `no-profile`, `off`). |
| `get dutycycle` | `> <percent>%` from the airtime factor. | Regulatory report (band, limit in force, floor, user setting, airtime used); the Repeater and Room server add their own adverts' airtime and spacing; Sensor unchanged. `set dutycycle` and `set af` are as before but the limit that applies is the stricter of the setting and the regulatory floor of the band. |
| `ver` | `v1.19.0 (Build: <date>)` | `v1.19.0-mecon.<tag>[+<n>.g<hash>][.dirty] (Build: <date>)`. The upstream base stays first. |
| `gps fix`, `gps ref` | Any caller the role let run commands. | `private`: a position, refused to a remote admin over LoRa, a flagged contact and the Ethernet console. |
| `gps guard accept` | Any caller the role let run commands. | The cable only (`destructive`, as `clock back`), since the clock can go back. |
| `rebuild` (Companion rescue console) | Reformatted the file system and re-saved. | Rebuilds the contacts from the persistent store without formatting; keeps damaged buckets aside. |
| prefs saving (all settings) | Rewritten in place. | Written to a temporary file, verified and swapped in: a power cut keeps the previous complete prefs. No change to any command's syntax or reply. |
| `unknown config: ...`, `??: ...` replies | Echoed the whole line into the reply buffer. | Truncated to fit; text unchanged otherwise. |

## Examples

Values below are made up. Replace every `example-` and `broker.example.net` value with your own; never post a real passphrase, key or fingerprint-pinned broker credential into a ticket or chat.

### Add a Wi-Fi network (Companion)

```
set wifi.profile 1 ssid Example Net
set wifi.profile 1 pwd example-passphrase
set wifi.profile 1 priority 10
get wifi.profile 1
> 1: Example Net prio=10 pwd=set last=none
get wifi.status
```

### Add an MQTT broker pinned by fingerprint (Companion)

The fingerprint is the SHA-256 of the broker's certificate (DER); `openssl x509 -in broker.crt -noout -fingerprint -sha256` prints it.

```
set mqtt.profile 0 type static
set mqtt.profile 0 host broker.example.net
set mqtt.profile 0 port 8883
set mqtt.profile 0 tls on
set mqtt.profile 0 anchor 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
set mqtt.profile 0 user example-user
set mqtt.profile 0 pwd example-secret
set mqtt.enabled 1
get mqtt.status
> connected profile=0 broker=192.0.2.10:8883 tls=verified up=12s
```

### Add an MQTT broker trusted through a CA (Companion)

A CA certificate is too long for one line, so it goes in pieces; the profile is unchanged until `ca end` has seen one complete certificate. `tools/mqtt_ca_commands.py <profile> <ca.pem>` prints these lines from a PEM file.

```
set mqtt.profile 1 type static
set mqtt.profile 1 host broker.example.net
set mqtt.profile 1 tls on
set mqtt.profile 1 ca begin
set mqtt.profile 1 ca add MIIBszCCAVmgAwIBAgIUexample...first-chunk
set mqtt.profile 1 ca add ...next-chunk...
set mqtt.profile 1 ca end
get mqtt.profile 1
> 1: static broker.example.net:0 tls=on anchor=ca prio=0 user=unset pwd=unset last=none
```

### Raise the posture and read the audit log

```
get posture
> normal
set posture hardened
OK - posture hardened
get audit
> 2 entries
1760000100 refused remote-admin remote-write x3
1760000000 posture cable hardened x1
```

Lowering needs the cable and the word `confirm`: `set posture normal confirm`. On an enrolled device the cable is refused too, and lowering takes a signed `posture.set`. Allow a broker to manage a Hardened Companion with `set mqtt.profile 0 manage on` (from the cable or a paired phone), then send requests on `mecon/<node id>/cli/req`.

### Check the duty cycle

```
get dutycycle
> band 869.400-869.650 MHz, limit 10.00%, floor 10.00%, user 50.00%, used 3200 ms (0.08%)
```

`limit` is what the node enforces: the stricter of `user` (from `set dutycycle`/`set af`) and the regulatory `floor` of the band the radio is tuned to.

A Repeater or Room server adds its own timed adverts after these fields: their estimated airtime since boot, and how often the zero-hop advert goes out now (`local off` when it is off):

```
> band 868.000-868.600 MHz, limit 1.00%, floor 1.00%, user 50.00%, used 4100 ms (0.11%), adverts 6200 ms, local every 520 s
```

#### The advert's share of the duty limit

*(Since v0.4.15, with the `adverts` tail of `get dutycycle`. Until the first advert has gone out, the tail shows `adverts 0 ms` and the configured spacing; the stretch applies from the first measured advert on.)*

A Repeater or Room server on a fresh install sends a zero-hop advert every 2 minutes (the stock default; the first saved setting turns an interval under 60 minutes off). An advert is over 100 bytes. On SF10/125 it costs about 1.3 s of airtime, so a 2-minute advert takes about 39 s an hour, which is more than the whole 36 s of a 1 % band. The node's window would then never drain, and a reply of several frames would go out one frame at a time, too slowly for its receiver to put it back together.

So both advert schedules are stretched until the node's own adverts take at most a quarter of `limit`. The interval is worked out from the airtime of the last advert built, at the preset in use. The configured interval is kept, and it applies again when the preset or the limit leaves room. Examples:

| Preset | Limit | One advert | Zero-hop advert |
|---|---|---|---|
| 869.618 MHz, 62.5 kHz, SF8 | 10 % (360 s an hour) | about 0.65 s | every 2 minutes, as set |
| 868.3 MHz, 125 kHz, SF10 | 1 % (36 s an hour) | about 1.3 s | about every 9 minutes instead of 2 |

The floor is chosen from the frequency alone, because a device has no country setting. Where the node enforces no rule it says so:

```
> band none, limit 100.00%, floor none, user 100.00%, used 3200 ms (0.09%), no time rule enforced
```

| Band | What the node does | Source |
|---|---|---|
| EU 863-870 MHz, 433.05-434.79 MHz | enforces the band's floor | ERC/REC 70-03 annex 1, EN 300 220 |
| US 902-928 MHz | no time limit | Read as 47 CFR 15.249, for one fixed channel like MeshCore's US preset (910.525 MHz, SF7, BW 62.5 kHz): 15.247's 0.4 s limit is for frequency hopping systems, and its digital modulation rule needs 500 kHz of bandwidth. 15.249 sets a field strength (50 mV/m at 3 m, about 0.75 mW EIRP by calculation), so the limit there is power |
| Japan 920.5-928.1 MHz | no time limit: a device has no country setting, and these frequencies also lie in the US band. An operator there sets `set dutycycle 10`, and must also meet the standard's carrier sense, which the node does not provide | ARIB STD-T108 version 1.4, section 3.4.1: 360 s or less per hour at 922.4-923.4 MHz (Part 1) and 922.4-928.0 MHz (Part 2, with the shorter carrier sense) |

The US and Japan rows are engineering readings, not legal advice. Compliance outside the enforced bands rests with the operator: their power, their antenna, their licence (for example Part 97), and any national rule. A rule the node does not enforce can still be met with `set dutycycle`, which lowers `limit`.

### Read the heap, the version and the boot times

```
get mecon.mem
> heap free=142336 largest=110592 min_free=98304 heap_low=0 floor=20480
get mecon.version
> v1.19.0-mecon.0.1.2 (describe v0.1.2, upstream v1.19.0)
get mecon.boot
> store_ms=1180 mesh_ms=1420 setup_ms=2650
ver
v1.19.0-mecon.0.1.2 (Build: 17 Oct 2026)
```

### Ask what a caller may run

```
get mecon.cli.who
> transport=lora auth=contact-flag remote=1 posture=normal principal=remote-cli
get mecon.cli.check set name x
> class=write remote-limited
```

## Known gaps

- **Sensor role.** Shares `CommonCLI` and therefore the gate for remote callers, but has no posture or audit commands: a recorded exception, by a design decision of 2026-11-04. While its admin password is the stock default or empty it refuses remote admin, a login by password and an admin ACL entry's blank login alike, as the Repeater and Room server do, until a password is set on the local console (a design decision of 2026-11-08; from v0.3.0). That refusal is covered in the simulator; the role is not exercised on hardware.
- **Rescue console `ls`, `cat`, `rm`** are not routed through the engine: they exist only on the cable and are not registered, so a remote caller never reaches them.
- **Board commands.** Vendor commands added by a board class are not described here.
