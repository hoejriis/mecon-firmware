#include "WifiCore.h"
#include "../DebugRing.h"
#include <string.h>
#include <stdio.h>

WifiCore::WifiCore(const WifiProfiles* profiles, const WifiTiming& timing) : _profiles(profiles), _t(timing) {
  memset(_p, 0, sizeof(_p));
}

void WifiCore::configure(const WifiProfiles* profiles, const WifiTiming& timing) {
  _profiles = profiles;
  _t = timing;
  memset(_p, 0, sizeof(_p));
}

const char* WifiCore::stateName(WifiState s) {
  switch (s) {
    case WifiState::Off: return "off";
    case WifiState::Idle: return "no-profile";
    case WifiState::Scanning: return "scanning";
    case WifiState::Connecting: return "connecting";
    case WifiState::Connected: return "connected";
    case WifiState::Backoff: return "backoff";
  }
  return "?";
}

const char* WifiCore::whyName(WifiWhy w) {
  switch (w) {
    case WifiWhy::None: return "none";
    case WifiWhy::NoneHeard: return "none-heard";
    case WifiWhy::Cooling: return "cooling";
    case WifiWhy::NoProfile: return "no-profile";
  }
  return "?";
}

int WifiCore::lastText(WifiFail f, uint8_t raw, char* out, size_t cap) {
  if (f == WifiFail::Other && raw != 0) return snprintf(out, cap, "other(%u)", (unsigned)raw);
  return snprintf(out, cap, "%s", failName(f));
}

// ESP-IDF wifi_err_reason_t numbers, as numbers so a differing IDF enum naming cannot break the build.
WifiDrop WifiCore::dropFromReason(uint8_t r) {
  switch (r) {
    case 15:    // 4WAY_HANDSHAKE_TIMEOUT: wrong passphrase on WPA2
    case 202:   // AUTH_FAIL
    case 204:   // HANDSHAKE_TIMEOUT
      return WifiDrop::AuthFailed;
    case 201:   // NO_AP_FOUND
      return WifiDrop::NotFound;
    case 2:     // AUTH_EXPIRE: authentication was not answered in time
    case 4:     // ASSOC_EXPIRE: association was not answered in time
    case 39:    // TIMEOUT
    case 200:   // BEACON_TIMEOUT: the access point went silent
      return WifiDrop::Timeout;
    default:
      return WifiDrop::Other;
  }
}

const char* WifiCore::failName(WifiFail f) {
  switch (f) {
    case WifiFail::None: return "none";
    case WifiFail::NotFound: return "not-found";
    case WifiFail::AuthFailed: return "auth";
    case WifiFail::Disconnects: return "drops";
    case WifiFail::Timeout: return "timeout";
    case WifiFail::Other: return "other";
  }
  return "?";
}

void WifiCore::begin(uint32_t now) {
  memset(_p, 0, sizeof(_p));
  _cur = NONE;
  _scan_running = _scan_upgrade = _scan_pending = _force_scan = false;
  _blind = false;
  _pending = WifiAction();
  _backoff_ms = 0;
  _connect_count = 0;
  _why = WifiWhy::None;
  _last_fail_p = NONE;
  _auth_fail_p = NONE;
  _scan_known = _last_scan_ok = false;
  _last_scan_heard = 0;
  clearStuck();
  if (_profiles->configuredCount() == 0) {
    _state = WifiState::Idle;
    _state_since = now;
    return;
  }
  beginScan(now);
}

void WifiCore::stop() {
  _state = WifiState::Off;
  _cur = NONE;
  _scan_running = _scan_upgrade = _scan_pending = _force_scan = false;
  _pending = WifiAction();
}

void WifiCore::profileChanged(uint32_t now, uint8_t index, bool credentials) {
  if (_state == WifiState::Off || index >= WifiProfiles::COUNT) return;
  // An edit is the owner fixing something: forget what was held against the profile.
  Per& p = _p[index];
  p.cooling = false;
  p.auth_fails = 0;
  p.quick_drops = 0;
  p.fail = WifiFail::None;
  p.raw = 0;
  if (_last_fail_p == index) _last_fail_p = NONE;
  if (_auth_fail_p == index) _auth_fail_p = NONE;
  p.blind_tried = false;
  p.skip_hold = true;   // the owner just fixed it: no reason to make them wait for the hold-down as well
  if (credentials) { p.vis = false; p.vis_since = 0; }
  bool on_it = (_state == WifiState::Connecting || _state == WifiState::Connected) && _cur == index;
  if (_profiles->configuredCount() == 0) {
    if (on_it || _state == WifiState::Connected) _pending.kind = WifiAction::Disconnect;
    _state = WifiState::Idle;
    _cur = NONE;
    _scan_pending = _scan_running = _scan_upgrade = false;
    return;
  }
  if (on_it && credentials) {
    // The link in use was edited: drop it and start over.
    _pending.kind = WifiAction::Disconnect;
    _cur = NONE;
    _backoff_ms = 0;
    beginScan(now);
  } else if (_state == WifiState::Connected) {
    _upgrade_scan_due_now = true;   // look for a better profile at once instead of at the next period
  } else if (_state == WifiState::Idle || _state == WifiState::Backoff) {
    _backoff_ms = 0;
    beginScan(now);
  }
}

bool WifiCore::cooling(uint8_t i, uint32_t now) {
  Per& p = _p[i];
  if (p.cooling && reached(now, p.cool_until)) p.cooling = false;
  return p.cooling;
}

void WifiCore::startCooldown(uint8_t i, uint32_t now, uint32_t ms) {
  _p[i].cooling = true;
  _p[i].cool_until = now + ms;
}

// Highest-priority profile that is configured, seen in the last scan and not cooling down, with a priority above
// `min_prio_exclusive` (-1 = any). With `require_hold_down` it must also have been seen for the hold-down time.
uint8_t WifiCore::best(uint32_t now, int min_prio_exclusive, bool require_hold_down) {
  uint8_t pick = NONE;
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) {
    if (!_profiles->configured(i) || !_p[i].vis || cooling(i, now)) continue;
    if ((int)_profiles->priority(i) <= min_prio_exclusive) continue;
    if (require_hold_down && (uint32_t)(now - _p[i].vis_since) < _t.hold_down_ms) continue;
    if (pick == NONE || _profiles->priority(i) > _profiles->priority(pick)) pick = i;   // strict: ties keep the lower number
  }
  return pick;
}

// Is there any configured profile above the current one that could still be worth a scan?
bool WifiCore::betterExists(uint32_t now) {
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) {
    if (i != _cur && _profiles->configured(i) && _profiles->priority(i) > _profiles->priority(_cur) && !cooling(i, now))
      return true;
  }
  return false;
}

void WifiCore::connectTo(uint32_t now, uint8_t i) {
  _cur = i;
  _blind = false;
  _drop_pending = false;
  _state = WifiState::Connecting;
  _state_since = now;
  _pending.kind = WifiAction::Connect;
  _pending.profile = i;
}

void WifiCore::enterBackoff(uint32_t now) {
  _backoff_ms = _backoff_ms == 0 ? _t.backoff_min_ms : (_backoff_ms * 2 > _t.backoff_max_ms ? _t.backoff_max_ms : _backoff_ms * 2);
  _state = WifiState::Backoff;
  _state_since = now;
  _backoff_until = now + _backoff_ms;
  // Why (DEBUG.md): nothing configured; a configured network heard but cooling down; or none heard.
  bool configured = false, cooling_heard = false;
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) {
    if (!_profiles->configured(i)) continue;
    configured = true;
    if (_p[i].vis && cooling(i, now)) cooling_heard = true;
  }
  _why = !configured ? WifiWhy::NoProfile : cooling_heard ? WifiWhy::Cooling : WifiWhy::NoneHeard;
  Debug::Rec(Debug::E_WIFI_BACKOFF).unum("ms", _backoff_ms).str("why", whyName(_why));
  _cur = NONE;
  _pending.kind = WifiAction::Disconnect;   // stop any join still in progress
}

void WifiCore::chooseOrBackoff(uint32_t now) {
  uint8_t pick = best(now, -1, false);
  if (pick == NONE) enterBackoff(now);
  else connectTo(now, pick);
}

void WifiCore::failProfile(uint32_t now, uint8_t i, WifiFail why, uint8_t raw) {
  Per& p = _p[i];
  p.fail = why;
  p.raw = raw;
  _last_fail_p = i;
  if (why == WifiFail::AuthFailed) _auth_fail_p = i;
  switch (why) {
    case WifiFail::AuthFailed: {
      uint32_t ms = _t.auth_cooldown_ms;
      for (uint8_t k = 0; k < p.auth_fails && ms < _t.auth_cooldown_max_ms; k++) ms *= 2;
      if (ms > _t.auth_cooldown_max_ms) ms = _t.auth_cooldown_max_ms;
      if (p.auth_fails < 255) p.auth_fails++;
      startCooldown(i, now, ms);
      break;
    }
    case WifiFail::NotFound:
      p.vis = false;   // it is not there; the next scan decides whether it is back
      if (_blind) startCooldown(i, now, _t.fail_cooldown_ms);   // a guess that missed: let the next attempt guess another
      break;
    case WifiFail::Disconnects:
      startCooldown(i, now, _t.drop_cooldown_ms);
      p.quick_drops = 0;
      break;
    default:
      startCooldown(i, now, _t.fail_cooldown_ms);
      break;
  }
}

WifiAction WifiCore::poll(uint32_t now) {
  if (_restarts > 0 && _stuck_since != 0 && (uint32_t)(now - _stuck_since) >= _t.reboot_after_ms) _reboot_wanted = true;
  if (_pending.kind != WifiAction::None) {
    WifiAction a = _pending;
    _pending = WifiAction();
    return a;
  }
  WifiAction a;
  if (_force_scan && !_scan_running && (_state == WifiState::Idle || _state == WifiState::Backoff || _state == WifiState::Connected)) {
    _force_scan = false;
    if (_state == WifiState::Connected) _last_upgrade_scan = now;
    _scan_running = true;
    _scan_upgrade = true;   // a background scan: scanDone() and scanFailed() leave the state and the link alone
    _scan_started = now;
    _scan_heard = 0;
    for (auto& p : _p) p.seen_now = false;
    a.kind = WifiAction::Scan;
    return a;
  }
  switch (_state) {
    case WifiState::Off:
    case WifiState::Idle:
      break;
    case WifiState::Scanning:
      if (_scan_pending) {
        _scan_pending = false;
        _scan_running = true;
        _scan_started = now;
        _scan_heard = 0;
        for (auto& p : _p) p.seen_now = false;
        a.kind = WifiAction::Scan;
      } else if (_scan_running && (uint32_t)(now - _scan_started) >= _t.scan_timeout_ms) {
        scanFailed(now);   // a scan that never answers: nothing is known, so try the best profile directly
        return poll(now);
      }
      break;
    case WifiState::Backoff:
      if (reached(now, _backoff_until) && !_scan_running) beginScan(now);
      break;
    case WifiState::Connecting:
      if (_drop_pending && (uint32_t)(now - _drop_at) >= _t.join_drop_settle_ms) {   // no link followed: a real failure
        _drop_pending = false;
        failProfile(now, _cur, _drop_reason == WifiDrop::AuthFailed ? WifiFail::AuthFailed
                               : _drop_reason == WifiDrop::NotFound ? WifiFail::NotFound
                               : _drop_reason == WifiDrop::Timeout ? WifiFail::Timeout : WifiFail::Other, _drop_raw);
        chooseOrBackoff(now);
        return poll(now);
      }
      if ((uint32_t)(now - _state_since) >= _t.connect_timeout_ms) {
        // The last scan saw it (the network is there, the join is not), or no scan could say and the join was blind: a
        // driver that cannot even scan is the stuck driver the restart is for. Only a scan that ran and saw nothing says
        // the device is away.
        const bool in_view = _blind || _p[_cur].vis;
        failProfile(now, _cur, WifiFail::Timeout);
        a.kind = noteJoinTimeout(now, in_view) ? WifiAction::Restart : WifiAction::Disconnect;
        chooseOrBackoff(now);
        return a;
      }
      break;
    case WifiState::Connected:
      if (_scan_running) {
        if ((uint32_t)(now - _scan_started) >= _t.scan_timeout_ms) scanFailed(now);
      } else if ((_upgrade_scan_due_now || (uint32_t)(now - _last_upgrade_scan) >= _t.rescan_ms) && betterExists(now)) {
        _upgrade_scan_due_now = false;
        _last_upgrade_scan = now;
        _scan_running = true;
        _scan_upgrade = true;
        _scan_started = now;
        _scan_heard = 0;
        for (auto& p : _p) p.seen_now = false;
        a.kind = WifiAction::Scan;
      } else if (_upgrade_scan_due_now || (uint32_t)(now - _last_upgrade_scan) >= _t.rescan_ms) {
        _upgrade_scan_due_now = false;
        _last_upgrade_scan = now;   // nothing better to look for; check again next period
      }
      break;
  }
  return a;
}

bool WifiCore::noteJoinTimeout(uint32_t now, bool in_view) {
  if (!in_view) return false;
  if (_stuck_since == 0) _stuck_since = now ? now : 1;
  bool restart = false;
  if (++_join_timeouts >= _t.restart_after_timeouts) {
    _join_timeouts = 0;
    if (_restarts < 255) _restarts++;
    restart = true;
  }
  return restart;
}

void WifiCore::scanObserve(const char* ssid, int8_t rssi) {
  if (!_scan_running) return;
  _scan_heard++;
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) {
    if (_profiles->configured(i) && strcmp(_profiles->ssid(i), ssid) == 0) {
      if (!_p[i].seen_now || rssi > _p[i].rssi) _p[i].rssi = rssi;   // several access points: the strongest
      _p[i].seen_now = true;
    }
  }
}

ScanAsk WifiCore::askScan() {
  switch (_state) {
    case WifiState::Off: return ScanAsk::Off;
    case WifiState::Scanning: return ScanAsk::Running;   // the join logic's own scan is owed or running
    case WifiState::Connecting: return ScanAsk::Joining;
    default: break;
  }
  if (_scan_running || _force_scan) return ScanAsk::Running;
  _force_scan = true;
  return ScanAsk::Started;
}

WifiAuth WifiCore::authFromIdf(uint8_t m) {
  switch (m) {
    case 0: return WifiAuth::Open;
    case 1: return WifiAuth::Wep;
    case 2: return WifiAuth::Wpa;
    case 3: case 4: return WifiAuth::Wpa2;       // WPA2-PSK, and WPA/WPA2-PSK, which a WPA2 station joins
    case 5: case 10: return WifiAuth::Enterprise; // WPA2-Enterprise, WPA3-Enterprise 192-bit
    case 6: case 11: return WifiAuth::Wpa3;
    case 7: case 12: return WifiAuth::Wpa2Wpa3;
    case 9: return WifiAuth::Open;               // OWE: encrypted with no passphrase
    default: return WifiAuth::Unknown;           // WAPI and what a newer driver adds
  }
}

WifiAuth WifiCore::authFromRp2040(uint8_t e) {
  switch (e) {
    case 7: return WifiAuth::Open;   // ENC_TYPE_NONE
    case 5: return WifiAuth::Wep;
    case 2: return WifiAuth::Wpa;    // TKIP
    case 4: return WifiAuth::Wpa2;   // CCMP
    default: return WifiAuth::Unknown;
  }
}

const char* WifiCore::authName(WifiAuth a) {
  switch (a) {
    case WifiAuth::Open: return "open";
    case WifiAuth::Wep: return "wep";
    case WifiAuth::Wpa: return "wpa";
    case WifiAuth::Wpa2: return "wpa2";
    case WifiAuth::Wpa3: return "wpa3";
    case WifiAuth::Wpa2Wpa3: return "wpa2-wpa3";
    case WifiAuth::Enterprise: return "enterprise";
    default: return nullptr;
  }
}

void WifiCore::scanEnded(uint32_t now, bool ok) {
  _scan_seq++;
  _scan_known = true;
  _last_scan_ok = ok;
  _last_scan_heard = ok ? _scan_heard : 0;
  _last_scan_at = now;
}

void WifiCore::scanDone(uint32_t now) {
  if (!_scan_running) return;
  _scan_running = false;
  scanEnded(now, true);
  {   // the debug ring: how many networks, and which configured ones with their signal (never another network's name)
    char buf[64];
    Debug::List heard(buf, sizeof(buf));
    for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) {
      if (!_profiles->configured(i) || !_p[i].seen_now) continue;
      char item[32];
      snprintf(item, sizeof(item), "{\"profile\":%u,\"rssi\":%d}", (unsigned)i, (int)_p[i].rssi);
      heard.add(item);
    }
    Debug::Rec(Debug::E_WIFI_SCAN).unum("heard", _scan_heard).list("profiles", heard).unum("ms", now - _scan_started);
  }
  for (auto& p : _p) {
    if (p.seen_now) {
      if (!p.vis) p.vis_since = now;   // a new run of sightings begins
      if (p.skip_hold) { p.vis_since = now - _t.hold_down_ms; p.skip_hold = false; }
      p.vis = true;
    } else {
      p.vis = false;                   // a miss resets the hold-down clock
    }
  }
  bool any = false;
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) any = any || (_profiles->configured(i) && _p[i].vis);
  // None of the networks is here: before a restart, a timeout says nothing about the stack. After one, the restarted
  // stack not seeing the network it failed to join is the fault itself, so only a link ends the count (#787).
  if (!any && _restarts == 0) clearStuck();
  if (_scan_upgrade) {
    _scan_upgrade = false;
    if (_state != WifiState::Connected) return;
    uint8_t pick = best(now, _profiles->priority(_cur), true);
    if (pick != NONE) connectTo(now, pick);   // the adapter drops the old link as part of joining
    return;
  }
  if (_state == WifiState::Scanning) chooseOrBackoff(now);
}

// The scan told nothing. While connected (an upgrade scan) that changes nothing. Otherwise every sighting is stale,
// so no profile counts as visible, and the best profile that is not cooling down is joined directly.
void WifiCore::scanFailed(uint32_t now) {
  if (!_scan_running) return;
  _scan_running = false;
  scanEnded(now, false);
  if (_scan_upgrade) {
    _scan_upgrade = false;
    return;
  }
  if (_state != WifiState::Scanning) return;
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) _p[i].vis = false;
  // Rotate: a profile that has had a blind try is skipped until every other one not cooling down has had its turn.
  uint8_t pick = NONE;
  for (int round = 0; round < 2 && pick == NONE; round++) {
    for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) {
      if (!_profiles->configured(i) || cooling(i, now) || _p[i].blind_tried) continue;
      bool higher = pick == NONE || _profiles->priority(i) > _profiles->priority(pick);   // ties keep the lower number
      if (higher) pick = i;
    }
    if (pick == NONE) for (auto& p : _p) p.blind_tried = false;   // all had their turn: start over at the top
  }
  if (pick == NONE) { enterBackoff(now); return; }
  connectTo(now, pick);
  _blind = true;
  _p[pick].blind_tried = true;
}

void WifiCore::onConnected(uint32_t now) {
  if (_state != WifiState::Connecting) return;
  _drop_pending = false;   // a drop reported just before belonged to an attempt this link superseded
  _state = WifiState::Connected;
  _state_since = _connected_at = now;
  _last_upgrade_scan = now;
  _upgrade_scan_due_now = false;
  _backoff_ms = 0;
  _connect_count++;
  _blind = false;
  // A link ends any late report of an earlier failed join (#144): a later auth failure of another profile of this
  // network is that join's own, not an echo to skip.
  _auth_fail_p = NONE;
  clearStuck();
  for (auto& p : _p) p.blind_tried = false;
  _p[_cur].auth_fails = 0;
}

void WifiCore::onDisconnected(uint32_t now, WifiDrop reason, const char* ssid, uint8_t raw) {
  // A drop for another network belongs to an attempt this one superseded: the driver can report a failed join after
  // the next profile's join has started, and charging it there cooled down a good profile with a right password
  // (#817: 2 min 20 s in backoff on a V3 with that network in view).
  if (ssid && ssid[0] && _cur != NONE && strcmp(ssid, _profiles->ssid(_cur)) != 0) return;
  // Two profiles of one network (#144): the previous one's auth failure, reported again early in this join, names this
  // network too. On a V4 it cooled down the profile with the right passphrase as well, and the board sat in backoff.
  if (_state == WifiState::Connecting && reason == WifiDrop::AuthFailed && _auth_fail_p != NONE && _auth_fail_p != _cur &&
      (uint32_t)(now - _state_since) < _t.same_net_late_ms && strcmp(_profiles->ssid(_auth_fail_p), _profiles->ssid(_cur)) == 0)
    return;
  if (_state == WifiState::Connecting) {
    // Counted by poll() once join_drop_settle_ms has passed with no link. On ESP-IDF 5 a join can be preceded by a
    // drop event from an attempt the driver started itself (reason 203, ASSOC_FAIL) while the link comes up 100 ms
    // later; counting it at once cost the profile a cooldown and the first link ~17 s (measured on v4test).
    if (!_drop_pending) _drop_at = now;
    _drop_pending = true;
    _drop_reason = reason;
    _drop_raw = raw;
  } else if (_state == WifiState::Connected) {
    uint8_t was = _cur;
    bool quick = (uint32_t)(now - _connected_at) < _t.stable_ms;
    if (!quick) _p[was].quick_drops = 0;
    else if (++_p[was].quick_drops >= _t.max_quick_drops) failProfile(now, was, WifiFail::Disconnects);
    _scan_running = _scan_upgrade = false;
    _cur = NONE;
    beginScan(now);   // what is visible has changed: look again before choosing
  }
}
