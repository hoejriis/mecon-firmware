#include "WifiController.h"
#include "../RebootLoop.h"
#include "../DebugRing.h"
#include <WiFi.h>
#if defined(ESP32)
#include <esp_wifi.h>
#include <esp_event.h>
#include <stdlib.h>
#endif
#include <stdio.h>
#include <string.h>

WifiController& wifiController() {
  static WifiController c;
  return c;
}

namespace {
// SSID(i) is a String on ESP32 and a const char* on RP2040.
inline const char* cstr(const char* s) { return s; }
template <typename T> inline const char* cstr(const T& s) { return s.c_str(); }

// ESP-IDF disconnect reasons (esp_wifi_types.h), as numbers so a differing IDF enum naming cannot break the build.
const uint8_t REASON_ASSOC_LEAVE = 8;                 // we left on purpose
// The other reasons are mapped in WifiCore::dropFromReason.

// A drop's class, as the debug event names it (DEBUG.md section 5).
const char* dropName(WifiDrop d) {
  switch (d) {
    case WifiDrop::NotFound: return "not-found";
    case WifiDrop::AuthFailed: return "auth";
    case WifiDrop::Timeout: return "timeout";
    default: return "other";
  }
}

// The scan is bounded by us: a full sweep with the dwell below takes about 1.5 s, so a scan still running after
// SCAN_BOUND_MS has failed whatever the driver says. WifiTiming::scan_timeout_ms (20 s) is only the core's backstop.
const uint32_t SCAN_BOUND_MS = 5000;
const uint32_t SCAN_ARDUINO_GRACE_MS = 300;   // after the done event, Arduino's own tables get this long to fill
const uint16_t SCAN_MAX_RECORDS = 48;         // strongest first, as the driver sorts them
}  // namespace

#if defined(ESP32)
// Runs in the Wi-Fi task on ESP32: only sets flags, loop() does the rest.
struct WifiControllerEvents {
  static void onEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
    WifiController& c = wifiController();
    if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
      c._ev_got_ip = true;
    } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
      c._ev_reason = info.wifi_sta_disconnected.reason;
      size_t n = info.wifi_sta_disconnected.ssid_len;
      if (n > sizeof(c._ev_ssid) - 1) n = sizeof(c._ev_ssid) - 1;
      memcpy(c._ev_ssid, info.wifi_sta_disconnected.ssid, n);
      c._ev_ssid[n] = 0;
      c._ev_disc = true;
    }
  }
  // Registered on the default event loop itself, so it does not depend on Arduino's own scan-done path (the
  // arduino_events task and WiFiScanClass). Runs in the event loop task: only flags.
  static void onScanDone(void*, esp_event_base_t, int32_t, void* data) {
    WifiController& c = wifiController();
    if (!c._scan_armed) return;   // not a scan of ours (or one we already gave up on)
    const wifi_event_sta_scan_done_t* ev = static_cast<const wifi_event_sta_scan_done_t*>(data);
    c._ev_scan_ok = ev != nullptr && ev->status == 0;
    __sync_synchronize();
    c._ev_scan_done = true;
  }
};
#endif

void WifiController::begin(WifiProfiles* profiles, const WifiTiming& timing) {
  _profiles = profiles;
  // A board in a reboot loop waits longer before each further reboot (RebootLoop.h, #805).
  WifiTiming t = timing;
  t.reboot_after_ms = RebootLoop::waitMs(RebootLoop::record(), timing.reboot_after_ms);
  _reboot_noted = false;
  _core.configure(profiles, t);
  WiFi.mode(WIFI_STA);
#if defined(ESP32)
  WiFi.setAutoReconnect(false);   // the controller decides which network to rejoin
  WiFi.persistent(false);         // do not keep a second copy of the password in the radio's own flash store
  WiFi.onEvent(WifiControllerEvents::onEvent);
  static bool scan_done_registered = false;   // the default event loop exists once WiFi.mode has run
  if (!scan_done_registered) {
    scan_done_registered = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, &WifiControllerEvents::onScanDone,
                                                      nullptr) == ESP_OK;
  }
#endif
  _started = true;
  _scanning = false;
  _scan_armed = false;
  _core.begin(millis());
}

bool WifiController::requestRestart(uint32_t delay_ms) {
  if (!_started) return false;
  _restart_at = millis() + delay_ms;
  _restart_due = true;
  return true;
}

void WifiController::profileChanged(uint8_t index, bool credentials) {
  if (_started) _core.profileChanged(millis(), index, credentials);
}

void WifiController::doConnect(uint8_t i) {
  WIFICTL_LOG("joining profile %u (%s)", (unsigned)i, _profiles->ssid(i));
  _join_at = millis();
  Debug::Rec(Debug::E_WIFI_JOIN).unum("profile", i).str("ssid", _profiles->ssid(i)).boolean("blind", _core.blind());
  if (WiFi.status() == WL_CONNECTED) WiFi.disconnect(false);
#if defined(RP2040_PLATFORM)
  WiFi.setTimeout(5000);   // the join blocks inside the core: cap how long one attempt may stall the mesh loop
  WiFi.beginNoBlock(_profiles->ssid(i), _profiles->pwd(i));   // the join itself still blocks inside the core
#else
  WiFi.begin(_profiles->ssid(i), _profiles->pwd(i));
#endif
}

#if defined(ESP32)
// ESP32: the scan is ours end to end. esp_wifi_scan_start returns at once; the done event (our own handler) says it
// ended; the results are Arduino's table when its handler filled it, else read from the driver; and a scan that has
// not ended after SCAN_BOUND_MS is stopped in the driver so the next one can run.
void WifiController::scanStart(uint32_t now) {
  WiFi.scanDelete();   // Arduino's table from an earlier scan, and its done bit
  wifi_scan_config_t cfg;
  memset(&cfg, 0, sizeof(cfg));   // all channels, any SSID, no hidden networks
  cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;
  cfg.scan_time.active.min = 40;    // ms per channel: leave early when nothing answers ...
  cfg.scan_time.active.max = 120;   // ... never longer than this (Arduino's default is 300)
  _ev_scan_done = false;
  _ev_scan_ok = false;
  _scan_ev_at = 0;
  _scan_t0 = now;
  _scan_armed = true;
  if (esp_wifi_scan_start(&cfg, false) != ESP_OK) {   // refused (a scan the driver still holds): clear it, report failure
    _scan_armed = false;
    esp_wifi_scan_stop();
    WIFICTL_LOG("scan refused");
    _core.scanFailed(now);
    return;
  }
  _scanning = true;
}

void WifiController::scanAbort() {
  _scan_armed = false;
  _scanning = false;
  esp_wifi_scan_stop();
}

void WifiController::scanPoll(uint32_t now) {
  if (_ev_scan_done) {
    if (!_ev_scan_ok) { scanAbort(); _core.scanFailed(now); return; }
    if (!_scan_ev_at) _scan_ev_at = now ? now : 1;
    int n = WiFi.scanComplete();   // Arduino's handler, when it ran, read the driver's list into its own table
    if (n >= 0) {
      for (int k = 0; k < n; k++) _core.scanObserve(cstr(WiFi.SSID(k)), (int8_t)WiFi.RSSI(k));
      WiFi.scanDelete();
    } else if ((uint32_t)(now - _scan_ev_at) >= SCAN_ARDUINO_GRACE_MS) {
      // Arduino never took the event: the list is still in the driver. Read it (and free it) ourselves.
      uint16_t cnt = 0;
      esp_wifi_scan_get_ap_num(&cnt);
      if (cnt > SCAN_MAX_RECORDS) cnt = SCAN_MAX_RECORDS;
      wifi_ap_record_t* rec = cnt ? static_cast<wifi_ap_record_t*>(malloc(sizeof(wifi_ap_record_t) * cnt)) : nullptr;
      if (cnt && !rec) { scanAbort(); _core.scanFailed(now); return; }
      if (cnt && esp_wifi_scan_get_ap_records(&cnt, rec) != ESP_OK) cnt = 0;
      for (uint16_t k = 0; k < cnt; k++) _core.scanObserve(reinterpret_cast<const char*>(rec[k].ssid), rec[k].rssi);
      free(rec);
    } else {
      return;   // give Arduino's tables a moment
    }
    _scan_armed = false;
    _scanning = false;
    _core.scanDone(now);
    return;
  }
  if ((uint32_t)(now - _scan_t0) >= SCAN_BOUND_MS) {
    WIFICTL_LOG("scan did not report");
    scanAbort();
    _core.scanFailed(now);
  }
}
#else
// RP2040: Arduino's async scan, with the same bound.
void WifiController::scanStart(uint32_t now) {
  _scan_t0 = now;
  _scanning = true;
  if (WiFi.scanNetworks(true) == -2) {   // could not start (WIFI_SCAN_FAILED)
    _scanning = false;
    _core.scanFailed(now);
  }
}

void WifiController::scanAbort() {
  _scanning = false;
  WiFi.scanDelete();
}

void WifiController::scanPoll(uint32_t now) {
  int n = WiFi.scanComplete();
  if (n >= 0) {
    for (int k = 0; k < n; k++) _core.scanObserve(cstr(WiFi.SSID(k)), (int8_t)WiFi.RSSI(k));
    WiFi.scanDelete();
    _scanning = false;
    _core.scanDone(now);
  } else if (n != -1 || (uint32_t)(now - _scan_t0) >= SCAN_BOUND_MS) {   // failed, or still running past the bound
    scanAbort();
    _core.scanFailed(now);
  }
}
#endif

void WifiController::loop() {
  if (!_started) return;
  uint32_t now = millis();

#if defined(ESP32)
  if (_ev_got_ip) {
    _ev_got_ip = false;
    const uint8_t was = _core.current();
    _core.onConnected(now);
    if (connected()) {
      char ip[20];
      formatIp(ip, sizeof(ip));
      Debug::Rec(Debug::E_WIFI_JOINED).unum("profile", was).num("rssi", (int32_t)WiFi.RSSI()).str("ip", ip).unum("ms", now - _join_at);
    }
  }
  if (_ev_disc) {
    _ev_disc = false;
    WIFICTL_LOG("disconnected, reason %u (%s)", (unsigned)_ev_reason, _ev_reason == REASON_ASSOC_LEAVE ? "left on purpose" : "counted");
    const WifiDrop d = WifiCore::dropFromReason(_ev_reason);
    {   // the debug ring: every drop with its raw reason, our own leave included
      const uint8_t cur = _core.current();
      Debug::Rec r(Debug::E_WIFI_DROP);
      if (cur != WifiCore::NONE) r.unum("profile", cur); else r.null("profile");
      r.code(_ev_reason).str("name", _ev_reason == REASON_ASSOC_LEAVE ? "left" : dropName(d));
    }
    if (_ev_reason != REASON_ASSOC_LEAVE) _core.onDisconnected(now, d, _ev_ssid, _ev_reason);
  }
#else
  // No Wi-Fi events here: follow the link state.
  uint8_t st = WiFi.status();
  if (_core.state() == WifiState::Connecting && st == WL_CONNECTED) _core.onConnected(now);
  else if (_core.state() == WifiState::Connected && st != WL_CONNECTED) _core.onDisconnected(now, WifiDrop::Other);
  else if (_core.state() == WifiState::Connecting && st == WL_NO_SSID_AVAIL) _core.onDisconnected(now, WifiDrop::NotFound);
  else if (_core.state() == WifiState::Connecting && st == WL_CONNECT_FAILED) _core.onDisconnected(now, WifiDrop::AuthFailed);
#endif

  if (_restart_due && (int32_t)(now - _restart_at) >= 0) {   // net.restart (#800)
    _restart_due = false;
    WIFICTL_LOG("restart asked for: the Wi-Fi stack off and on, the controller afresh");
    if (_scanning) scanAbort();
    _scanning = false;
    _scan_armed = false;
    restartStack();
    _core.begin(now);
    return;
  }
  if (_scanning) scanPoll(now);

  WifiAction a = _core.poll(now);
  if (_core.rebootWanted() && !_reboot_noted) {   // the host reboots on this (#787): count it before it does (#805)
    _reboot_noted = true;
    RebootLoop::noteReboot(RebootLoop::record(), RebootLoop::R_WIFI);
  }
  if (_core.connectedMs(now) >= RebootLoop::HEALTHY_MS) RebootLoop::noteHealthy(RebootLoop::record());
  switch (a.kind) {
    case WifiAction::Scan:
      WIFICTL_LOG("scanning");
      scanStart(now);
      break;
    case WifiAction::Connect:
      if (_scanning) scanAbort();   // a join while a scan runs (a profile edit): leave the driver idle
      doConnect(a.profile);
      break;
    case WifiAction::Disconnect:
      WiFi.disconnect(false);
      break;
    case WifiAction::Restart:
      WIFICTL_LOG("join timed out with the network in view: restarting the Wi-Fi stack (%u)", (unsigned)_core.stackRestarts());
      if (_scanning) scanAbort();
      restartStack();
      break;
    default:
      break;
  }
}

// After an access point rebooted, joins timed out for two hours until the device rebooted (#787): something in the driver
// or the network stack outlives a disconnect. Turning the stack off and on again starts the driver afresh, as a boot does.
void WifiController::restartStack() {
  WiFi.disconnect(false);
  WiFi.mode(WIFI_OFF);
  WiFi.mode(WIFI_STA);
#if defined(ESP32)
  WiFi.setAutoReconnect(false);
  WiFi.persistent(false);
#endif
}

void WifiController::formatIp(char* out, size_t cap) {
  out[0] = 0;
  if (connected()) snprintf(out, cap, "%s", cstr(WiFi.localIP().toString()));
}

void WifiController::snapshot(Snapshot* out) {
  *out = Snapshot();
  out->started = _started;
  if (!_started) return;
  out->state = _core.state();
  out->profile = _core.current();
  if (out->profile != WifiCore::NONE) out->ssid = _profiles->ssid(out->profile);
  if (out->state == WifiState::Connected) {
    out->rssi = WiFi.RSSI();
    formatIp(out->ip, sizeof(out->ip));
    out->up_s = _core.connectedMs(millis()) / 1000;
  }
  const uint8_t f = out->profile != WifiCore::NONE ? out->profile : _core.lastFailProfile();
  if (f != WifiCore::NONE) {
    out->last_fail = _core.lastFail(f);
    out->last_raw = _core.lastRaw(f);
    if (out->last_fail != WifiFail::None) out->last_fail_profile = f;
  }
  const uint32_t now = millis();
  out->why = _core.backoffWhy();
  out->next_try_ms = _core.nextTryMs(now);
  out->scan_known = _core.scanKnown();
  out->scan_ok = _core.lastScanOk();
  out->scan_age_s = _core.lastScanAgeMs(now) / 1000;
  out->scan_heard = _core.lastScanHeard();
}

void WifiController::formatStatus(char* out, size_t cap) {
  if (!_started) { snprintf(out, cap, "> off"); return; }
  uint32_t now = millis();
  WifiState st = _core.state();
  uint8_t cur = _core.current();
  if (st == WifiState::Connected && cur != WifiCore::NONE) {
    char ip[20];
    formatIp(ip, sizeof(ip));
    snprintf(out, cap, "> connected profile=%u ssid=%s rssi=%d ip=%s up=%lus", (unsigned)cur, _profiles->ssid(cur),
             (int)WiFi.RSSI(), ip, (unsigned long)(_core.connectedMs(now) / 1000));
  } else if (st == WifiState::Connecting && cur != WifiCore::NONE) {
    snprintf(out, cap, "> connecting profile=%u ssid=%s", (unsigned)cur, _profiles->ssid(cur));
  } else if (st == WifiState::Backoff) {
    // > backoff next=<s>s why=<why> last=<fail>[ profile=<n>] scan=<age>s|failed|none heard=<slot>:<rssi>,...|none
    Snapshot s;
    snapshot(&s);
    char last[16];
    WifiCore::lastText(s.last_fail, s.last_raw, last, sizeof(last));
    int n = snprintf(out, cap, "> backoff next=%lus why=%s last=%s", (unsigned long)((s.next_try_ms + 999) / 1000),
                     WifiCore::whyName(s.why), last);
    if (n > 0 && (size_t)n < cap && s.last_fail_profile != WifiCore::NONE)
      n += snprintf(out + n, cap - n, " profile=%u", (unsigned)s.last_fail_profile);
    if (n > 0 && (size_t)n < cap) {
      if (!s.scan_known) n += snprintf(out + n, cap - n, " scan=none");
      else if (!s.scan_ok) n += snprintf(out + n, cap - n, " scan=failed");
      else n += snprintf(out + n, cap - n, " scan=%lus", (unsigned long)s.scan_age_s);
    }
    bool any = false;
    for (uint8_t i = 0; i < WifiProfiles::COUNT && n > 0 && (size_t)n < cap; i++) {
      if (!_profiles->configured(i) || !_core.visible(i)) continue;
      n += snprintf(out + n, cap - n, "%s%u:%d", any ? "," : " heard=", (unsigned)i, (int)_core.rssiOf(i));
      any = true;
    }
    if (!any && n > 0 && (size_t)n < cap) snprintf(out + n, cap - n, " heard=none");
  } else {
    snprintf(out, cap, "> %s", WifiCore::stateName(st));
  }
}
