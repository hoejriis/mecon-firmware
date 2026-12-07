#pragma once

// Whether an nRF52 BLE build registers the Adafruit BLE DFU service (Issue #143). The bootloader checks no signature,
// so whoever can start a BLE DFU can install any image:
//
//   - a build with the device interface (ENABLE_MECON_IFACE) never registers it. Such a device updates through the
//     signed update path (Issue #110) or, until that exists on nRF52, over the USB cable only (the bootloader's serial
//     DFU after a 1200-baud touch, unsigned, trusted by physical possession as AUTHORITY.md says). A Deployment record
//     check would be weaker: the service is registered once, at BLE start, so a device enrolled later would keep it.
//   - any other build registers it only with a PIN the user chose and stored (NodePrefs::ble_pin != 0), never the
//     build default, the published 123456, or the random session PIN a display build draws when no PIN is stored:
//     that one is shown on the screen and at every pairing, so it is not the owner's secret.
//
// The PIN is the one BLE starts with: `set pin` takes effect at the next start, the same moment this is decided.

#include <stdint.h>

namespace BleDfuPolicy {

inline bool mayRegister(bool device_interface_build, uint32_t pin, bool pin_chosen_by_user) {
  return !device_interface_build && pin_chosen_by_user && pin >= 100000 && pin <= 999999 && pin != 123456;   // six digits only: a short PIN is no protection for an unsigned image
}

// The Repeater / Room server CLI's `start ota` opens the board's own updater, and no updater checks a signature. It is
// off unless the build opts in (ENABLE_WIFI_OTA). Even then a device-interface build refuses it outright and starts
// nothing, and so does every nRF52 build: it would put the BLE DFU service up, and these roles have no BLE PIN, so the
// link could be neither paired with a passkey nor protected (an MITM requirement with no PIN would make it a silent
// no-op). On ESP32 the updater is a Wi-Fi access point with an HTTP upload; stock opens it with no passphrase and no
// login, so an opted-in ESP32 build draws a credential at each start for both (ESP32Board::startOTAUpdate).
inline bool otaStartAllowed(bool device_interface_build, bool nrf52_build, bool opted_in) {
  return opted_in && !device_interface_build && !nrf52_build;
}

// An opted-in ESP32 updater has no reason to stay open for hours: it stops after this long with no page request and no
// upload in progress. (Unsigned 32-bit arithmetic: millis() wraps.)
static const uint32_t OTA_IDLE_MS = 10UL * 60 * 1000;
inline bool otaIdleStop(uint32_t now_ms, uint32_t last_activity_ms, bool upload_running) {
  return !upload_running && (uint32_t)(now_ms - last_activity_ms) >= OTA_IDLE_MS;
}
// A second `start ota` while one runs reports the running session rather than starting a second server.
inline bool otaStartNewSession(bool session_running) { return !session_running; }

}  // namespace BleDfuPolicy
