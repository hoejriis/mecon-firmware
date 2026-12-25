# Device UI: screens and button gestures

What the on-device display shows and how the button drives it, for the Companion, Repeater and Room server, with what is **stock MeshCore** and what **this firmware changed**. Written for people using the firmware and for developers of other projects reading or porting the code.

> **Where the pictures come from.** Every screen below marked *captured* is the text the real `ui-new` code drew on the **simulated board** ([Simulated-board test harness](SIMULATION.md)), drawn into a 21-column by 8-row character grid from the x/y coordinates the display driver was given (one column is 6 px, one row is 8 px, as on the 128x64 OLED). **They are text renderings, not photographs.** Graphics (battery icon, page dots, the Bluetooth/advert/power icons, the popup frame) are not recorded by the simulator and are not drawn, except that an alert popup is drawn as a box. Hardware photos will follow after hardware verification. Until then, **nothing here has been seen on a real OLED**, and the real font may break lines slightly differently.
>
> The captures are regenerated, and checked for drift, by `sim/tests/test_ui_captures.py` (see [Regenerating the captures](#regenerating-the-captures)).

## Which builds have which UI

| UI code | Used by | Display | Notes |
|---|---|---|---|
| `src/helpers/ui/companion-new` | Companion builds for boards with a 128x64 OLED or TFT, including every Heltec V3 and V4 Companion env (`_usb`, `_ble`, `_wifi`, `_standalone`) | multi-page home screen, message preview, alerts | the UI this document describes in detail |
| `src/helpers/ui/companion-orig` | older and smaller-screen boards (for example Wio E5 mini, RAK3112, T1000-E, Thinknode M3/M4/M7, Xiao nRF52) | one home screen, message preview, one-line alerts | stock, plus the [screen privacy](#screen-privacy) rules |
| `src/helpers/ui/companion-tiny` | the T-Echo card | small-display (U8g2) screens with a scrolling status bar; same pages and gestures as `ui-new` minus the Bluetooth-skip, Wi-Fi line and connectivity additions (pages: home, recent, radio, Bluetooth, advert, GPS, sensors, hibernate) | stock, plus the [screen privacy](#screen-privacy) rules |
| none | Companion builds on boards without a display (`DISPLAY_CLASS` not defined) | nothing | the device is driven by the phone app, USB or the CLI; the button, where there is one, still handles the first-8-seconds rescue |
| `src/helpers/ui/server` (Repeater) | Repeater on boards with a display | the [boot splash](#boot-splash), then the [front page](#front-page) and the stock radio page | splash, front page and page dots |
| `src/helpers/ui/server` (Room server, Sensor) | Room server, Sensor on boards with a display | boot splash, then node name and radio settings | stock, unchanged. Since MeshCore 1.19.0 the three roles share this code; only the Repeater gives it the front page |

Below, `ui-new`, `ui-orig` and `ui-tiny` name the three Companion UIs, which MeshCore 1.19.0 moved from `examples/companion_radio/` to `src/helpers/ui/` (`companion-new`, `companion-orig`, `companion-tiny`).

**What this firmware changed:**
- **In every Companion UI (`ui-new`, `ui-orig`, `ui-tiny`) and every env:** the [screen privacy](#screen-privacy) rules, which apply in both postures.
- **In `ui-new`, only when the build defines `ENABLE_CONNMODE`:** the connectivity page and a status line. Today that means the two **standalone Companion** envs (`Heltec_v3_companion_radio_standalone`, `heltec_v4_companion_radio_standalone`).

Apart from those, every `ui-new` env (`_usb`, `_ble`, `_wifi`) draws the stock screens. The [front page](#front-page) is new on the Companion and the Repeater. The Room server and Sensor screens are unchanged. See [Connectivity mode](CONNECTIVITY_MODE.md) for the feature and [Standalone security postures](STANDALONE_POSTURES.md) for the posture it displays.

## The button

The Heltec V3 and V4 have one user button, and everything is driven by gestures on it. Boards with a joystick, rotary encoder or extra buttons map the same actions onto those; the table is for the single-button case, which is what the simulator replays.

| Gesture | `ui-new` single-button boards (stock, unchanged here) | `ui-orig` (stock) |
|---|---|---|
| **Click** | If the display is off: turn it on and nothing else. Otherwise: next home page; on the message preview, next unread message | wake the display; dismisses a message preview |
| **Double click** | previous home page | send an advert ("Advert sent!" / "Advert failed..") |
| **Triple click** | toggle the buzzer, on boards that have one ("Buzzer: OFF" / "Buzzer: ON"; saved) | toggle the buzzer (or cycle buzz/vibe modes on boards with a haptic driver) |
| **Quadruple click** | not used | toggle GPS ("GPS: Enabled" / "GPS: Disabled") |
| **Long press** (threshold set by the board's button object, about a second) | the page's action: toggle Bluetooth, send advert, toggle GPS, send a repeater discovery, hibernate; **on the connectivity page, arm or confirm the mode switch (new)**. On the message preview: clear all unread | after the first 8 s: power off |
| **Long press in the first 8 seconds after the UI starts** | **opens the CLI rescue console instead of any page action** (`enterCLIRescue`). The press is consumed. Stock behaviour, unchanged | same, stock |

The display turns itself off after 15 s without input (board settings may change this; a board on USB power can be set to keep it on). A click on a dark display only wakes it. (A double or triple click also wakes it, and then acts.)

**Stock versus new for gestures:** nothing about click, double click, triple click or the 8-second rescue changed. The one addition is that the long press, which already meant "do this page's action" on the Bluetooth, Advert, GPS, Discovery and Hibernate pages, now also means "arm the mode switch" on the new connectivity page, and a second long press confirms. That is why the 8-second rule matters in practice: a long press shortly after boot goes to the rescue console, not to the connectivity page.

## Companion home pages, in order

Page order is fixed by the build. The device starts on the front page. Click goes forward, double click goes back, both wrap around. On the simulated standalone board the order was recorded by clicking through (graphics-only pages are only a label and an icon):

```text
front -> home -> recent -> radio -> bluetooth -> connectivity -> advert -> discovery -> hibernate -> (back to front)
```
```text
front -> home -> recent -> radio -> connectivity -> advert -> discovery -> hibernate -> (back to front)
```

| # | Page | Stock `ui-new` | This firmware |
|---|---|---|---|
| 0 | **Front** | does not exist | **new**, and the page the device starts on: [the front page](#front-page) |
| 1 | **Home** | node name, battery, unread message count (large `MSG: n` on builds without Wi-Fi, small `Unread Msg: n` on Wi-Fi builds), on Wi-Fi builds the line `IP: a.b.c.d`; `< Connected >` while a phone, USB host or TCP client is attached, otherwise the BLE pairing `Pin:nnnnnn` | the pairing PIN shows until a phone connects over BLE; a USB host or TCP client no longer hides it (stock hid it for good on builds with USB and BLE, since the USB interface always reports itself connected). On standalone builds the IP line becomes the **status line** (mode, Wi-Fi address or PIN class); the pairing PIN is not drawn in Wi-Fi mode |
| 2 | **Recent adverts** ("Recent adverts" alert on entry) | up to 4 recently heard nodes, with the age of each (`12s`, `4m`, `2h`) | unchanged |
| 3 | **Radio** | frequency, spreading factor, bandwidth, coding rate, TX power, noise floor | unchanged |
| 4 | **Bluetooth** | on/off icon; long press toggles BLE | unchanged in BLE mode; **skipped entirely in Wi-Fi mode** (there is no BLE stack to toggle) |
| 5 | **Connectivity** | does not exist | **new**: mode, PIN class, phone, Wi-Fi, IP, MQTT, and the mode switch |
| 6 | **Advert** | icon; long press sends an advert ("Advert sent!") | unchanged |
| 7 | **GPS** (boards with GPS) | on/off, fix, satellites, position, altitude; long press toggles | unchanged |
| 8 | **Sensors** (boards that define it) | scrolling sensor values | unchanged |
| 9 | **Repeater discovery** ("Repeater disc" alert on entry) | long press sends a discovery request; nearby repeaters are listed with SNR | unchanged |
| 10 | **Hibernate** | long press: "hibernating..." then power off | unchanged |

A new message interrupts any page and shows the **message preview**: `Unread: n` and the age, the sender or channel with its hop count (`(2) Name:`; `(D)` for direct), then the wrapped text. Click shows the next older unread message, long press clears the queue. Unchanged.

### Notifications: direct messages and favourite channels

The screen and the buzzer announce a **direct message** always, and a **channel message** only when its slot is marked **favourite**. A channel message on any other slot is received, stored and queued for the app exactly the same (the app's push tickle and message sync, forwarding and MQTT publishing do not change); only the message preview, the display wake-up, the buzzer and the vibration are left out, so a quiet channel adds nothing to the screen. The unread count the screen shows is the app queue's size, which still counts every message.

Every slot starts off, the public channel included. Mark one with `set channel.favourite <slot> on` (`get channel.favourites` lists them) or `favourite` on the device interface's `channel.put`. The mark is saved with the channel table. Writing the same channel to its slot again (`channel.put` or the app's `CMD_SET_CHANNEL` with the same secret) keeps the mark, so an app that re-writes its channels does not clear favourites; a slot that gets a different channel, is removed, or is reset (`device.reset channels`) loses it, and `channel.put` with `favourite` set explicitly always wins. The management channel's slot follows the same rule, except that a key rotation (and its revert) keeps the mark, since it is the same channel with a new key; unbinding with removal clears it. The app's own frames have no field for it.

The Wio-E5 mini Companion (a 256 KB STM32WL board with no screen or buzzer) leaves the mark, its CLI lines and the gate out to fit its flash; it behaves as before. Every other build has them.

**Difference from stock MeshCore:** stock notifies for every channel message. Earlier MECON Companion firmware notified only for favourites, and this restores that.

### Stock pages, captured

These are the same stock pages as on any MeshCore `ui-new` build; they are captured here so the other pictures have context.

```text
+---------------------+
|ExampleNode          |
|                     |
|FQ: 869.618   SF: 8  |
|BW: 62.50     CR: 5  |
|                     |
|TX: 20dBm            |
|Noise floor: -110    |
|                     |
+---------------------+
```
```text
+---------------------+
|ExampleNode          |
|                     |
|                     |
|                     |
|  No recent adverts  |
|                     |
|                     |
|                     |
+---------------------+
```
```text
+---------------------+
|ExampleNode          |
|                     |
|                     |
|                     |
|                     |
|                     |
|  toggle: long press |
|                     |
+---------------------+
```
```text
+---------------------+
|ExampleNode          |
|                     |
|                     |
|                     |
|                     |
|                     |
|  advert: long press |
|                     |
+---------------------+
```
```text
+---------------------+
|ExampleNode          |
|                     |
|                     |
|                     |
|                     |
|                     |
| discover: long press|
|                     |
+---------------------+
```
```text
+---------------------+
|ExampleNode          |
|                     |
|                     |
|                     |
|                     |
|                     |
| hibernate:long press|
|                     |
+---------------------+
```

## New and changed screens

### Boot splash

**Changed, on the Companion (`ui-new`) and the Repeater.** For 4 s after boot, both show the same screen (`src/helpers/ui/MeconSplash.h`): the MeshContinuum mark (32 px, rendered from the brand's one-colour mark) and wordmark, a rule, `https://mecon.cloud/`, `MECON` with this firmware's version and `MeshCore` with the upstream version it is built on (from `v1.18.0-mecon.0.3.7`: `MECON 0.3.7`, `MeshCore 1.18.0`). It names no role and no posture. Stock showed the MeshCore logo, `https://meshcore.io`, the version and the build date. The Repeater's power-off screen keeps the stock logo.

![The boot splash at 128x64, shown 8 times larger](ui/splash_8x.png)

*(Rendered by `tools/splash_preview.py` from the same geometry and the display's 6x8 font; the versions are examples.)*

### Front page

**New, on the Companion (`ui-new`) and the Repeater.** Below the stock header (the node name, the battery, the page dots) come five rows of measured state, the same on both roles (`src/helpers/ui/FrontPage.h`):

1. the posture and the role: `Normal Companion`, `Hardened Repeater`;
2. `Last LoRa:` and how long ago the last LoRa packet was **received** (`10 sec ago`, `2 min ago`, `5 h ago`, `3 days ago`), or `never` since boot. A packet this node sent, and traffic over MQTT, BLE or USB, do not count;
3. the mode: `Mode: WiFi`, `Mode: BLE`, or `Mode: USB` on a build or setting with neither;
4. the link, with no label when it is up: the joined network's name in Wi-Fi mode, `Connected via BLE` while a phone holds the BLE link, `Connected via USB` while a host talks on the cable; otherwise `WiFi not connected`, `BLE not connected` or `USB not connected`;
5. the broker of this device's own MQTT session, with no label (its host, or its address when the profile names none), or `MQTT not connected` on a build with MQTT. A build without MQTT, and the Repeater in USB mode, leave the row empty: no broker session is possible, so the row never claims a missing broker. A Reader's broker session is never shown as the device's.

A row holds 21 characters; a longer name keeps its first 19 and ends `..`, never splitting a character. On the Repeater, "Connected via USB" means a host has sent the console a byte since boot and is still on the cable: where the USB core reports whether a host has the port open (nRF52), that line state decides, however quiet the host is; elsewhere the console must have received a byte within the last 15 minutes, longer than the Connector's 10-minute poll. A host that has not spoken since boot is never claimed. *(On `main`, not yet in a release: before this the window was 60 seconds, and the last row read `MQTT not connected` on every build.)*

The Companion's stock pages follow it, unchanged, so the stock home page with the unread count and the BLE pairing PIN is one click away. The Repeater has two pages: this one, and the stock radio page.

```text
+---------------------+
|ExampleNode          |
|                     |
|Normal Companion     |
|Last LoRa: never     |
|Mode: BLE            |
|BLE not connected    |
|MQTT not connected   |
|                     |
+---------------------+
```

```text
+---------------------+
|ExampleNode          |
|                     |
|Normal Companion     |
|Last LoRa: never     |
|Mode: WiFi           |
|ExNet                |
|MQTT not connected   |
|                     |
+---------------------+
```

*(Captured on the simulated standalone Companion: in BLE mode before a phone connects, and in Wi-Fi mode joined to `ExNet` with no broker profile. Nothing was received over LoRa in either run.)*

### Home page status line

On a standalone build the home page shows one line at y=32 that says how the phone or the network reaches the device. **Stock** drew `IP: a.b.c.d` there on Wi-Fi builds and nothing on BLE-only builds. **Changed:**

| State | Line | Colour |
|---|---|---|
| BLE mode, per-device PIN | `BLE` | normal |
| BLE mode, default PIN (0 or 123456) | `BLE (default PIN!)` | warning |
| Wi-Fi mode, connected | `Wi-Fi <address>` | normal |
| Wi-Fi mode, not connected | `Wi-Fi: <state>` (for example `Wi-Fi: backoff`) or `Wi-Fi: off` | normal |
| Wi-Fi mode, no profile | `Wi-Fi: no profile` | normal |
| heap low ([Heap floor](CONNECTIVITY_MODE.md#heap-floor)) | the line above, then ` LOW MEM` when both fit the 21 columns (`BLE LOW MEM`), else `LOW MEM` alone | warning |

BLE mode, per-device PIN (*captured*): the pairing PIN shows until a phone connects over BLE, also while USB is attached:

```text
+---------------------+
|ExampleNode          |
|                     |
|    Unread Msg: 0    |
|                     |
|         BLE         |
| P i n : 8 9 4 8 8 1 |
|                     |
|                     |
+---------------------+
```

BLE mode while the largest free heap block is below the floor (*captured*, the simulator's heap lowered by the test):

```text
+---------------------+
|ExampleNode          |
|                     |
|    Unread Msg: 0    |
|                     |
|     BLE LOW MEM     |
| P i n : 8 9 4 8 8 1 |
|                     |
|                     |
+---------------------+
```

BLE mode, default PIN, the warning case:

```text
+---------------------+
|ExampleNode          |
|                     |
|    Unread Msg: 0    |
|                     |
|  BLE (default PIN!) |
| P i n : 1 2 3 4 5 6 |
|                     |
|                     |
+---------------------+
```

Wi-Fi mode, connected (*captured*), and with no profile:

```text
+---------------------+
|ExampleNode          |
|                     |
|    Unread Msg: 0    |
|                     |
|   Wi-Fi 192.0.2.10  |
|    < Connected >    |
|                     |
|                     |
+---------------------+
```
```text
+---------------------+
|ExampleNode          |
|                     |
|    Unread Msg: 0    |
|                     |
|  Wi-Fi: no profile  |
|    < Connected >    |
|                     |
|                     |
+---------------------+
```

**BLE pairing PIN on the home page.** In BLE mode the firmware draws `Pin:nnnnnn` in the warning colour (size 2, or size 1 on builds with a clock) until a phone connects over BLE, then `< Connected >`. That is how a user pairs a phone. Two conditions differ from stock: only the BLE link decides (**changed**: stock showed `< Connected >` whenever any interface was connected, and the USB interface always reports itself connected, so a build with USB and BLE never showed its PIN), and it is **not drawn in Wi-Fi mode** (**changed**: the stock condition gained "and the mode is BLE"). Captured above. A PIN with none stored is a random six-digit number drawn at each start and not saved, shown only here (a PIN a user set is stored and stays the same); the connectivity page below never shows digits.

### Connectivity page

A four-line status page and the mode switch. Layout: lines at y=19, 28, 37, 46 (a line is 21 characters, longer text is cut with `...`), and a hint at y=55.

BLE mode, Normal posture, per-device PIN, no phone (*captured*):

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: BLE, Normal    |
|Pin: per-device      |
|Phone: not connected |
|Wi-Fi, MQTT: off     |
| to Wi-Fi: long press|
|                     |
+---------------------+
```

| Line | BLE mode | Wi-Fi mode |
|---|---|---|
| 1 | `Mode: BLE, Normal` or `Mode: BLE, Hardened` | `Mode: Wi-Fi, Normal` or `Mode: Wi-Fi, Hardened` |
| 2 | `Pin: per-device` or `Pin: DEFAULT (unsafe)` (warning) | the network name (SSID) alone when connected; `Wi-Fi: <state>` while scanning or joining; `Wi-Fi: no profile` or `Wi-Fi: off` |
| 3 | `Phone: connected` or `Phone: not connected` | `IP: <address>` or `IP: -` |
| 4 | `Wi-Fi, MQTT: off` | `MQTT<n> plain`, `MQTT<n> TLS verified`, `MQTT<n> TLS UNVERIFIED` (warning), or `MQTT: <state>`, `MQTT: no profile`, `MQTT: off` |

The bottom hint is `to Wi-Fi: long press` in BLE mode and `to BLE: long press` in Wi-Fi mode (`press Enter` on boards with a joystick or rotary input).

**Posture.** Line 1 names the security posture ([Standalone security postures](STANDALONE_POSTURES.md)); the page redraws when it changes.

```text
+---------------------+
|[H] ExampleNode      |
|                     |
|Mode: BLE, Hardened  |
|Pin: per-device      |
|Phone: not connected |
|Wi-Fi, MQTT: off     |
| to Wi-Fi: long press|
|                     |
+---------------------+
```

**Default PIN.** A default PIN is a warning, never a credential: the page says `DEFAULT (unsafe)` and has no field that could hold the digits.

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: BLE, Normal    |
|Pin: DEFAULT (unsafe)|
|Phone: not connected |
|Wi-Fi, MQTT: off     |
| to Wi-Fi: long press|
|                     |
+---------------------+
```

**Phone connected** (the BLE interface here is a stub that the test tells a phone is connected; the screen logic is real, BLE is not, see [What was not reachable](#what-was-not-reachable-in-the-simulator)):

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: BLE, Normal    |
|Pin: per-device      |
|Phone: connected     |
|Wi-Fi, MQTT: off     |
| to Wi-Fi: long press|
|                     |
+---------------------+
```

#### Wi-Fi mode

Connected, no MQTT profile:

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: Wi-Fi, Normal  |
|ExNet                |
|IP: 192.0.2.10       |
|MQTT: no profile     |
|  to BLE: long press |
|                     |
+---------------------+
```

The line is 21 characters wide. A longer network name is cut with `...` on its own line, and never runs onto the next one:

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: Wi-Fi, Normal  |
|ExampleNetwork-Ups...|
|IP: 192.0.2.10       |
|MQTT: no profile     |
|  to BLE: long press |
|                     |
+---------------------+
```

Link lost (the controller is retrying; the address is dropped):

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: Wi-Fi, Normal  |
|Wi-Fi: backoff       |
|IP: -                |
|MQTT: no profile     |
|  to BLE: long press |
|                     |
+---------------------+
```

No profile configured (USB is then the only transport; the button switches back):

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: Wi-Fi, Normal  |
|Wi-Fi: no profile    |
|IP: -                |
|MQTT: no profile     |
|  to BLE: long press |
|                     |
+---------------------+
```

Hardened with no MQTT profile that Hardened permits: Wi-Fi is not started at all ([MQTT broker profiles](MQTT.md)):

```text
+---------------------+
|[H] ExampleNode      |
|                     |
|Mode: Wi-Fi, Hardened|
|Wi-Fi: off           |
|IP: -                |
|MQTT: no profile     |
|  to BLE: long press |
|                     |
+---------------------+
```

#### MQTT line

Plain TCP session to broker profile 0:

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: Wi-Fi, Normal  |
|ExNet                |
|IP: 192.0.2.10       |
|MQTT0 plain          |
|  to BLE: long press |
|                     |
+---------------------+
```

TLS with the broker certificate verified against the pinned fingerprint:

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: Wi-Fi, Normal  |
|ExNet                |
|IP: 192.0.2.10       |
|MQTT0 TLS verified   |
|  to BLE: long press |
|                     |
+---------------------+
```

TLS with no pinned anchor: encrypted but not verified, drawn as a warning and never called "verified":

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: Wi-Fi, Normal  |
|ExNet                |
|IP: 192.0.2.10       |
|MQTT0 TLS UNVERIFIED |
|  to BLE: long press |
|                     |
+---------------------+
```

No session yet (the controller state is shown instead; here the broker is unreachable and the controller is backing off):

```text
+---------------------+
|ExampleNode          |
|                     |
|Mode: Wi-Fi, Normal  |
|ExNet                |
|IP: 192.0.2.10       |
|MQTT: backoff        |
|  to BLE: long press |
|                     |
+---------------------+
```

### Mode-switch confirmation and alerts

On the connectivity page a **long press** arms the switch. The page is replaced by a confirmation that waits 10 s:

```text
+---------------------+
|ExampleNode          |
|                     |
|   Switch to Wi-Fi?  |
|                     |
|   Device restarts   |
|   yes: long press   |
|      no: click      |
|                     |
+---------------------+
```

In Wi-Fi mode the same screen asks `Switch to BLE?`:

```text
+---------------------+
|ExampleNode          |
|                     |
|    Switch to BLE?   |
|                     |
|   Device restarts   |
|   yes: long press   |
|      no: click      |
|                     |
+---------------------+
```

- A **second long press** within 10 s confirms: the new mode is saved, the audit entry is written, the alert **`Restarting...`** shows for 3 s and the device restarts about 1.5 s later.
- A **click**, a **double click** or the **10 s timeout** cancels and changes nothing. A click or double click shows the alert **`Cancelled`** for 0.8 s. A timeout cancels silently.
- If the mode cannot be changed the alert is **`Not changed`**.
- Leaving the connectivity page also disarms.

Alerts are drawn as a box over the current page (the popup is drawn at y=21 to y=42, text centred). Captured:

```text
+---------------------+
|ExampleNode          |
|                     |
| +-----------------+ |
| |    Cancelled    | |
| |                 | |
| +-----------------+ |
| to Wi-Fi: long press|
|                     |
+---------------------+
```
```text
+---------------------+
|ExampleNode          |
|                     |
| +-----------------+ |
| |  Restarting...  | |
| |                 | |
| +-----------------+ |
|  to BLE: long press |
|                     |
+---------------------+
```

Note the page behind `Restarting...`: the mode has already been saved, so the hint under the popup already names the other mode (`to BLE`), a faithful picture of the device a moment before it reboots.

The switch works in both postures, because it needs physical possession of the device, and is audited. A remote caller cannot trigger it (see [Connectivity mode](CONNECTIVITY_MODE.md)).

### Other alerts

Stock alerts, unchanged: `Recent adverts`, `Repeater disc`, `Advert sent!`, `Advert failed..`, `GPS: Enabled`, `GPS: Disabled`, `Buzzer: ON`, `Buzzer: OFF`. Boards that auto-shut-down on a low battery draw `Low Battery.` / `Shutting Down!` (stock).

## What `ui-new` changed, line by line

For developers porting or auditing: the fork's change to `ui-new/UITask.cpp` is one commit. All of it is under `#ifdef ENABLE_CONNMODE` except the two lines it replaced:

- stock `#ifdef ENABLE_WIFI_INTERFACE ... IP: a.b.c.d` on the home page is now the `#elif` branch, used only when `ENABLE_CONNMODE` is not defined;
- stock `} else if (the_mesh.getBLEPin() != 0) {` (draw the PIN) gained `&& mode == BLE` under `ENABLE_CONNMODE`;
- new `CONNECTIVITY` page in the `HomePage` enum, its render branch, its confirmation state (`_sw_confirm`, 10 s), and the `KEY_ENTER` handling that arms and confirms;
- the Bluetooth page is skipped by the next/previous-page code when the mode is not BLE;
- `ConnStatusScreen.h` reads the live Wi-Fi, MQTT and BLE state into `ConnMode::ConnStatus`, and `src/helpers/connmode/ConnStatus.h` turns that into the text above.

## Screen privacy

What a Companion's own screen shows depends on the posture ([Standalone security postures](STANDALONE_POSTURES.md)). One header, `src/helpers/DisplayPrivacy.h`, holds the rules, and all three Companion UIs ask it **when they draw, not when a message arrives**. The posture can change while the device runs, so a preview captured in Normal is hidden once the device is Hardened.

| | Normal | Hardened |
|---|---|---|
| Message text (preview) | shown | `message received` |
| Sender or channel name (preview header) | shown | `-` |
| Recent-advert names | shown | `-` (the age column stays) |
| Discovered-node names (`ui-new`) | shown | public-key prefix in hex |
| BLE pairing PIN (home page) | while BLE advertises: BLE is on and nobody is connected | the same, and only for a chosen PIN; with the default PIN BLE does not start, so no PIN is drawn |
| Posture marker | none | `[H] ` before the node name in the title (`ui-tiny`: in the status bar) |
| Own node name, battery, radio settings, counters, own GPS position | shown | shown |

`ui-tiny` has no message preview (it shows a count only), so only the names, PIN and marker rows apply to it.

**When the posture changes, every UI redraws at once.** It also asks the display for a full refresh: a no-op on OLED and TFT, a full redraw on e-paper.

**E-paper keeps its last image without power.** Two cases follow from that:
- **A controlled change** (`set posture hardened`, or a change while the device runs): the full refresh replaces the image straight away, so nothing from Normal stays on the panel.
- **Power lost abruptly while Normal content is on screen:** that image stays on the panel until the device next boots and draws. Firmware cannot erase a panel that has no power.

`ui-new`'s power-off already clears the panel before it powers down (`shutdown`).

**How it is checked:**
- `test/test_display_privacy`: the rules, for every posture byte, with advertising stopped, BLE connected, a default and a chosen PIN, and the change trigger.
- `sim/tests/test_screen_privacy.py`: the real `ui-new` code. In Hardened an arriving message's text and sender are never drawn and the marker is shown. In Normal the message is drawn, and a live switch to Hardened hides it.
- `ui-orig` and `ui-tiny` are compile-checked only (the T1000-E, T-Echo card and RAK3112 Companion builds). No simulator runs them.
- The home page's PIN line is not reachable in the simulator, because its USB port always reports a host.

## What is never drawn

No screen of this firmware draws a **Wi-Fi password, an MQTT username, password or token, a private key, an admin or guest password**, or the **digits of a PIN on the connectivity page**. This is structural, not a filter: the status text is built from `ConnMode::ConnStatus`, a plain struct with fields for the SSID (a network name, not a secret), signal strength, address, profile numbers, state names and booleans, and **no field that could hold a secret**, so the screen cannot draw what it is never given. A network name is drawn on purpose (it identifies which profile joined), and MQTT broker host names are not drawn at all.

The one deliberate exception is stock behaviour kept on purpose: the **BLE pairing PIN** appears on the home page of the device's own display while BLE advertises and no host is attached, because that is how a person pairs a phone with a device they hold. It is not drawn in Wi-Fi mode, nor in Hardened with the default PIN, and a default PIN is flagged instead of shown elsewhere (see [Screen privacy](#screen-privacy)).

The simulated suite checks this: `test_no_secret_is_ever_drawn` sets Wi-Fi and MQTT credentials, visits every page in both modes, arms the confirmation and changes the posture, then asserts that no credential appears in any recorded frame of any boot.

## Repeater, Room server and Sensor

The Room server and Sensor screens are **unchanged from stock**. The Repeater (`src/helpers/ui/server/UITask.cpp`, shared with them since MeshCore 1.19.0) changed:

- **changed:** the [boot splash](#boot-splash) for 4 s, the same as the Companion's (the Room server and Sensor keep the stock one: logo, `https://meshcore.io`, version and build date, and `< Room Server >` or `< Sensor >`);
- **changed:** then two pages under a header with the node name, the battery (drawn only when the board reads a battery voltage, 2.5 V or more) and two page dots. Page 1 is the [front page](#front-page). Page 2 is the stock radio lines, `FREQ: 869.618 SF8` and `BW: 62.50 CR: 5`. Both refresh every second;
- **changed:** a **click** wakes the display, and when it is on moves to the other page (stock: it did nothing); the display turns off after 20 s;
- a **long press** shows the logo and `Turning OFF` and powers the board off after 3 s;
- the 8-second rescue rule is a Companion feature and does not apply here; a Repeater is managed through its CLI ([CLI reference](CLI.md)).

These screens were not run in the simulator; they are described from the code. The front page's rows are checked by native unit tests (`test/test_front_page`).

## What was not reachable in the simulator

- **BLE.** The simulator has no BLE radio or stack. A simulated transport stands in for it (a PIN pairing, then the app's frames over a loopback socket; see [Simulated-board test harness](SIMULATION.md)) and a file can also tell the screen a phone is connected, so the *screens*, the *mode logic* and the transport-trust rules are exercised, but the PIN prompt a phone shows and the radio link itself are not. **The `Phone: connected` capture shows the screen reacting to a file, not a real connection.**
- **Graphics**: battery icon, page dots, the Bluetooth, advert and power icons, the splash logo, and the popup frame (drawn here by the renderer). Not recorded by the simulator.
- **Real OLED rendering and timing**: the real font metrics, contrast, the 15 s auto-off, the real click timing. Not run on hardware.
- **Boards other than the simulated one**: joystick, rotary, TFT and e-paper variants. Not run.
- **`ui-orig`, `ui-tiny`, Repeater and Room server screens**: described from the code, not run. `ui-orig` and `ui-tiny` carry the [screen privacy](#screen-privacy) rules, compile-checked only; the rest are unchanged from stock.

Hardware photos will replace these text renderings once a board has passed acceptance.

## Regenerating the captures

Everything in `docs/ui/` is produced by `sim/tests/test_ui_captures.py` from the real `ui-new` code on the `sim_companion_standalone` build, using `sim/ui_render.py` to turn recorded `(x, y, size, text)` strings into the grid. Inside the dev container ([Simulated-board test harness](SIMULATION.md)):

```sh
sim/build.sh                                                   # all sim envs, one pio run
sim/run.sh python3 -m pytest sim/tests/test_ui_captures.py -q  # fail if a screen drifted from docs/ui/
SIM_DOCKER_ARGS="-e UI_CAPTURE_UPDATE=1" \
  sim/run.sh python3 -m pytest sim/tests/test_ui_captures.py -q   # rewrite docs/ui/*.txt
```

The renderer draws every string at its recorded coordinates and never moves one. Cells claimed by two draws are shown as `#` and listed under the grid (`! overlap: ...`); a string running past the 128x64 panel is listed as `! clipped: ...`. No capture currently shows either.

The test also fails if a capture in `docs/ui/` is missing from this page, so the pictures here cannot drift from the firmware. The MQTT captures need `mosquitto` and `openssl`, which the dev image carries. Test values are made up (the network `ExNet`, chosen short so the signal strength fits the line; `ExampleNetwork-5G` for the long-name case; `ExampleNode`, documentation addresses from 192.0.2.0/24).
