# Command-line engine

Every command, per role, with its class and origin: [CLI reference](CLI_REFERENCE.md).

Stock MeshCore (1.18 and 1.19) lets commands reach a device four ways, each with its own parser and its own idea of who may do what: the Companion's `CMD_RUN_CLI_COMMAND` frame, the serial rescue console, a remote `TXT_TYPE_CLI_COMMAND` from a flagged contact, and the repeater and room server console and remote admin. This firmware routes all of them, and the new MQTT transport, through **one engine** in `src/helpers/cli/`.

What the simulated-board suite checks here is software behaviour. BLE needs a radio stack the simulator does not have: its rows of the table are covered by unit tests of the table and, end to end, by a simulated BLE transport that pairs with a PIN and reports its trust like the real class, not by a real pairing ([Simulated-board test harness](SIMULATION.md)). What has run on a board, and when, is in [Hardware verified](HARDWARE_VERIFIED.md): the MQTT CLI, the CLI over LoRa and over BLE, the rescue console and the Hardened refusals among others. Anything not listed there has not.

## Shape

```
adapter (USB, BLE, LoRa, MQTT)  ->  Context   transport, authentication, remote, posture, broker-management flag
gate(command line, context)     ->  the registry names the command's class, the table says allow or refuse
refused                         ->  an explicit reply, and an audit entry (class and caller)
allowed                         ->  the role's own handler runs the command, unchanged
```

- **The adapters** only frame bytes and build the context. They never decide who may run what.
- **The registry** (`CliRegistry.h`) gives every command a class. A command nobody registered is `write`, which fails closed for every caller limited to reads.
- **The table** (`CliPolicy.h`) maps (caller, posture, class) to allow or to the reason for the refusal. It is the only place a rule about *who* lives. The older entry points (`Posture::keyTransferAllowed`, `Posture::factoryResetAllowed`, `Posture::isRemoteReadOnly`, `ConnMode::callerMaySwitch`, the posture commands) are thin functions that ask it.
- **The handlers** (the Companion's `handleCommand`, the repeater's, the room server's, `CommonCLI`) run only what the gate let through. Upstream commands keep their names, syntax and replies.

On a Companion with more than one app transport (USB, BLE, Wi-Fi), a command is judged by the transport it arrived on and its reply goes back to that transport only, whatever the other transports send in between; only unsolicited frames (a received message, an advert) go to every connected transport. A key exported over the cable is never written to a paired phone, and a frame from a default-PIN phone is never judged with the cable's trust.

A remote caller never inherits a local caller's privileges: a LoRa or MQTT caller is a different row from the cable, whatever it sent. A context that disagrees with itself (a remote flag that does not match the transport, an authentication that does not belong to the transport) resolves to the *untrusted* row, which refuses everything.

## Classes

| Class | Commands |
|---|---|
| `read` | `get ...`, `ver`, `board`; on a repeater or room server also `clock`, `neighbors`, `power`, `powersaving`, `region`, `region get`, `sensor get`, `sensor list`, `gps`, `stats-packets`, `stats-radio`, `stats-core` |
| `write` | everything else that changes a setting or transmits, including `set ...`, `password`, `advert`; **also the class of any command nobody registered** |
| `secret` | private-key material: `get prv.key`, `set prv.key`; the Companion frames `CMD_EXPORT_PRIVATE_KEY` and `CMD_IMPORT_PRIVATE_KEY` |
| `posture` | `set posture ...`, `get audit`, `set connectivity.mode`, `set mqtt.profile <n> manage ...` |
| `destructive` | `erase`, `poweroff`, `shutdown`, `start ota`, and on a Companion the cable-only `clock back`; the Companion frame `CMD_FACTORY_RESET` (a powered-off device needs someone on site, so no remote caller, a managing broker included, may) |
| `reboot` | `reboot` (exactly; `reboot now` is a `write`) |
| `update` | no command line: the device-interface operations `update.offer` and, signed only, `update.floor.recover` (on main, not yet in a release), and `job.confirm` and `job.cancel` of an update job ([signed updates](contract/UPDATES.md) section 5). `update.chunk` is authorised by its job's transfer token instead |

The Companion frames that are not command lines are gated by the same table: `CMD_RUN_CLI_COMMAND` counts as `read` (may this caller reach the CLI at all), `CMD_SET_DEVICE_PIN` as `write`. So does every other frame that manages the device:

- `write`: the frames that change settings (`CMD_SET_ADVERT_NAME`, `CMD_SET_ADVERT_LATLON`, `CMD_SET_RADIO_PARAMS`, `CMD_SET_RADIO_TX_POWER`, `CMD_SET_TUNING_PARAMS`, `CMD_SET_OTHER_PARAMS`, `CMD_SET_CHANNEL`, `CMD_SET_CUSTOM_VAR`, `CMD_SET_AUTOADD_CONFIG`, `CMD_SET_PATH_HASH_MODE`, `CMD_SET_DEFAULT_FLOOD_SCOPE`);
- `write`: `CMD_SET_DEVICE_TIME` after it has once set the clock since boot (the clock only moves forward, so a push ahead is not undone from the app; `clock back` undoes it, from the cable only), and `CMD_ADD_UPDATE_CONTACT` when it grants the contact a flag it does not hold: telemetry (`0x02`, `0x04`, `0x08`) or the remote CLI (`0x10`). The first time set since boot, the rest of a contact record, and taking a grant away are not gated; a contact's modification time from an untrusted caller is held at the device's clock, since the newest one sets the clock at boot;
- `write`: raw transmission (`CMD_SEND_RAW_DATA`, `CMD_SEND_RAW_PACKET`, `CMD_SEND_CONTROL_DATA`) and signing with the node key (`CMD_SIGN_START`, `CMD_SIGN_DATA`, `CMD_SIGN_FINISH`). One kind of `CMD_SEND_CONTROL_DATA`, the node-discovery request, stays open on a device that belongs to a Deployment: see [Node discovery](#node-discovery) below;
- `write`: the administration of another node under this node's identity: `CMD_SEND_BINARY_REQ`, `CMD_SEND_TXT_MSG` with a CLI text type, and `CMD_SEND_TXT_MSG` of any type to a repeater, which runs every text from an admin as a command line;
- `reboot`: `CMD_REBOOT`.

Messaging, contact handling (short of a grant) and reads are not gated, so the TCP port and a default-PIN BLE link keep serving the app's messaging. Two reads they are served carry no secret: the device info answers the BLE PIN as 0, and `CMD_GET_CHANNEL` answers a channel's secret as zeros (the name is enough to send and receive on it). A refused frame is audited as `app-frame` unless it has its own entry above. Wi-Fi and MQTT passwords are `write` commands whose *read* is answered `> wifi.pwd is write-only` by the engine, or shows only `set` / `unset`: no reply on any transport carries a secret of this kind.

Lowering protection (`set posture normal`, and any `set posture` argument that is not `hardened`) carries a *cable only* flag: whatever the class cell says, no caller but the cable or a signed request gets through. Once the device holds a Deployment record the cable is refused too, so lowering takes a signed `posture.set` ([Management authority contract](contract/AUTHORITY.md) section 9).

### Node discovery

The app's "Discover Repeaters" and "Discover Sensors" send `CMD_SEND_CONTROL_DATA` with a node-discovery request: a control type of `0x80` in the upper four bits of the first payload byte (the low four bits are the request's flags), which the device sends as one zero-hop packet. As raw transmission it is a `write` frame, so [the table](#the-table) decides it, and on a device with no Deployment record nothing changes. On a device that belongs to a Deployment, where an unsigned caller is refused every `write` ([Management authority contract](contract/AUTHORITY.md) section 9), this one request stays open:

- **Who:** the cable, and a phone paired with a PIN of the device's own. The Companion TCP port (Wi-Fi, Ethernet) and BLE with a default PIN are refused with `ERR_CODE_NOT_PERMITTED` (7) and an `app-frame` audit entry, as before. MQTT, LoRa and the Ethernet console carry no Companion frames; the rule refuses them too.
- **What:** only the discovery request. A discovery response (`0x90`) and every other control type keep the gate and are refused with 7.
- **Posture:** Normal only. In Hardened the enrolled table holds: the request is refused with 7, from a paired phone and from the cable alike.
- **Record:** an intact one. While the record is corrupt the request is refused with 7, from a paired phone and from the cable alike, as that column of the table in the [Management authority contract](contract/AUTHORITY.md) section 9 gives them nothing beyond reads, identification and `deployment.reset`.
- **How often:** at most one every 10 seconds, counted per device, not per link. A request sooner than that is answered `ERR_CODE_BAD_STATE` (4) and not sent. Each one that is sent goes through the radio's duty-cycle budget like any other transmission.

## The table

Rows are the callers; per caller the left cell is Normal and the right is Hardened (a posture byte other than Normal counts as Hardened). A dash is allowed.

| Caller (transport, authentication) | read | write | secret | posture | destructive | reboot | private | update |
|---|---|---|---|---|---|---|---|---|
| **cable** (USB / UART) | - / - | - / - | - / refused | - / - | - / - | - / - | - / - | - / - |
| **paired phone** (BLE, a PIN of the device's own) | - / - | - / - | - / refused | - / - | - / refused | - / - | - / - | refused |
| **untrusted** (the Companion TCP port, BLE with a default PIN, the Ethernet console before `login`, an unset or inconsistent context) | refused | refused | refused | refused | refused | refused | refused | refused |
| **remote admin** (LoRa login, password set) | - / - | - / refused | local only / refused | refused | local only / refused | - / - | refused | refused |
| **remote admin, default password** | refused | refused | refused | refused | refused | refused | refused | refused |
| **Ethernet admin** (repeater and room server Ethernet console, `login` with a set password) | - / off | - / off | local only / off | refused / off | local only / off | - / off | refused / off | refused / off |
| **guest** (LoRa) | refused | refused | refused | refused | refused | refused | refused | refused |
| **flagged contact** (Companion remote CLI) | - / off | limited / off | limited / off | refused / off | limited / off | - / off | refused / off | refused / off |
| **MQTT, TLS verified** | - / - | - / flag | refused | refused | refused | - / flag | - / - | refused |
| **MQTT, plain or unverified TLS** | refused | refused | refused | refused | refused | refused | refused | refused |
| **device button** | refused | refused | refused | allowed | refused | refused | refused | refused |
| **signed request** (a current member of the Deployment authority set signed it, on any transport; [Management authority contract](contract/AUTHORITY.md)) | - / - | - / - | refused | - / - | refused | - / - | - / - | - / - |

- *update*: a firmware update ([signed updates](contract/UPDATES.md)). A signed request, or the cable of a device that holds no Deployment record; once it holds one, the unsigned cable is refused too, a local unlock included, as every unsigned change is on an enrolled device ([Management authority contract](contract/AUTHORITY.md) section 9). BLE is refused even with the device's own PIN, which the device cannot tell from one a user or a build chose.
- *private*: the private telemetry streams (location, the contact and channel lists, screen frames). By design these go via the broker to the backend: the TLS-verified broker session may, with the cable, the paired phone and a signed request; no LoRa caller and not the Ethernet console.
- *limited*: a flagged contact reads and reboots only. *off*: Hardened turns the remote CLI (and the Ethernet console) off entirely, reads included.
- *flag*: allowed only when the broker profile the session runs on is flagged for management (`set mqtt.profile <n> manage on`); otherwise the request is answered `refused` with `ERR: management is off for this broker profile`.
- *local only* and *refused* are explicit replies and audit entries; `set prv.key` from the air is explained but, as it always was, not logged.
- The button reaches the connectivity-mode switch and nothing else; it is not a command line.
- "A paired phone" is only a BLE session paired with a PIN other than 0 or `123456`. BLE with a default PIN gets the same *untrusted* row as the TCP port, which is what it always did; the audit still names the transport (`ble` or `net`).

A refusal's reply text (the strings are those the individual checks always gave):

| Reason | Reply |
|---|---|
| not permitted | `ERR: not permitted` |
| flagged contact, limited | `ERR: not permitted remotely` |
| Hardened remote admin | `ERR: not permitted in hardened posture` |
| Hardened remote CLI | `ERR: remote CLI is off in hardened posture` |
| default admin password | `ERR: remote admin is off until the admin password is set on the local console` |
| key in Hardened | `ERR: key export is refused in hardened posture` / `ERR: key import is refused in hardened posture` |
| `set prv.key` from the air | `ERR: prv.key can only be set from the local console` |
| MQTT, session not verified | `ERR: management needs a TLS-verified broker` |
| MQTT, Hardened, profile not flagged | `ERR: management is off for this broker profile` |
| unsigned change on a device that belongs to a Deployment | `ERR: this device belongs to a Deployment; the change must be signed` |
| Hardened and enrolled, before the local unlock | `ERR: locked: this device needs its local unlock first` |
| Hardened on an enrolled device with no local unlock secret | `ERR: set a local unlock secret before Hardened (the device belongs to a Deployment)` |
| a Companion frame on an untrusted transport | `ERR_CODE_NOT_PERMITTED` (7) |
| a node-discovery request within 10 seconds of the last one, on a device that belongs to a Deployment | `ERR_CODE_BAD_STATE` (4) |

Every refusal is an audit entry ([Standalone security postures](STANDALONE_POSTURES.md)): the class (`remote-write`, `posture`, `audit`, `key-export`, ...) and who asked (`cable`, `ble`, `net`, `remote-admin`, `remote-cli`, `mqtt`). Two new kinds: `mqtt-session` (a request on a session that is not TLS-verified) and `mgmt-flag` (an attempt to set the management flag from a caller that may not). A refusal on a BLE link is recorded as `ble` whether the link is paired with a PIN of its own or still has a default PIN (which authenticates nobody, but is still BLE); `net` is for the TCP ports (Wi-Fi, Ethernet) and the Ethernet console. Repeats fold into one entry with a count.

## A console line, signed

A Deployment member reaches every console line with the device-interface operation `cli.run {"line": "<console line>"}`, over the Companion's USB and BLE frames, the Repeater's and Room server's console, and a verified broker session on every role that has one; not over LoRa ([managed operations](contract/OPERATIONS.md), "A console line, signed"; since v0.4.0). It is the signed path for what an operator types, beside the unsigned ones above.

- **Only a signature.** The request carries a member's signature, job id and anti-replay mark ([Management authority contract](contract/AUTHORITY.md) sections 7 and 8). Unsigned, it is refused: `signature-required` on a standalone device, `unauthenticated` on an enrolled one. The transport adds nothing and takes nothing away.
- **The table decides, line by line.** The line is classed by the registry and decided by the table's *signed request* row with the device's posture and record, by the same gate as any line, and then run by the role's own handler. So it may read, write, change the posture (lower it too, since the cable-only flag lets a signature through; raise it on an enrolled device only with a local unlock secret in the record), and nothing more.
- **Refused through it.** The `secret` class (`get prv.key`, `set prv.key`): `secret-class`. The `destructive` class (`erase`, `poweroff`, `shutdown`, `start ota`, `clock back`): `not-permitted`, as the table refuses it to a signature. A line that reboots at once (`reboot`, and on the servers any line that starts with `reboot` or `clkreboot`): `reboots`, since its answer could never leave; `device.reboot` answers first. `region load`, a multi-line mode: `multi-line`.
- **The answer.** The line's class, whether it ran (`ran`, or `unknown-command`), and the console's reply, at most 512 bytes (a longer one is cut and ends in ` [cut]`). A refused line runs nothing, and the answer's error is the reason, in the names `get mecon.cli.check` gives.
- **Audit.** Each line is recorded with its caller, the signing member and the line, with every secret argument masked (`set wifi.profile 1 pwd ***`), and read with `audit.list {"kind":"cli.run"}`. A line that ran leaves a `cli-run` entry in the audit ring, which holds no argument; a refused one leaves the gate's `refused` entry.
- **No revert.** A line runs as typed. A radio, power, duty or link change can cut the manager's own path, and nothing puts it back: `config.apply` with `confirm` is the safe path for those.

## The serial console's line length

The stock Repeater and Room server console reads at most 160 characters and echoes each one. A line that starts with `mecon> ` is the device interface's: after the prefix the rest is taken without echo, and a request envelope may be up to 4,096 bytes (the prefix and the line ending are not counted; [device interface](contract/DEVICE_INTERFACE.md)). Only such a line is that long: every other line is the stock CLI, with the stock limit. On the ESP32 Repeater and Room server with the device interface the serial receive buffer is 4,352 bytes, so a whole 4,096-byte line, its prefix and CRLF arrive without loss over a board's native USB, which delivers faster than the loop drains the default 256 bytes.

## The Ethernet console

The RAK4631 `_ethernet` builds of the Repeater and Room server listen on a TCP port (23 by default) and hand each line to the same command handler as the serial console. The serial console is the cable. The TCP port is a plain-text line protocol on a network, so it is not.

Before this was fixed the console passed its lines with sender timestamp 0, the marker for the local console, so any host that could open the port ran `get prv.key`, `set prv.key`, `erase` and posture changes. Now the console is its own caller (`T_NETCON`, in `NetConsole.h`):

- **A connection starts untrusted.** Every line is refused with `ERR: not permitted` and audited (caller `net`, the command's own kind), except `login`.
- **`login <admin password>`** turns the connection into the *Ethernet admin* row, which has the remote admin's rights: reads, writes and `reboot`, but not the private key, `erase`, `poweroff`, `shutdown`, posture or audit. Those stay on the cable. Once the device is enrolled it can only read, like a LoRa remote admin, because the password crosses the LAN in plain text. It needs Normal posture and an admin password that has been set (not the stock default, not empty); the console then runs the line as a remote admin (a non-zero sender timestamp), so the handlers' console-only commands (`set freq`, `stats-*`, `log`, `get acl`) stay closed too.
- **Wrong passwords** are answered `ERR: wrong password` and audited as `login-fail net bad-password`; the attempt itself is never stored or echoed. Five wrong attempts lock all logins for a minute, across connections (`ERR: too many failed logins, try again later`). The default password gets `ERR: the Ethernet console is off until the admin password is set on the local console` and is audited as `default-password`.
- **A login ends** with the connection (a new connection replaces the old one), with `logout`, when the posture is no longer Normal, or when the admin password is the default again.
- **Hardened** refuses the login (`ERR: the Ethernet console is off in hardened posture`) and drops a live session.
- **Lines** end at CR or LF, and hold up to 159 characters. A longer line is dropped up to its end and answered `ERR: line too long`; none of it runs, its tail included. A new connection starts with an empty line, whatever the previous one left unfinished (`helpers/LineAssembler.h`).

Why a login and not a read-only or refused console: a console that refuses everything leaves a headless repeater on a rack with no way to be configured except by walking to it, and the Ethernet builds exist to be reached over the network. A login with the admin password is the same authentication the radio uses for remote admin, so the console is held to the same row, no higher. A refusal-only console was the alternative; it is safe but throws away the feature, and the stock `eth.status` and day-to-day tuning still work after a login.

**Limit, stated plainly:** the line protocol is cleartext, so the admin password and every command can be read by anyone who can see the traffic, and a stolen password also opens remote admin over the air. Use the console only on a network you trust (a management VLAN, a point-to-point link), and keep the posture Hardened where that is not true. Management over an unauthenticated TCP port stays refused, as for the Companion's TCP server; this is the one TCP management path, and it is authenticated and Normal-only.

Not verified on a board: the simulated board runs the real mains and handlers over a loopback listener in place of the W5100S driver ([Simulated-board test harness](SIMULATION.md)); the RAK4631 builds compile (`RAK_4631_repeater_ethernet`, `RAK_4631_room_server_ethernet`), nothing more.

## MECON commands

New commands live under `mecon.` and are tried at the place where upstream calls `MainBoard::handleCommand`, ahead of a board's own override, so a board with vendor commands keeps them and no board class changes.

| Command | Class | Reply |
|---|---|---|
| `get mecon.cli.who` | read | `> transport=usb auth=cable remote=0 posture=normal principal=cable`, how the engine sees the caller (`mgmt=on` is appended for a flagged broker session) |
| `get mecon.cli.check <line>` | read | `> class=write remote-limited`: the class of `<line>` and what the table says for this caller, without running it and without an audit entry |

The diagnostic reads `get mecon.mem`, `get mecon.heaplow`, `get mecon.lasthang`, `get mecon.slowpass`, `get mecon.slowsections`, `get mecon.version` and `get mecon.boot` are also `read`; their replies are in the [CLI reference](CLI_REFERENCE.md).

## The command line over MQTT

The Companion `_wifi` and standalone builds, and the Heltec Repeater and Room server builds, with MQTT ([MQTT broker profiles](MQTT.md)) subscribe to a request topic once a broker session is up. `<node id>` is the first four bytes of the public key as 8 hex digits. (The device-interface topics use the 32-hex-digit device id instead.)

| Topic | Direction | Payload |
|---|---|---|
| `mecon/<node id>/cli/req` | broker to device | `{"id":"<correlation id>","cmd":"<command line>"}` |
| `mecon/<node id>/cli/resp` | device to broker | `{"id":"<same id>","status":"ok\|refused\|unknown\|bad-request","ok":<bool>,"reply":"<text>"}` |

- `id` is 1 to 32 characters of letters, digits, `.` `_` `:` `-`; it is echoed unchanged. `cmd` is 1 to 159 characters, with no control characters (a command line has no line breaks). Other keys are ignored; a duplicated `id` or `cmd`, a nested value, or anything that is not one JSON object is a `bad-request`, answered with an empty `id` and run as nothing.
- `status` is `ok` (the command ran), `refused` (the gate said no; `reply` is the refusal text of the table above), `unknown` (allowed, but not a command) or `bad-request`. `reply` is the command's own reply, JSON-escaped; a command's own reply is at most 159 characters, and a response that does not fit 440 bytes is cut at a character boundary and `"truncated":true` is added.
- QoS 0, not retained. **`reboot` is never answered**: the device is gone before it could reply. `poweroff` and `shutdown` are `destructive`, so a request for them is answered `refused` (`ERR: not permitted`) and the device stays up.
- A request is answered in every case, including a refusal. The device subscribes on any session; a request is **run only on a session that is TLS-verified** (the broker certificate satisfied the profile's anchor: the pinned fingerprint, or a chain to the profile's CA certificate, which for a discovery profile or an address literal is the only check, see [MQTT broker profiles](MQTT.md)). On a plain session, or TLS without an anchor, every request is answered `refused` with `ERR: management needs a TLS-verified broker` and audited.
- **Authority.** Mosquitto (or whatever broker) decides who may publish to a device's request topic; the device cannot tell publishers apart. Treat publish rights on `mecon/+/cli/req` as management rights over every device, and grant them per device with the broker's ACLs. The device's own check is the transport: the session must be TLS-verified, so the broker is the one the operator pinned.
- **Hardened.** A verified session reads. Writes and `reboot` need the profile flagged for management: `set mqtt.profile <n> manage on` (`off` clears it). The flag can be set only from a caller that may change the posture (the cable or a paired phone); a broker, however trusted, cannot flag itself. `get mqtt.profile` shows `manage=on` only when on, so a profile that does not manage lists as it always did. In Normal a verified session may manage without the flag. No session, flagged or not, runs a `secret`, `posture` or `destructive` command.
- **Retained requests.** A broker redelivers a retained message to every new subscriber, and the MQTT library does not say which messages are retained, so requests arriving in the first 1.5 s after the subscription are dropped: a retained `reboot` cannot become a reboot loop. A live request in that window gets no answer and is sent again. Publishers should not retain requests.
- **Cost.** The MQTT packet buffer is 512 bytes, or 1,600 in a build with the device interface (one request or response). A request runs on the main loop like any other command.

On hardware, a `get` answered and a `poweroff` refused over MQTT have been checked ([Hardware verified](HARDWARE_VERIFIED.md)); the rest of the ESP32 path has not. The TLS verification and the exchange are verified on the simulated board against real Mosquitto brokers.

## Memory

Current compiled sizes are in the CI memory table of each pull request. Measured when the engine was written, by compiling the Heltec V3 environments at that change and at its base (the adaptive contact memory); RAM is the static figure PlatformIO reports (data and bss):

| Environment | RAM before | RAM after | Flash before | Flash after |
|---|---|---|---|---|
| `Heltec_v3_companion_radio_standalone` | 136,300 B | 136,396 B (+96 B) | 1,857,901 B | 1,865,069 B (+7,168 B) |
| `Heltec_v3_repeater` | 63,048 B | 63,048 B (+0 B) | 1,184,085 B | 1,187,481 B (+3,396 B) |

The registry and the table are `const` data in flash. Not in the static figure: the MQTT packet buffer is 256 B larger on the heap (512 B instead of 256 B), and a request is handled on the main loop's stack (about 1 KB for the request, the reply and the response). Neither has been measured on a board.

## Adding a command

1. Add it to the handler of its role as before.
2. If its privilege is not that of a `write` (the default), add a line to the registry in `CliRegistry.h` with its class. A command that is only read-only, secret, posture, destructive or reboot needs the line; a plain setting does not.
3. If it needs a cell the table does not have, that is a change to `CliPolicy.h` and to the matrix test, nowhere else.

## Known limits

- BLE with a default PIN and the TCP port share one *untrusted* row: the table cannot grant one of them anything without granting the other.
- A remote `erase` or `get prv.key` on a repeater or room server used to fall through to an unknown-command reply and now gets `ERR: not permitted` and an audit entry. The only behavioural difference from before the engine; no test relied on the old reply.
- The sensor example reaches the same gate through the common CLI. It had no front door before, so Hardened now applies its remote read-only rule there too. From v0.3.0 it also refuses remote admin while its admin password is the stock default or empty, until one is set on the local console (a design decision of 2026-11-08); the simulator covers that. The sensor role is not verified on hardware.
- No rate limit on requests. A flood of refused requests folds into one audit entry but each is answered.
