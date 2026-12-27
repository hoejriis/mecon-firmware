#pragma once
// Prioritised multi-profile Wi-Fi controller: the thin platform layer over WifiCore (the decision logic) and the
// Arduino `WiFi` API. The TCP companion server uses it today; a later MQTT or connectivity-mode module asks the
// same instance for the link instead of joining a network itself.
//
// Uses what the Arduino WiFi classes of ESP32 and RP2040 share (begin, disconnect, status, async scan, RSSI,
// localIP) plus, on ESP32, the disconnect event for the exact failure reason and its own scan: ESP-IDF's
// esp_wifi_scan_start with a short dwell, its own done event and its own bound (see docs/WIFI.md, "Scanning"), because
// Arduino's async scan was seen never to report on hardware. No upstream Wi-Fi code is duplicated.
#include <stddef.h>
#include <stdint.h>
#include "WifiCore.h"
#include "WifiProfiles.h"

class WifiController {
public:
  // Take the profile store (it must outlive the controller) and start: scan, then join the best visible profile.
  void begin(WifiProfiles* profiles, const WifiTiming& timing = WifiTiming());
  void loop();                                              // call from the main loop
  // The stack restarts did not bring a join back with the network in view (#787): the host should reboot.
  bool rebootWanted() const { return _started && _core.rebootWanted(); }
  void profileChanged(uint8_t index, bool credentials);     // a profile was edited; applied at once, no reboot
  // net.restart (#800): `delay_ms` from now, turn the Wi-Fi stack off and on and start the controller afresh (cooldowns and
  // back-off forgotten), as a boot would, without one. The delay lets an answer leave on the link first. False: not started.
  bool requestRestart(uint32_t delay_ms);
  bool started() const { return _started; }
  bool connected() const { return _started && _core.state() == WifiState::Connected; }
  const WifiCore* core() const { return &_core; }
  const WifiProfiles* profiles() const { return _profiles; }

  // One status line: state, profile, SSID, RSSI, IP, time on the network; in backoff, when and why, the last failure
  // and the last scan (which configured profiles it heard, by slot and signal). Never contains a password, nor the name
  // of a network that is not configured.
  void formatStatus(char* out, size_t cap);
  // The link as plain values, for telemetry (docs/contract/TELEMETRY.md, connectivity).
  struct Snapshot {
    bool started = false;
    WifiState state = WifiState::Off;
    uint8_t profile = WifiCore::NONE;   // NONE when no profile is joining or joined
    const char* ssid = nullptr;
    int rssi = 0;                       // valid while connected
    char ip[20] = {0};
    uint32_t up_s = 0;
    WifiFail last_fail = WifiFail::None;   // of the current profile, or of the most recent failure when none is current
    uint8_t last_fail_profile = WifiCore::NONE;   // whose last_fail it is (NONE: no failure held)
    uint8_t last_raw = 0;                  // the platform's reason code of that failure, 0 when unknown
    WifiWhy why = WifiWhy::None;           // while in backoff
    uint32_t next_try_ms = 0;              // while in backoff: until the next attempt
    bool scan_known = false;               // a scan has ended since the controller started
    bool scan_ok = false;                  // ... and ran
    uint32_t scan_age_s = 0;
    uint16_t scan_heard = 0;               // networks it heard
  };
  void snapshot(Snapshot* out);

  // The networks the last scan heard (diag.wifi.scan, docs/contract/DEBUG.md section 4): a fixed table of the strongest
  // SCAN_KEEP, strongest first, filled when a scan ends. It holds no passphrase: the scan does not see one.
  struct ScanRecord {
    char ssid[33];     // empty when hidden
    uint8_t bssid[6];
    uint8_t channel;   // 0 when the platform does not say
    int8_t rssi;
    uint8_t auth;      // a WifiAuth
  };
  static const uint8_t SCAN_KEEP = 48;
  uint8_t scanCount() const { return _scan_n; }
  const ScanRecord* scanRecord(uint8_t i) const { return i < _scan_n ? &_scan_tbl[i] : nullptr; }
  // What an answer may say now. Ready: the table is the last scan's (for `fresh`, a scan newer than the request's start).
  // Wait: ask again in *wait_s seconds. Off: `fresh` asked on a controller that is not running.
  enum class ScanView : uint8_t { Ready, Wait, Off };
  ScanView scanView(bool fresh, uint32_t* wait_s);
  void formatIp(char* out, size_t cap);   // "" when not connected

private:
  friend struct WifiControllerEvents;
  WifiCore _core;
  WifiProfiles* _profiles = nullptr;
  bool _started = false;
  bool _restart_due = false;             // requestRestart(): a restart is owed at _restart_at
  uint32_t _restart_at = 0;
  bool _reboot_noted = false;             // this boot's reboot is counted (RebootLoop.h)
  bool _scanning = false;                 // a scan is running in the radio
  uint32_t _scan_t0 = 0;                  // when it was started
  uint32_t _join_at = 0;                  // when the join in progress began (the debug ring's joined entry)
  uint32_t _scan_ev_at = 0;               // when loop() first saw its done event (0 = not yet)
  volatile bool _scan_armed = false;      // a scan of ours is running: the done event is ours to take
  volatile bool _ev_scan_done = false;    // the done event arrived (set from the event loop task)
  volatile bool _ev_scan_ok = false;      // ... and the driver says the scan completed
  volatile bool _ev_got_ip = false;       // set from the Wi-Fi task, consumed in loop()
  volatile bool _ev_disc = false;
  volatile uint8_t _ev_reason = 0;
  char _ev_ssid[33] = {0};   // the network the last drop event was for
  void doConnect(uint8_t profile);
  void restartStack();   // the Wi-Fi stack off and on again, for a join that keeps timing out (#787)
  void scanStart(uint32_t now);           // start a scan, or report it failed to the core
  void scanPoll(uint32_t now);            // finish a running scan: results, failure, or the bound
  void scanAbort();                       // stop a scan that is still running in the driver
  ScanRecord _scan_tbl[SCAN_KEEP];        // 48 x 42 bytes of RAM
  uint8_t _scan_n = 0;
  bool _fresh_open = false;               // scanView(fresh): a scan was asked for and its answer not yet given
  uint32_t _fresh_seq = 0, _fresh_at = 0;
  void tableBegin() { _scan_n = 0; }
  void tableAdd(const char* ssid, const uint8_t* bssid, uint8_t channel, int8_t rssi, WifiAuth auth);
  void tableEnd();                        // strongest first
};

// The one controller of the device (function-local static: safe to touch from any translation unit).
WifiController& wifiController();

#if WIFI_DEBUG_LOGGING && ARDUINO
  #include <Arduino.h>
  #define WIFICTL_LOG(F, ...) Serial.printf("WiFi: " F "\n", ##__VA_ARGS__)
#else
  #define WIFICTL_LOG(...) {}
#endif
