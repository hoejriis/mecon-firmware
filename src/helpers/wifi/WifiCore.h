#pragma once
// Decision logic of the Wi-Fi controller: which profile to join, when to fail over, when to go back to a better
// one, how long to back off. Platform-free (no Arduino, no ESP32 headers): the controller feeds it observations
// and time, it answers with one action at a time. Unit-tested natively (test/test_wifi_core).
//
// Rules:
//  * Selection: among the profiles seen in the last scan and not cooling down, the highest priority wins;
//    equal priorities go to the lower profile number.
//  * Failover: an auth failure, a not-found, a connect timeout or repeated quick drops put the profile into a
//    cooldown (auth failures escalate, so a wrong password is not retried every minute) and the next visible
//    profile is tried.
//  * Return: while on a profile that is not the best configured one, rescan periodically; switch up only to a
//    profile that has been seen in every scan for the whole hold-down time.
//  * Nothing reachable: back off (doubling, capped), then scan again.
//  * A scan that could not run or never reported (scanFailed) tells nothing about what is in range, so the
//    highest-priority profile that is not cooling down is tried directly ("blind join"). That also joins a hidden
//    network when the scan is broken. Blind joins rotate: a profile that had a blind try is skipped until every other
//    configured profile not cooling down has had one, then the round starts over at the top (a link or a profile edit
//    also starts it over). A cooldown alone does not do this: the backoff between attempts outlasts it.
//  * A blind join that times out counts toward the stack restart and the reboot net like a timeout against a network the
//    scan saw: a driver that cannot even scan is the stuck driver they are for. Only a scan that ran and saw none of the
//    configured networks ends the count before a restart.
#include <stdint.h>
#include "WifiProfiles.h"

enum class WifiState : uint8_t { Off, Idle, Scanning, Connecting, Connected, Backoff };
enum class WifiFail : uint8_t { None, NotFound, AuthFailed, Disconnects, Timeout, Other };
// Why the link went away, as far as the platform tells.
enum class WifiDrop : uint8_t { NotFound, AuthFailed, Timeout, Other };
// Why the core is in backoff (docs/contract/DEBUG.md, the wifi backoff event): no profile configured; a configured
// network was heard but is cooling down after a failure; or none of them was heard.
enum class WifiWhy : uint8_t { None, NoneHeard, Cooling, NoProfile };

struct WifiTiming {
  uint32_t scan_timeout_ms = 20000;       // a scan that never reports back counts as one that found nothing
  uint32_t connect_timeout_ms = 20000;    // join + DHCP
  uint32_t join_drop_settle_ms = 1000;    // a drop reported while joining counts only if no link follows within this
  // An auth failure naming the network being joined, this soon after the join began, is the driver's late report of the
  // previous attempt when that was another profile of the same network that failed auth (#144), not this join's.
  uint32_t same_net_late_ms = 3000;
  uint32_t rescan_ms = 60000;             // between upgrade scans while on a lower-priority profile
  uint32_t hold_down_ms = 120000;         // a better profile must be seen this long before switching up
  uint32_t backoff_min_ms = 5000;         // nothing reachable: wait this long, doubling ...
  uint32_t backoff_max_ms = 300000;       // ... up to this
  uint32_t fail_cooldown_ms = 15000;      // a profile that timed out is skipped this long
  uint32_t auth_cooldown_ms = 120000;     // wrong password: skipped this long, doubling per consecutive failure ...
  uint32_t auth_cooldown_max_ms = 3600000;  // ... up to this
  uint32_t stable_ms = 30000;             // a link that lasted this long was a good one
  uint8_t max_quick_drops = 3;            // this many drops before stable_ms put the profile into cooldown
  uint32_t drop_cooldown_ms = 120000;
  // A join that times out against a network the last scan saw, or a blind join (the scan failed) that times out, can leave the driver unable to join again until the stack
  // restarts (#787: after an access point reboot, 2 h of timeouts that one reboot cleared; #833: a driver whose scans
  // fail and whose blind joins time out). This many consecutive such timeouts restart the Wi-Fi stack ...
  uint8_t restart_after_timeouts = 3;
  // ... and if no link has come back this long after the first of them, with a restart already done, the core asks for a
  // reboot (rebootWanted()). Before a restart, a scan that ran and saw no configured network ends the count, so a device
  // away from its networks never asks (a scan that failed does not: it says nothing about what is in range). After one it does not: on 2026-12-11 a restarted stack stopped seeing the network it
  // had just failed to join, and the count ended where only a reboot would have helped (#787). The clock is checked on
  // every poll, not only when a join times out, because a stack that no longer sees the network has no joins to time out.
  uint32_t reboot_after_ms = 600000;
};

// The security of a network a scan heard, as diag.wifi.scan names it (docs/contract/DEBUG.md section 4).
enum class WifiAuth : uint8_t { Open, Wep, Wpa, Wpa2, Wpa3, Wpa2Wpa3, Enterprise, Unknown };
// What askScan() found: a scan was started or is already coming or running; the controller is joining (not now); no controller.
enum class ScanAsk : uint8_t { Started, Running, Joining, Off };

struct WifiAction {
  enum Kind : uint8_t { None, Scan, Connect, Disconnect, Restart } kind = None;   // Restart: the Wi-Fi stack off and on
  uint8_t profile = 0;   // for Connect
};

class WifiCore {
public:
  static constexpr uint8_t NONE = 0xFF;

  WifiCore() { }
  WifiCore(const WifiProfiles* profiles, const WifiTiming& timing = WifiTiming());
  void configure(const WifiProfiles* profiles, const WifiTiming& timing = WifiTiming());

  // ---- lifecycle
  void begin(uint32_t now);                 // start: scan, then join
  void stop();                              // Off; the caller drops the link
  // A profile was edited. `credentials`: SSID or password (not only the priority). Re-evaluates without a reboot.
  void profileChanged(uint32_t now, uint8_t index, bool credentials);

  // ---- the next thing the platform layer must do (call every loop; None when nothing)
  WifiAction poll(uint32_t now);

  // ---- observations from the platform layer
  void scanObserve(const char* ssid, int8_t rssi);   // one scan result (any number of them, between poll()=Scan and scanDone)
  void scanDone(uint32_t now);
  void scanFailed(uint32_t now);                     // the scan could not start, was aborted, or never reported
  void onConnected(uint32_t now);
  // `ssid`: the network the drop was for, where the platform reports it (ESP32); null or empty when unknown.
  // `raw`: the platform's own reason code (ESP-IDF wifi_err_reason_t), 0 when unknown; kept per profile for the listing.
  void onDisconnected(uint32_t now, WifiDrop reason, const char* ssid = nullptr, uint8_t raw = 0);

  // A scan for diag.wifi.scan, outside the join logic's own schedule. While connected (or idle, or backing off) it is the
  // background scan of the upgrade check: the link stays up and no join follows it. While scanning already, it is that scan.
  ScanAsk askScan();
  uint32_t scanSeq() const { return _scan_seq; }   // counts the scans that have ended, by finishing or failing
  // ESP-IDF's wifi_auth_mode_t, and the encryption codes of the RP2040 Arduino core, as the contract names them.
  static WifiAuth authFromIdf(uint8_t mode);
  static WifiAuth authFromRp2040(uint8_t enc);
  static const char* authName(WifiAuth a);   // null for Unknown

  // ---- status
  WifiState state() const { return _state; }
  bool blind() const { return _blind; }   // the join in progress was chosen without a scan result
  uint8_t current() const { return _state == WifiState::Connecting || _state == WifiState::Connected ? _cur : NONE; }
  uint8_t lastRaw(uint8_t i) const { return i < WifiProfiles::COUNT ? _p[i].raw : 0; }   // raw reason of the last failure, 0 if none known
  WifiFail lastFail(uint8_t i) const { return i < WifiProfiles::COUNT ? _p[i].fail : WifiFail::None; }
  bool visible(uint8_t i) const { return i < WifiProfiles::COUNT && _p[i].vis; }
  int8_t rssiOf(uint8_t i) const { return _p[i].rssi; }
  uint32_t connectedMs(uint32_t now) const { return _state == WifiState::Connected ? now - _connected_at : 0; }
  bool blindJoin() const { return _blind && _state == WifiState::Connecting; }   // the join in progress is a blind one
  uint32_t connectCount() const { return _connect_count; }   // joins that succeeded since begin()
  uint8_t stackRestarts() const { return _restarts; }        // Restart actions since the last link (#787)
  bool rebootWanted() const { return _reboot_wanted; }      // the stack restarts did not help (#787)
  // ---- why a board is not joined (docs/WIFI.md, "Why a board is in backoff")
  WifiWhy backoffWhy() const { return _state == WifiState::Backoff ? _why : WifiWhy::None; }
  // ms until the next attempt while in backoff, 0 otherwise (or when it is due)
  uint32_t nextTryMs(uint32_t now) const {
    return _state == WifiState::Backoff && !reached(now, _backoff_until) ? _backoff_until - now : 0;
  }
  // The profile of the most recent failure (any profile), NONE when none is held: what to show while no profile is current.
  uint8_t lastFailProfile() const { return _last_fail_p; }
  // The last scan that ended, by finishing or failing: whether one has, its age, whether it ran, how many networks it heard.
  bool scanKnown() const { return _scan_known; }
  uint32_t lastScanAgeMs(uint32_t now) const { return _scan_known ? now - _last_scan_at : 0; }
  bool lastScanOk() const { return _last_scan_ok; }
  uint16_t lastScanHeard() const { return _last_scan_heard; }
  static const char* whyName(WifiWhy w);
  static const char* stateName(WifiState s);
  static const char* failName(WifiFail f);
  // The last failure as listed: the name, and for Other with a known raw reason `other(<n>)`. Returns snprintf's count.
  static int lastText(WifiFail f, uint8_t raw, char* out, size_t cap);
  // ESP-IDF disconnect reason number -> WifiDrop (platform-free, so it is unit-tested natively).
  static WifiDrop dropFromReason(uint8_t reason);

private:
  struct Per {
    bool vis;             // seen in the last scan
    bool seen_now;        // seen in the scan in progress
    int8_t rssi;
    uint32_t vis_since;   // when the current run of consecutive sightings began
    bool skip_hold;       // edited by the owner: the next sighting counts as having waited out the hold-down
    bool cooling;
    uint32_t cool_until;
    bool blind_tried;     // had a blind join since the last link, edit or full round (scanFailed rotates through the profiles)
    WifiFail fail;
    uint8_t raw;          // raw platform reason of the last failure, 0 if unknown
    uint8_t auth_fails;   // consecutive, reset by a successful join or an edit
    uint8_t quick_drops;
  };

  const WifiProfiles* _profiles = nullptr;
  WifiTiming _t;
  WifiState _state = WifiState::Off;
  Per _p[WifiProfiles::COUNT];
  uint8_t _cur = NONE;
  uint32_t _state_since = 0;
  uint32_t _connected_at = 0;
  uint32_t _connect_count = 0;
  bool _scan_pending = false;       // a Scan action is owed
  bool _scan_running = false;       // a scan was started and has not reported
  uint16_t _scan_heard = 0;         // networks the running scan reported (the debug ring's scan entry)
  bool _force_scan = false;         // askScan(): a background scan is owed
  uint32_t _scan_seq = 0;           // scans ended since begin(), by finishing or failing
  bool _scan_upgrade = false;       // ... while connected, looking for a better profile
  uint32_t _scan_started = 0;
  uint32_t _last_upgrade_scan = 0;
  bool _upgrade_scan_due_now = false;
  bool _blind = false;              // the join in progress was chosen without a scan result
  bool _drop_pending = false;       // a drop reported while joining, not yet counted (join_drop_settle_ms)
  WifiDrop _drop_reason = WifiDrop::Other;
  uint8_t _drop_raw = 0;
  uint32_t _drop_at = 0;
  WifiAction _pending;
  uint32_t _backoff_ms = 0;
  uint32_t _backoff_until = 0;
  uint8_t _join_timeouts = 0;       // consecutive join timeouts against a network in view, since the last link or restart
  uint8_t _restarts = 0;            // stack restarts since the last link
  uint32_t _stuck_since = 0;        // the first such timeout since the last link (0: none); after a restart only a link ends it
  bool _reboot_wanted = false;
  WifiWhy _why = WifiWhy::None;     // of the current backoff
  uint8_t _last_fail_p = NONE;      // the profile of the most recent failure
  uint8_t _auth_fail_p = NONE;      // the profile of the most recent auth failure (#144)
  bool _scan_known = false;         // a scan has ended since begin()
  bool _last_scan_ok = false;       // ... and it ran (false: it failed or was stopped)
  uint16_t _last_scan_heard = 0;    // networks it heard
  uint32_t _last_scan_at = 0;       // when it ended

  static bool reached(uint32_t now, uint32_t deadline) { return (int32_t)(now - deadline) >= 0; }
  bool cooling(uint8_t i, uint32_t now);
  void startCooldown(uint8_t i, uint32_t now, uint32_t ms);
  uint8_t best(uint32_t now, int min_prio_exclusive, bool require_hold_down);
  bool betterExists(uint32_t now);
  void connectTo(uint32_t now, uint8_t i);
  void chooseOrBackoff(uint32_t now);
  void enterBackoff(uint32_t now);
  void failProfile(uint32_t now, uint8_t i, WifiFail why, uint8_t raw = 0);
  bool noteJoinTimeout(uint32_t now, bool in_view);   // true: restart the stack now
  void clearStuck() { _join_timeouts = 0; _restarts = 0; _stuck_since = 0; _reboot_wanted = false; }
  void scanEnded(uint32_t now, bool ok);
  void beginScan(uint32_t now) { _state = WifiState::Scanning; _state_since = now; _scan_pending = true; }
};
