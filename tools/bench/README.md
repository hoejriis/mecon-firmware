# Bench Companion client over BLE (Issue #679)

A MeshCore Companion client for a Linux bench host with BlueZ. It takes the protocol parts of three Bluetooth checks off a
person's sitting: what the device sends and receives over the native Companion protocol. What the stock phone app shows
(screens, notifications, threads) stays a short look by a person.

| File | What |
|---|---|
| `meshcore_companion.py` | transport-agnostic Companion protocol: `open()`, `sync_messages()`, `send_dm()`, `send_channel()`, pushes, interface frames and events. `sim/harness.py` decodes messages with the same `parse_message()` |
| `ble_transport.py` | `bleak` transport (Nordic UART service) and the PIN pairing helper |
| `companion_checks.py` | the three assertions, each one `PASS`/`FAIL` line plus evidence |
| `flash_app_private_radio.py` | writes a released app image over an ESP32 bench board without letting it boot on the public radio preset: checks the MAC, saves the private radio first and refuses to write unless it reads back, then checks the radio again right after boot and sets it back at once if it is not private (see its docstring) |

## Framing

Over BLE a Companion frame is exactly one GATT write (to RX, `6e400002-...`) or one notification (from TX, `6e400003-...`) of
the service `6e400001-b5a3-f393-e0a9-e50e24dcca9e`. There is no length prefix and no `<`/`>` marker; USB has both. A frame is
at most 176 bytes.

## Setup

```sh
sudo apt install bluez                      # a Linux host with a BlueZ adapter
python3 -m venv .venv && .venv/bin/pip install bleak
```

The bench Companion first needs a **fixed PIN** (a display build with no PIN set shows a random passkey on each boot, so there
would be nothing to enter). Set it by the device's signed configuration, then put it in a file only you can read:

```sh
install -m 600 /dev/null ~/bench-ble-pin && $EDITOR ~/bench-ble-pin     # 1 to 6 digits, nothing else
```

### Pairing (once per device)

The Companion's characteristics need an encrypted, authenticated link, so the central enters the PIN. `bleak` cannot do that:
BlueZ asks a registered agent for the passkey and `bleak` registers none. Pair once with BlueZ, then `bleak` connects over the
stored bond with no passkey.

```sh
.venv/bin/python -c "import sys; sys.path.insert(0,'tools/bench'); import ble_transport as b; print(b.pair_with_bluetoothctl(sys.argv[1], sys.argv[2]))" AA:BB:CC:DD:EE:FF ~/bench-ble-pin
```

That drives `bluetoothctl` (`agent KeyboardOnly`, `pair`, `trust`) and writes the PIN from the file to its standard input; nothing
it prints is shown. If it prints `False`, pair by hand and type the PIN when asked:

```sh
bluetoothctl
[bluetooth]# agent KeyboardOnly
[bluetooth]# default-agent
[bluetooth]# scan on          # until the device appears
[bluetooth]# pair AA:BB:CC:DD:EE:FF      # "Enter passkey": the PIN
[bluetooth]# trust AA:BB:CC:DD:EE:FF
```

Only one central can hold the device: close the phone's app first, or the device does not advertise. A device whose bond was
cleared or whose PIN changed needs `bluetoothctl remove <address>` and a new pairing.

The pairing helper has paired a Heltec V3 Companion from a Raspberry Pi's built-in controller.

**A link that drops at once.** If `pair` (or a `bleak` connect) fails with `org.bluez.Error.ConnectionAttemptFailed`, and
`btmon` shows the LE connection completing and then `Disconnect Complete` with reason 0x3e (Connection Failed to be
Established) before any pairing message, the central's controller has stopped holding links. On a Raspberry Pi's built-in
controller neither `bluetoothctl power off`/`on` nor restarting `bluetoothd` cleared it; reloading the controller's firmware
did, with no reboot:

```sh
echo serial0-0 | sudo tee /sys/bus/serial/drivers/hci_uart_bcm/unbind
sleep 3
echo serial0-0 | sudo tee /sys/bus/serial/drivers/hci_uart_bcm/bind
bluetoothctl power on
```

Clearing the device's bonds does not help with this: it is the central's fault, not a bond mismatch.

## The checks

Connect by advertised name (`--name`) or BlueZ address (`--address`). Each command exits 0 on PASS.

```sh
# 1. Delegated receive identities. The run's manager has just sent one DM to each delegate.
.venv/bin/python tools/bench/companion_checks.py --name <companion> delegates \
    --sender-prefix <12 hex> --sender-name <name as stored> --plain-text <t1> --channel-text <t2> --slot <n>
# 2. Management-channel ping: `ping`, `ping <name>`, then a second `ping` that must get no reply.
.venv/bin/python tools/bench/companion_checks.py --name <companion> ping --slot <n> --name <a device> --expect <a device> --expect <another>
# 3. DM outcome and ACK, with N interface streams subscribed on the held link.
.venv/bin/python tools/bench/companion_checks.py --name <companion> dm-ack --to <contact key prefix> --streams 12
```

1. `delegates` needs the no-channel delegate's DM as a contact message from the sender, the channel-bound delegate's DM as a
   channel message `sender: text` on the slot, and a channel text sent into that slot answered `RESP_CODE_ERR` with
   `ERR_CODE_NOT_PERMITTED` (7). **That last step sends a text.** It is sent only after the slot has shown a delegate message,
   and a delegate-bound slot never transmits it; on a slot that is not delegate-bound it would go on the air. `--no-refusal-check` skips it.
2. `ping` expects one `<name>: pong <version> up ... ok` reply per `--expect` device within `--collect-s` (default 35 s: a
   broadcast reply waits a random 0 to 30 s), then one reply to `ping <name>`, then no reply to a second broadcast inside 5
   minutes of the first. The attached Companion's own reply cannot be seen on its own link. `--no-repeat` skips the second broadcast.
3. `dm-ack` resolves the recipient from the contact list, subscribes `--streams` streams (read-class streams first; ones the
   link may not read are skipped and listed), sends the DM with the interface `message.send`, and records the send answer,
   `PUSH_CODE_SEND_CONFIRMED` (its ACK must match the send's) and the `message` events. PASS needs `transmitted` and `acked`.
   `--native` sends with `CMD_SEND_TXT_MSG` and records `RESP_CODE_SENT` instead; a native send raises no `message` events.

## LoRa manager (`lora_manage.py`)

Sends signed management requests over LoRa to a target Repeater, Room server or Companion (docs/contract/LORA_MANAGEMENT.md),
through a Companion on USB that acts as the manager's radio. Signing uses the committed public test authority
(`test/fixtures/deployment_authority_public_v1.json`), so the target must be enrolled under it.

    python3 tools/bench/lora_manage.py --port P [--dtr] --target <node key hex> [--slot N] [--xid N] \
        (--signed-json '{"op":"config.get","args":{"keys":["name"]},"job":7}' | --unsigned-json '<op json>') [--timeout S]
    python3 tools/bench/lora_manage.py --port P [--dtr] --target <node key hex> check [--target-port Q [--target-dtr]]

- One JSON line per result: op, status, error code, xid, elapsed seconds, frame count. `--show-result` adds the result with any
  field named like a secret, key, psk, pwd, pass, pin or ssid masked. `--slot` sends on the management channel; `--xid` resends
  under that number. A busy answer for duty is retried (bounded); other answers are returned as they are.
- `check` runs: signed `config.apply` point to point and read back; the same bytes again return the stored result; an unsigned
  request is refused; a signed change over the management channel; `report.now` and its signature; `standing.put` and
  `standing.remove`; then signed `deployment.reset`. It prints PASS or FAIL per step and `N of M`. With `--target-port` the tool
  also puts a channel on both radios from a key made at run time (`os.urandom`, never printed), binds it, enrols the target
  first and unenrols it last, over USB (channel setup and `deployment.reset` are not offered over LoRa). Without it, the channel
  steps need `--slot` for a channel already set up, and the reset is skipped. `--target-slot` (a Companion target: 1) and
  `--mgr-slot` pick the slots. `--target-console` makes the target link a Repeater or Room server `mecon> ` console (one management slot, slot 0).
- Safety: the manager's radio must read back 868.3 MHz, 125 kHz, SF10, CR5 (`radio_guard.TEST_RADIO`) before and at every send,
  or the tool refuses; it never changes the radio itself. Ports open through `tools/serial_lines.py` (a Heltec V3 is not reset);
  `--dtr` is for an nRF52 board. Nothing sends a firmware image.
- Tests: `python3 -m pytest tools/tests/test_lora_manage.py` runs the guard, reply matching, retry, masking and the check
  counting against a fake Companion and target. A real radio and the real firmware's timing are only shown on hardware.

## Radio rules

These commands transmit.

- Bench channels and bench contacts only. Never a public channel, never a hashtag channel, never an address you do not own.
- Never a public preset. Every script that transmits (these checks, `scoped_flood.py`, `tools/mecon_reportnow_hw.py`) calls
  `radio_guard.py` first and refuses to send when the board's frequency is within 150 kHz of a public MeshCore preset, or cannot
  be read. The guard compares whole kHz: a board stores its frequency as a float, so 869.618 reads back as 869.6179809 and a text
  match would miss it. Set a private band before such a run (`radio_guard.TEST_RADIO`, 868.3 MHz, 125 kHz, SF10, CR5), and
  put the board's own setting back after it. `tools/tests/test_radio_guard.py` fails if a transmitting script stops calling it.
- User pace: one run of one check at a time, and about 5 messages per radio per hour. `ping` alone sends 3 and draws replies from
  every device on the channel; do not repeat it within the hour. Duty cycle is the hard limit.
- Nothing here sends a firmware image over LoRa.
- Evidence contains names, key prefixes and counts only; the PIN is read from its file and never printed.

## Tests

`python3 -m pytest tools/tests/test_meshcore_companion.py` runs the protocol layer and the three assertions against a fake
device on a virtual clock (their PASS and FAIL logic, the framing, the helpers). It needs neither bleak nor a radio. What it
cannot show, and hardware validation must: BlueZ pairing, GATT writes and notifications, MTU, and the real firmware's timing.
