# Runtime platform per target

Which framework, ESP-IDF and BLE stack each supported target builds on, and what changed from the earlier baseline. The supported targets are in [SUPPORTED_HARDWARE](SUPPORTED_HARDWARE.md); hardware evidence is in [HARDWARE_VERIFIED](HARDWARE_VERIFIED.md).

## Per target

| Target family | PlatformIO platform | Framework | ESP-IDF | BLE stack (Companion) | Section in `platformio.ini` |
|---|---|---|---|---|---|
| Heltec V3 (ESP32-S3) | pioarduino `53.03.13-1` (Espressif 32 53.3.13) | Arduino-ESP32 3.1.3 | 5.3.0 | NimBLE-Arduino 2.3.9 | `esp32s3_idf5_base` |
| Heltec V4 (ESP32-S3) | pioarduino `53.03.13-1` | Arduino-ESP32 3.1.3 | 5.3.0 | NimBLE-Arduino 2.3.9 | `esp32s3_v4_idf5_base` |
| LilyGo T-LoRa V2.1-1.6 (ESP32) | `platformio/espressif32@6.11.0` | Arduino-ESP32 2.0.17 | 4.4 | NimBLE-Arduino 2.3.9 | `esp32_base` (board exception below) |
| Seeed Wio Tracker L1, SenseCAP T1000-E (nRF52840) | `nordicnrf52` with the pinned Adafruit core | Adafruit nRF52 Arduino | none | Bluefruit (SoftDevice) | `nrf52_base` |
| Every other ESP32 board in the tree | `platformio/espressif32@6.11.0` | Arduino-ESP32 2.0.17 | 4.4 | Bluedroid | `esp32_base` |

The nRF52 targets keep their native runtime: nothing in `esp32_idf5_base` or `[esp32_nimble]` reaches them. Their Companion and Repeater images (Wio Tracker L1, T1000-E) come out at the same flash and static RAM, to the byte, as before this change.

Other ESP32 boards stay on the upstream runtime. Each has its own pin map, board library and sometimes partition, and none has been built, measured or run here on ESP-IDF 5. They are unknown on ESP-IDF 5, not unsupported. Moving one is a matter of pointing its base section at `esp32_idf5_base`, then building and measuring it.

The ESP32-C6 boards were already on pioarduino upstream; their section (`esp32c6_base`) now extends `esp32_idf5_base`, with the same pin.

## What changed from the baseline

The baseline is main at 69755258: every ESP32 target on Arduino-ESP32 2.0.17 / ESP-IDF 4.4, and Bluedroid for the Heltec BLE Companions. On the new platform:

- **Heltec V3 and V4 build on Arduino-ESP32 3.1.3 / ESP-IDF 5.3.** Source changes for it are version-guarded, so the same code still builds on 2.0.17 for the boards that stay there:
  - `ESPNOWRadio.cpp`: the ESP-NOW receive callback takes an `esp_now_recv_info_t`, and `esp_efuse_mac_get_default()` comes from `esp_mac.h`.
  - `MqttNetEsp32.cpp`: `mdns_query_async_get_results()` also reports the number of results.
  - `ESP32Board.h`: `adcAttachPin()` is gone; `analogRead()` attaches the pin itself.
- **NimBLE is the BLE stack of every Heltec V3 and V4 Companion build** (`_ble` and `_standalone`). The opt-in `_nimble` environments are gone, as they are now the same builds. The NimBLE class and its behaviour are described in [NIMBLE_EVALUATION](NIMBLE_EVALUATION.md).
- **Bonds and the BLE address do not carry over.** Bluedroid and NimBLE keep their bond records apart, and Arduino-ESP32 3.x derives the Bluetooth address as base MAC + 1 instead of + 2 on the ESP32-S3. A phone paired with an earlier build sees a new device after the upgrade: forget the old one and pair again.
- **Wi-Fi: a drop reported as a join starts is held for 1 s.** On ESP-IDF 5.3 the first join after boot is preceded by a disconnect event (reason 203) from an attempt the driver started itself, and the link comes up about 100 ms later. Counting that drop sent the profile into its cooldown and delayed the first link to about 25 s; the Wi-Fi state machine now counts a drop while joining only if no link follows within `join_drop_settle_ms` (1 s).

## Size

Flash and static RAM (`.data` + `.bss`) per Heltec target, from local builds in the project container. Before: main at 69755258 (ESP-IDF 4.4, Bluedroid). After: this platform (ESP-IDF 5.3, NimBLE for the BLE Companions). Percentages are of each board's app partition: 3,342,336 B on the V3, 6,553,600 B on the V4.

| Target | Flash before | Flash after | Difference | Static RAM before | Static RAM after | Difference |
|---|---|---|---|---|---|---|
| `Heltec_v3_companion_radio_ble` | 1,512,148 B | 1,448,788 B | −63,360 B | 119,180 B | 117,852 B | −1,328 B |
| `Heltec_v3_companion_radio_standalone` | 1,772,828 B | 1,715,176 B | −57,652 B | 132,700 B | 131,124 B | −1,576 B |
| `Heltec_v3_companion_radio_usb` | 747,068 B | 707,688 B | −39,380 B | 39,096 B | 37,772 B | −1,324 B |
| `Heltec_v3_companion_radio_wifi` | 1,485,752 B | 1,428,968 B | −56,784 B | 115,524 B | 113,956 B | −1,568 B |
| `Heltec_v3_repeater` | 815,756 B | 776,232 B | −39,524 B | 43,552 B | 42,212 B | −1,340 B |
| `Heltec_v3_room_server` | 810,880 B | 771,348 B | −39,532 B | 47,240 B | 45,900 B | −1,340 B |
| `heltec_v4_companion_radio_ble` | 1,701,017 B (26.0 %) | 1,494,780 B (22.8 %) | −206,237 B | 131,008 B | 118,932 B | −12,076 B |
| `heltec_v4_companion_radio_standalone` | 1,877,005 B (28.6 %) | 1,639,088 B (25.0 %) | −237,917 B | 136,960 B | 125,036 B | −11,924 B |
| `heltec_v4_companion_radio_wifi` | 1,310,717 B (20.0 %) | 1,461,916 B (22.3 %) | +151,199 B | 114,324 B | 114,236 B | −88 B |
| `heltec_v4_companion_radio_usb` | 681,069 B (10.4 %) | 727,340 B (11.1 %) | +46,271 B | 38,440 B | 38,832 B | +392 B |
| `heltec_v4_repeater` | 1,190,041 B (18.2 %) | 1,377,532 B (21.0 %) | +187,491 B | 63,180 B | 63,084 B | −96 B |
| `heltec_v4_room_server` | 1,185,421 B (18.1 %) | 1,372,540 B (20.9 %) | +187,119 B | 66,868 B | 66,772 B | −96 B |

The V3 "after" figures are from before the hybrid compile described below, which changes them; that section has the V3 figures after it. Each release's notes give its current sizes.

ESP-IDF 5.3 adds about 150–200 KB of flash to a build with Wi-Fi or a role firmware, and about 50 KB to a USB-only Companion; static RAM is within 0.5 KB. NimBLE takes about 440 KB of flash and 13.5 KB of static RAM off a BLE Companion, more than ESP-IDF 5 adds, so the BLE Companions come out smaller than before.

On ESP-IDF 5.3, Bluedroid against NimBLE for the same build (before the switch):

| Target | Flash, Bluedroid | Flash, NimBLE | Static RAM, Bluedroid | Static RAM, NimBLE |
|---|---|---|---|---|
| `Heltec_v3_companion_radio_ble` | 1,949,024 B | 1,506,932 B | 132,512 B | 118,956 B |
| `Heltec_v3_companion_radio_standalone` | 2,092,836 B | 1,651,028 B | 138,632 B | 125,084 B |

The size budgets in `ci/size-budget.txt` were seeded from the "after" column (use + 4 KB). Each has since been raised in the PR that needed it, by the same rule, so the file, not this table, is the current budget.

### nRF52 flash layout: the image stays below the floor and marker pages

On the nRF52 builds, the security floor and the provisioned marker each live in their own 4 KB flash page (`MECON_FLOOR_PAGE`, `MECON_MARKER_PAGE`). The linker script's FLASH region ends at or below the floor page, so an image that would grow over either page fails to link instead of being written over them by a serial DFU or a recovery UF2:

| Builds | Linker script | Image region | Floor page | Marker page |
|---|---|---|---|---|
| Wio Tracker L1 Repeater, Room server (main, above the apply loader at 0x27000–0x2C000) | `boards/nrf52840_s140_v7_loader_main.ld` | 0x2C000–0xEA000 (0xEA000 is the loader's record page) | 0xEB000 | 0xEC000 |
| Wio Tracker L1 Companion (USB, BLE) | `boards/nrf52840_s140_v7_extrafs.ld` | 0x27000–0xD4000 | 0xEB000 | 0xEC000 |
| SenseCAP T1000-E, every role | `boards/nrf52840_s140_v7_extrafs_marker.ld` | 0x27000–0xD2000 | 0xD2000 | 0xD3000 |

`ci/floor_layout.py` checks this for every build that defines a floor page, and runs in CI.

## Heap: rebuilt Arduino IDF libraries (hybrid compile)

The Heltec V3 envs (`esp32s3_idf5_base` in `platformio.ini`) carry a `custom_sdkconfig` and a `custom_component_remove` list. On the first build pioarduino's "hybrid compile" rebuilds the Arduino ESP-IDF libraries for the ESP32-S3 with them, instead of using the prebuilt set.

What is set:

- **Wi-Fi TX buffers are dynamic** (`CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER=y`, 16 buffers), not a static pool of 8 buffers of about 1.6 KB. `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=n` goes with it: Arduino's base config puts Wi-Fi and LWIP buffers in PSRAM, which locks out dynamic TX. The V3 has no PSRAM, so nothing else moves there. On a board with PSRAM Wi-Fi and LWIP buffers would come from internal RAM instead, which is why the V4's set leaves this out (below).
- **The IPC tasks get a 2,048-byte stack** (`CONFIG_ESP_IPC_TASK_STACK_SIZE=2048`) instead of the stock 1,024. Installing the GPIO ISR service at boot runs on the IPC task, and with heap poisoning on it overran the 1,024-byte stack in 4 of 304 resets on a V3 test board (`Stack canary watchpoint triggered (ipc0/ipc1)`). Upstream's library builder made the same change. It costs 2 KB of internal heap (two tasks).
- **The TLS output buffer is 4 KB** (`CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN=y`, `CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN=4096`), not 16 KB. The largest write the firmware makes over TLS is an MQTT packet of at most 1,600 bytes. mbedTLS cuts a longer write at the buffer's size and PubSubClient treats that as a failure, so a larger packet needs this raised with it. The input buffer stays 16 KB, since a broker or download server may send full records. That buffer (16,384 + 512 B) is taken from the biggest region while a session is open, which is why a connected V3's largest block is 14,836 B; the heap floor allows for it ([Heap floor](CONNECTIVITY_MODE.md#heap-floor)).
- **13 unused managed components are removed** from the library build: esp_insights, esp_rainmaker, rmaker_common, esp_diagnostics, esp_diag_data_store, esp_schedule, esp-sr, esp-zboss-lib, esp-zigbee-lib, esp_modem, esp-modbus, esp_rcp_update and esp-libhelix-mp3.

**The mbedTLS libraries need their own copy step.** pioarduino copies the libraries one level under each component, and mbedTLS builds its three a level deeper, so a `CONFIG_MBEDTLS_*` option alone changes the headers and not the code. `bin/idf5_mbedtls_libs.py` copies them for the V3's library set. The package names the TLS library `libmbedtls_2.a`.

**The mbedTLS buffers stay static.** `CONFIG_MBEDTLS_DYNAMIC_BUFFER` is dropped by Kconfig in this library set, because it needs `CONFIG_MBEDTLS_SSL_PROTO_DTLS` off and Arduino's base config has DTLS on.

*Correction, 2026-11-09:* an earlier trial reported that with dynamic buffers the radio never left `scanning` once a TLS session started. Because of that Kconfig dependency, the trial most likely never had dynamic buffers, and its result is withdrawn.

Measured since, with DTLS off and the option confirmed in the generated config (an enrolled V3 standalone Companion after a reboot, `wss` to a local broker, every stream on):
- The session connected and stayed verified.
- Free heap moved 0.3 KB, and the low-water 1 to 3.5 KB, within the spread between identical runs.

So they stay off: the gain does not pay for the change.

Measured on a V3 test board (standalone Companion, `get mecon.mem` idle and 20 s after a pinned-TLS MQTT session verified, main bafb88d5 against this build in one session, 2026-10-31): idle free heap 98,276 B against 105,228 B, largest block 36,852 B against 42,996 B; with the TLS session free 36,956 B against 50,764 B (about 14 KB more), largest block 14,836 B against 31,732 B, low-water 24,860 B against 38,228 B (about 13 KB more). That is net of the 2 KB the larger IPC stacks take. The largest block moves with the memory layout (an unchanged tree has measured both 14,836 B and 31,732 B), so the free and low-water gains are the ones to rely on. An earlier split put about 8 KB of free heap on the component removal and about 7 KB on the dynamic TX buffers. Both gains need the rebuilt libraries; there is no runtime-only route, because the prebuilt libraries reserve the static pool from their own sdkconfig.

Flash and static RAM of the V3 envs, main (bafb88d5) against this build (local builds in the project container, same toolchain and locked libraries, 2026-10-31):

| Target | Flash before | Flash after | Difference | Static RAM before | Static RAM after | Difference |
|---|---|---|---|---|---|---|
| `Heltec_v3_companion_radio_ble` | 1,509,044 B | 1,444,828 B | −64,216 B | 119,156 B | 117,828 B | −1,328 B |
| `Heltec_v3_companion_radio_standalone` | 1,713,020 B | 1,654,564 B | −58,456 B | 126,988 B | 125,412 B | −1,576 B |
| `Heltec_v3_companion_radio_usb` | 743,912 B | 704,056 B | −39,856 B | 39,064 B | 37,740 B | −1,324 B |
| `Heltec_v3_companion_radio_wifi` | 1,477,396 B | 1,419,524 B | −57,872 B | 114,636 B | 113,068 B | −1,568 B |
| `Heltec_v3_repeater` | 1,445,804 B | 1,383,208 B | −62,596 B | 63,940 B | 62,612 B | −1,328 B |
| `Heltec_v3_room_server` | 1,440,816 B | 1,378,152 B | −62,664 B | 67,628 B | 66,300 B | −1,328 B |

Flash drops by about 57-63 KB on the BLE, standalone and Wi-Fi Companions and by about 39-40 KB on the USB Companion, the repeater and the room server; static RAM by about 1.3-1.6 KB. The V3 budgets in `ci/size-budget.txt` were set from these builds (use + 4 KB) and have been raised since, in the PRs that needed it.

### The BT controller's memory, in Wi-Fi mode

Arduino-ESP32 hands the BT controller's reserved memory to the heap at start-up only in builds that link no BLE library. The standalone Companion links one, so in Wi-Fi mode, where the BLE stack is never started before a restart, that memory sat unused. The Companion now releases it (`esp_bt_controller_mem_release`) when it boots in Wi-Fi mode. A mode change to BLE takes effect through a restart, which brings the memory back.

Measured on a V3 test board (standalone Companion, enrolled, after a reboot, `wss` to a local broker, every stream on, 10 minutes, 30 reads each, 2026-11-11, v0.3.1 bench builds):

| Build | Lowest `min_free` | Free heap | Largest block |
|---|---|---|---|
| v0.3.1 | 40,764 B | 49.6–53.0 KB | 31,732 B |
| with the release | 44,972 B (+4.2 KB) | 51.3–54.6 KB | 31,732 B |

One run each, and identical runs have spread by up to 3.5 KB.

Two other levers were measured in the same session and are not used:
- **4 static Wi-Fi RX buffers** instead of 10 (with `CONFIG_ESP_WIFI_RX_BA_WIN=6`, which ESP-IDF requires): 38,504 B. With the release as well: 36,480 B, which undoes the release's gain.
- **6 LWIP sockets** instead of 10: 40,312 B, no gain.

### The broker's certificate chain, freed once the session is authenticated

mbedTLS keeps the peer's whole certificate chain for the life of a TLS session. The broker is authenticated after the handshake, by the profile's anchor (a leaf fingerprint, or a chain to a CA), and nothing reads the chain after that, so the MQTT client frees it then. The library's own option (`MBEDTLS_SSL_KEEP_PEER_CERTIFICATE` off) cannot be used: it drops the chain before the anchor check runs, and every anchored profile would fail closed.

Measured on a V3 test board (standalone Companion), against a bench broker serving a chain like a production Backend's of three RSA-2048 certificates (leaf, intermediate, root). The session was anchored and verified, no streams, 60 s each, 2026-11-11:

| Build, anchor | Steady free heap | Lowest `min_free` |
|---|---|---|
| v0.3.2, CA | 54,020 B | 44,100 B |
| with the chain freed, CA | 59,532 B | 44,968 B |
| with the chain freed, leaf fingerprint | 60,596 B | 46,768 B |

The steady heap of a session rises by 5.5 to 6.6 KB. The low-water hardly moves: it is set during the handshake, while the chain is still held, together with the handshake's own working set (the RSA verification, and the 16 KB TLS input buffer a broker may fill with a full record).

### Long-lived tables before TLS

In Wi-Fi mode the standalone Companion allocates its result cache, job table, inbox and message table before Wi-Fi and TLS start (from v0.3.4). Allocated after the handshake, as before, they split the heap for the rest of the session, and the largest free block sat under the 20,480 B floor.

Measured on a long-running test board (V3 standalone Companion, enrolled, serving a reference Backend over `wss` with TLS verified), read over the cable every 10 s:

| Build | Largest block, settled | Lowest largest block | `min_free` | Under the floor |
|---|---|---|---|---|
| v0.3.2, 30 minutes, 2026-11-12 | 15,348 B | 15,348 B | 19,716 B | yes |
| this change, one hour, 2026-11-12 | 24,564 B | 22,516 B (`mqtt.publish`) | 28,648 B (`mqtt.connect`) | never |

The v0.3.4 release image, an hour on 2026-11-13, kept above the floor: `heap_low` read 0 in all 359 samples. The largest block's lowest reading, 21,492 B, came while MQTT publishes were in flight; each holds 2,048 B of send buffers until the broker acknowledges it, for about 200 ms. Between publishes the largest block settles at 24,564 B, about 4 KB above the floor. `get mecon.heaplow` and the runtime stream's `heap_lows` name what was running at each low, which is where the operation names in the table come from.

**Why the Heltec V3 does not reach the 2.0.17 low-water.** Against a reference Backend (wss, every stream on, the long-running test board), the lowest `min_free` measured was about 25 KB on v0.3.2 and 28,648 B with the long-lived tables first, against 51.7 KB on Arduino-ESP32 2.0.17. The levers tried that move it are in this page: the TLS output buffer, dynamic Wi-Fi TX buffers, the removed components, the BT controller's memory in Wi-Fi mode, the freed certificate chain and the long-lived tables. Fewer Wi-Fi RX buffers and fewer LWIP sockets did not help. A shorter chain from the broker (two certificates instead of three) is worth about 1.6 KB of steady heap and is the broker's setting. What remains is ESP-IDF 5.3's larger Wi-Fi and TLS working set during a handshake, which no setting found here reduces.

### The Heltec V4 has its own rebuilt libraries

The V4 envs extend `esp32s3_v4_idf5_base`, whose rebuilt set holds the 2,048-byte IPC stack and the same 13 removed components, and nothing else. The V3's dynamic Wi-Fi TX buffers are left out. They need `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=n`, which moves Wi-Fi and LWIP out of the V4's PSRAM. Measured on a V4 test board with Wi-Fi + TLS MQTT, the V3's set cost the V4 internal heap: free 101,472 B against 102,568 B on main, largest block 34,804 B against 38,900 B, low-water 91,816 B against 97,832 B. In the V4's set `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP` stays on, and the linked `esp_ipc_init` creates the IPC tasks with 2,048 bytes. Measured on a V4 test board (V4.3 OLED, standalone Companion, 2026-11-01): 303 software resets of main gave 6 IPC canary panics (2.0 %; 4 in ipc0, 2 in ipc1), 300 of this build gave none. In one session, `get mecon.mem` idle free 140,916 B on main against 147,612 B; with a pinned-TLS MQTT session free 96,792 B against 103,484 B and low-water 92,020 B against 98,692 B (about 6.7 KB more each, net of the 2 KB the IPC stacks take); PSRAM free unchanged at 2,035,116 B. The largest block, 32,756 B against 38,900 B, moves with the layout and is not relied on.

The V3 and the V4 are both ESP32-S3, so one PlatformIO core directory holds only one of the two sets. Building a V3 then a V4 (or the reverse) in one directory rebuilds the other set (about 6 minutes). Use separate volumes locally, or separate core directories: `all-boards.yml` picks one per env with `ci/core_dir.py`, giving the V4 envs, the C6 envs and the envs on the registry's stock `platformio/espressif32` one each. The stock platform must not share a directory with the hybrid envs at all: its install takes the `platforms/espressif32` path from which the hybrid platform's builder reads `builder/build_lib`, and every hybrid env built after it fails. `target-boards` builds up to two Heltec envs of one board in a job (the second finds the first's library set in place) and never a V3 beside a V4, and `pr-build-check` builds one env per runner, so neither mixes the sets. The nRF52 envs of `target-boards` can overflow to the project's self-hosted runners, which keep their PlatformIO directory between jobs; they use no ESP32 library set, so they rebuild nothing there. The `all-boards` shards run on the forge's CI image, a fresh container per job: their library rebuilds and extra core directories write tens of GB per shard. Pull requests from forks never run there, and, for builds that run on GitHub, the repository variable `SELF_HOSTED_OVERFLOW` set to `off` keeps every build on GitHub's runners. It applies to builds on GitHub only: on the forge the jobs run on the forge's own runners in the repository's CI image, and the variable has no effect. `bin/idf5_libs.sh <env>` builds the stub env with that env's set (`idf5_hybrid_libs` for the V3, `idf5_hybrid_libs_v4` for the V4).

### Building

The libraries are rebuilt once into the shared `framework-arduinoespressif32-libs` package of the PlatformIO core directory (about 6 minutes cold). pioarduino keys the rebuilt set by the `custom_sdkconfig` text and the chip, so **every ESP32-S3 env that takes the hybrid build must carry the same section** (the V3 envs do, through `esp32s3_idf5_base`): an env without it, or for another chip such as the ESP32-C6 boards, makes the next build reinstall the stock libraries and rebuild again. A CI job that mixes them uses a separate `PLATFORMIO_CORE_DIR` for the others (`all-boards.yml` does this for the C6 envs, through `ci/core_dir.py`).

It is a two-step build, because the hybrid pass matches `build_src_filter` against a placeholder directory and our `../examples` entries escape it:

1. `bin/idf5_libs.sh` builds the stub env `idf5_hybrid_libs`, which only exists to trigger the library rebuild. It is idempotent (a second run takes seconds) and installs PyYAML into PlatformIO's Python if it is missing, which the component removal needs. Given an env name it does nothing unless that env has a `custom_sdkconfig`, so a workflow can call it before every build.
2. `pio run -e <env>` as usual.

A `pio run` without step 1 stops at once and says to run it (`bin/idf5_check.py`), using the same test pioarduino makes for whether this env's libraries are installed. The platform is pinned, so the two cannot drift silently; a platform upgrade must re-check that test against its `builder/frameworks/arduino.py`.

Locally: `sim/run.sh bin/idf5_libs.sh`, then `sim/run.sh pio run -e Heltec_v3_repeater`. `build.sh` and the three build workflows (`target-boards`, `pr-build-check`, `all-boards`) call the script. The native sim envs are not affected. To check the result, read `packages/framework-arduinoespressif32-libs/esp32s3/sdkconfig` in the PlatformIO core directory (the options above) and the "Removing component" lines in the first build's log.

After changing `custom_sdkconfig`, check the result in `esp32s3/sdkconfig` in the PlatformIO core directory. A firmware env does not relink when the libraries change, so delete `.pio/build/<env>` before building it. `bin/idf5_libs.sh` deletes the generated `sdkconfig.idf5_hybrid_libs` (or `_v4`) in the project root before it builds, because that file's old values win over `custom_sdkconfig`. Libraries already built from an old file are not rebuilt by this, since their hash still matches. To repair them, delete `sdkconfig.defaults`, `.pio/build/idf5_hybrid_libs` and `packages/framework-arduinoespressif32-libs` in the core directory, then run the script.

Not done: a hardware run of the V4 and of the other roles with this build.

## On hardware

Measured on a V3 and a V4 test board on 2026-10-24, each board first on main (2.0.17) and then with the ESP-IDF 5.3 app written over it without an erase, same store and configuration. Every row, with its build, is in [HARDWARE_VERIFIED](HARDWARE_VERIFIED.md).

| | Heltec V3, 2.0.17 | Heltec V3, ESP-IDF 5.3 | Heltec V4, 2.0.17 | Heltec V4, ESP-IDF 5.3 |
|---|---|---|---|---|
| Setup done after reset (`setup_ms`, 50 contacts) | 7,191 ms | 6,256 ms | 4,832 ms | 2,914 ms |
| BLE idle: free / largest block | 105,056 / 94,196 B | 107,116 / 45,044 B | 145,876 / 131,060 B | 152,208 / 90,100 B |
| Wi-Fi + TLS MQTT: free / largest / low-water | 61,956 / 49,140 / 51,664 B | 45,092 / 31,732 / 32,588 B | 118,200 / 102,388 / 110,504 B | 108,228 / 42,996 / 101,380 B |
| Wi-Fi joined after reset | not timed | about 9 s | about 7–9 s | about 6 s |
| Loop task stack free: BLE idle / after BLE pairing + CLI / Wi-Fi + TLS MQTT | 5,492 / 5,476 / 5,540 B | 5,472 / 5,424 / 5,496 B | 5,520 / 5,488 / not captured | 5,516 / 5,500 / 5,516 B |

### nRF52 worker: interface requests and received packets

The Adafruit nRF52 core runs `loop()` on a fixed 4 KB stack (`LOOP_STACK_SZ`). A first `deployment.provision` overflowed it on hardware: the parse, the authority-set verify and the signing of the result came to about 4.8 KB of frames. Every device-interface request on nRF52 now runs on an 8 KB worker task (`src/helpers/NrfWorker.h`).
- **The hand-off.** The loop task hands one request to the worker and waits until it is answered, up to 15 s, so the request sees the same single-threaded world.
- **A job that overruns** resets the device: it is still running on the caller's buffers, so no reply is safe. If the worker task cannot be created (no memory), the request is answered `busy`, error `worker`, unsigned, and nothing runs on the small stack.
- **Strict encodings.** A signature whose S is not below the group order, or whose R is not a canonical point, is refused before any verifier runs, so every build accepts the same signatures.
- **The verify.** The authority layer verifies Ed25519 on the nRF52840's CC310 (`src/helpers/deployment/DepVerify.h`), as `mesh::Identity::verify` does; other firmware uses the Crypto library's verifier.
- **Received packets** run on the same worker. A remote CLI `set` on a Repeater or Room server goes down to a prefs save, and a received advert on a Companion rewrites the advert-blob table, each through LittleFS. Measured on the T1000-E and Wio builds, those chains came to 3,730–3,780 B and about 3,600 B of the loop task's 3,840 B budget, before LittleFS's bad-block relocation, which recurses (184 B per level, 376 B through `lfs_deorphan`). `Dispatcher::processRecvPacket` hands each packet's `onRecvPacket` to the worker and waits up to 30 s, so mesh state still has one runner at a time.
  - If `run()` ever returned with the job unfinished, the device resets rather than carry on.
  - The worker is created when the Dispatcher starts, so a failure is known at boot. Packets are then handled on the loop task as before, and `ERR_EVENT_WORKER` is set in the Dispatcher's error flags.
  - The longest receive measured is 5.4 s, on a Wio Companion with its 2 MB QSPI 96.7 % full. It is the first advert-blob save after a cold boot, which pays LittleFS's free-block scan of the whole flash; later saves took about 850 ms. That leaves the 30 s wait about 5.5 times the worst case seen.
  - **The hardware watchdog** *(from v0.3.20)*: every nRF52 build whose main loop calls `board.loop()` arms the chip's watchdog on the first pass and feeds it on every pass, with a 120 s timeout (`NRF52_WATCHDOG_SECS`; `0` builds without it). That is longer than this wait, so the wait's own reset comes first. Before it, a wedged nRF52 never recovered: a Companion held over USB once stopped answering even USB control requests until it was reset by hand. A watchdog reset reads `Watchdog` in the reset reason (`board.get` and the `runtime` stream). The watchdog keeps counting while the CPU sleeps, since the loop wakes on every interrupt and still feeds it. It cannot be stopped short of a reset, and it keeps running through a soft reset into the bootloader. The Adafruit bootloader on these boards keeps it fed: measured on a SenseCAP T1000-E, it sat over 145 s in serial DFU with the watchdog running and then took a full DFU. What the loop was doing when the watchdog fired is kept: a 28-byte record in RAM that the startup code neither clears nor loads (`.noinit`, placed after `.bss` in `boards/nrf52840_s140_*.ld`; a watchdog reset leaves RAM as it was) is updated with plain stores as the loop runs (the named piece of work, the loop's section, one byte for where it can block, the time of the last pass and of the last feed). The next boot copies it out once, if the reset was the watchdog or a lockup, and clears it; it is `last_hang` in `status.get` and in the boot event, and `get mecon.lasthang`. A build without the watchdog, installed over one with it, takes exactly one watchdog reset about 120 s after its first boot (the reset stops the watchdog), and then runs as usual.
  - **A failed assert resets the board** *(since v0.4.0)*, as a hard fault already did. newlib's own handler spins, which hung a board in its boot for good when LittleFS asserted on a damaged file system, before the watchdog is armed. Boots in a row that end while reading the file systems are counted, and the damaged file system is formatted after 3 or 5 of them (`fs_recovery`, [Telemetry](contract/TELEMETRY.md)).
- **The boot's identity-rotation recovery** on a Companion with the device interface runs on the worker too. It reads and rewrites the rotation statement (two 512 B buffers) and saves it through LittleFS; on the loop task it had been the deepest path, 3,568 of 3,840 B. Without a worker it runs on the loop task as before.
- **Signatures** *(since v0.4.0)* run on the worker too. A signed event, result or compact report costs about 1.6 KB of stack for the one Ed25519 signature (`Provenance::sign`, `ed25519_sign`, `sha512_compress`), and it was reached from the deepest loop paths (the inventory tick, the console loop, a frame handler). `Provenance` now computes the signature through `NrfWorker::run` (`src/helpers/iface/SignDispatch.h`): the loop task waits, so the message, the sequence number and the frame order are unchanged, and Ed25519 being deterministic, so is every signature. On the worker itself (a request signing its own result) it runs inline. If the worker cannot be created, the signature is computed on the loop task as before. Other platforms sign in place.
- **Measured.** `status.get` reports the loop task's `loop_stack_free` and the worker's `worker_stack_free`.
- **The gate.** The stack gate step of the `target-boards` workflow (`tools/stack_callgraph.py`) checks eight envs, built there with GCC's call-graph files: the Repeater, Room server, and BLE and USB Companions of the T1000-E and of the Wio Tracker L1. The Wio Tracker L1 BLE Companion joined on 2026-11-08; its first run had a worst 3,568 B of 3,840 on the loop task and 3,664 B of 7,936 on the worker. It fails a change whose worst static path is over 3,840 B on the loop task or 7,936 B on the worker, or where a hand-off no longer reaches `NrfWorker::run`: received packets, a Companion's contact-import loopback, and the boot's rotation recovery. It follows the receive chain into the file system, and counts a job nested in another on the worker together with it. A recursion reachable from either task fails it unless every function in it is on the workflow's list, each entry with its reason: a depth counts a recursion once, so one driven by stored data could be far deeper than the figure.

The stack figures are the least free stack of the Arduino loop task (8 KB, where every CLI command and the radio and app paths run) since boot, from `get mecon.mem` (`loop_stack_free`); both runtimes leave about 5.4 KB of it unused in every state measured. On 2.0.17 the BLE pairing step's CLI over BLE was not answered, so that baseline reading covers pairing and USB CLI only; the V4's 2.0.17 Wi-Fi reading was lost to an MQTT reconnect on that build and is not captured.

What carried over unchanged: identity, name, PIN, contacts (50 of 50) and settings through the upgrade; PIN and default-PIN BLE pairing, re-pairing after a forgotten bond, CLI over BLE and its refusals; Wi-Fi profile priority; MQTT with a CA anchor (`tls=verified`); LoRa direct messages between the two boards; the battery reading (within 20 mV).

What is worse, and stays recorded until it is won back:

- **Largest free block.** On ESP-IDF 5.3 the largest allocatable block of internal RAM is about 43–45 KB on both boards whatever the free total, where 2.0.17 had 90–130 KB. Every allocation the firmware makes today fits.
- **Wi-Fi + TLS heap on the Heltec V3.** Measured on a V3 test board with a verified TLS MQTT session, the 16 KB output buffer against 4 KB: free 48,572 B against about 60,840 B, low-water 35,476 B against 49,056 and 52,420 B (two runs), and with ten streams low-water 22,936 B against 34,092 and 36,100 B. The heap floor is 20,480 B. The V4 is far from its floor and keeps the 16 KB buffer.

## Board exceptions

- **LilyGo T-LoRa V2.1-1.6 stays on Arduino-ESP32 2.0.17 / ESP-IDF 4.4.** Its 4 MB flash uses the `min_spiffs` partition (1,966,080 B app, with OTA). On ESP-IDF 5.3 its NimBLE BLE Companion image is 2,116,296 B, over that partition; on ESP-IDF 4.4 it is 1,492,577 B (75.9 %). It uses NimBLE on 2.0.17.
