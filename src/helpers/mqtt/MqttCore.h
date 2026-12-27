#pragma once
// Decision logic of the MQTT controller: which broker profile to use, when to fail over, when to go back to a better
// one, when to browse mDNS. Platform-free (no Arduino, no ESP32 headers): the controller feeds it observations and
// time, it answers with one action at a time. Unit-tested natively (test/test_mqtt_core).
//
// Rules:
//  * One session at a time. Among the usable profiles that are available, the Deployment's broker roles come first
//    (local, then primary, then secondary, then a profile with no role), then the highest priority, then the lower
//    profile number. A role is signed by the Deployment, so no local priority edit lifts a profile above it. A static profile is available unless it is cooling down; a discovery
//    profile is available while a responder carrying its site ID is visible and not cooling down.
//  * Failover: a failed connect (DNS, TCP, TLS, pinned certificate, credentials, timeout), a session that drops, or a
//    posture that forbids the profile ends the session and the next available profile is tried. A responder that
//    vanishes from a browse does not: mDNS is lossy, so only a real drop ends a session; the vanished responder is no
//    longer a candidate for a new connect. A failed profile cools down (escalating, so a wrong password or a rogue broker is not
//    retried every minute).
//  * Return: a better profile replaces the current session only when the session is at least the hold-down old and
//    the better profile is not cooling down; a discovery responder must also have been seen in every browse for the
//    whole hold-down. At most one interruption per hold-down time.
//  * Discovery: a responder is browsed only while the device is not on the best available profile. A responder that
//    advertises plain MQTT is never a candidate for a discovery profile, nor is one whose address is not IPv4 private
//    (10/8, 172.16/12, 192.168/16). A candidate that fails its certificate check cools down on its own, so a rogue
//    broker does not shut out the real one that carries the same site ID, and a refused candidate that leaves the
//    browse is remembered (bounded) so its cool-down still holds, and escalates, when it answers again.
#include <stdint.h>
#include "MqttProfiles.h"

enum class MqttState : uint8_t { Off, NoLink, Idle, Connecting, Connected, Backoff };
enum class MqttFail : uint8_t { None, Dns, Tcp, Tls, Pin, Auth, Timeout, Dropped, Lost, Posture, Plain, Ws, Address, Silent };

struct MqttTiming {
  uint32_t rescan_ms = 60000;            // between browses while on a lower-priority profile (or with nothing up)
  uint32_t browse_timeout_ms = 10000;    // a browse that never reports back is abandoned
  uint32_t hold_down_ms = 60000;         // a better profile must be available this long, and the session this old
  uint32_t stable_ms = 30000;            // a session that lasted this long was a good one
  uint32_t drop_retry_ms = 5000;         // a good session dropped: the profile is retried after this
  uint32_t fail_cooldown_ms = 15000;     // a failed connect (or a session that died young): skipped this long, doubling ...
  uint32_t fail_cooldown_max_ms = 300000;  // ... up to this
  uint32_t auth_cooldown_ms = 120000;    // refused credentials: doubling per consecutive failure ...
  uint32_t auth_cooldown_max_ms = 3600000;
  uint32_t pin_cooldown_ms = 300000;     // a certificate that does not match the anchor: doubling ...
  uint32_t pin_cooldown_max_ms = 3600000;
  // A refused discovery candidate that leaves the browse is remembered until its cool-down has ended and this long
  // after, so one that answers only now and then still escalates (at most MAX_CANDS candidates in all).
  uint32_t cand_memory_ms = 3600000;
  // Silent-upstream watchdog (#804): the device publishes a nonce on its own probe topic every `probe_period_ms`
  // and expects it back. Armed for a session only once one probe has come back, so a broker that does not grant the
  // topic never trips it; once armed, `probe_misses` consecutive unanswered probes end the session as `silent`.
  // A period or a miss count of 0 turns the probe off.
  // Arming is remembered per profile (until it is edited or the device reboots): once a profile's broker has echoed a
  // probe, every later session on it starts armed. A profile left because its probe went silent is not chosen again
  // for `silent_cooldown_ms`, doubling with each further silent exit up to `silent_cooldown_max_ms`; a good session
  // (one with at least one echo) resets it. This gate is in addition to the ordinary failure cool-down.
  uint32_t probe_period_ms = 300000;
  // Backend beacon (Issue #27): the probe's echo comes from the broker the device talks to, so it cannot see a local
  // broker whose own link to the Backend is dead. A beacon the Backend publishes on `mecon/<id>/beacon`, stating its
  // period, can. Armed for a session only once a beacon has come in, so a Backend or broker without beacons never trips
  // it; once armed, `beacon_periods` stated periods with no beacon end the session as `silent`, like the probe.
  // The stated period is held to [beacon_min_period_ms, beacon_max_period_ms]. 0 periods turns it off.
  uint8_t beacon_periods = 5;
  uint32_t beacon_min_period_ms = 10000;
  uint32_t beacon_max_period_ms = 3600000;
  uint8_t probe_misses = 3;
  uint32_t silent_cooldown_ms = 300000;
  uint32_t silent_cooldown_max_ms = 3600000;
};

struct MqttAction {
  enum Kind : uint8_t { None, Browse, Connect, Disconnect, Probe } kind = None;   // Probe: publish a new probe nonce
  uint8_t profile = 0;   // for Connect
  uint8_t cand = 0xFF;   // for Connect to a discovery profile: the candidate (address and port via candidate())
};

struct MqttCandidate {
  uint32_t addr;   // IPv4, host order
  uint16_t port;
};

class MqttCore {
public:
  static constexpr uint8_t NONE = 0xFF;
  static constexpr uint8_t MAX_CANDS = 6;

  MqttCore() { for (uint8_t i = 0; i < MqttProfiles::COUNT; i++) _tier[i] = TIER_NONE; }
  void configure(const MqttProfiles* profiles, const MqttTiming& timing = MqttTiming());

  // ---- lifecycle
  void begin(uint32_t now);                 // start (the link state is set separately)
  void stop();                              // Off; the caller drops the session
  void setPosture(uint8_t posture) { _posture = posture; }
  // Each profile's broker tier from the Deployment record's broker_roles: 0 local, 1 primary, 2 secondary, TIER_NONE
  // without a role. A profile past `n` gets TIER_NONE. Used from the next selection on (a better tier is a better profile,
  // so the usual return-to-better rule moves a running session there once the hold-down allows).
  static constexpr uint8_t TIER_NONE = 3;
  void setTiers(const uint8_t* tiers, uint8_t n);
  // A discovered broker must be on the LAN: an IPv4 private address (10/8, 172.16/12, 192.168/16). Link-local
  // (169.254/16) and carrier-grade NAT (100.64/10) are not a LAN; anything else is refused too. A responder with
  // another address is ignored and recorded as the profile's last failure, `address`.
  static bool privateAddress(uint32_t addr);
  // The simulator only: its brokers listen on loopback addresses (127/8), which are then taken as the LAN too. Kept
  // across configure(). No real platform sets it.
  void setLoopbackLan(bool on) { _loopback_lan = on; }
  uint8_t tier(uint8_t i) const { return i < MqttProfiles::COUNT ? _tier[i] : TIER_NONE; }
  void setLink(uint32_t now, bool up);      // the Wi-Fi link
  // A profile was edited. `credentials`: anything but the priority. Re-evaluates without a reboot.
  void profileChanged(uint32_t now, uint8_t index, bool credentials);

  // ---- the next thing the platform layer must do (call every loop; None when nothing)
  MqttAction poll(uint32_t now);

  // ---- observations from the platform layer
  // One mDNS responder of a browse: its IPv4 address, port, whether it is the secure service type, and the TXT site ID.
  void browseObserve(uint32_t addr, uint16_t port, bool secure, const char* site);
  void browseDone(uint32_t now);
  void onConnected(uint32_t now, bool verified);   // after a Connect action
  void onConnectFailed(uint32_t now, MqttFail why);
  // The attempt in flight was abandoned by the platform layer (the posture now forbids the profile): back to Idle with
  // no penalty for the profile, so the next poll picks again. Only meaningful while Connecting.
  void onConnectCancelled();
  void onSessionLost(uint32_t now, MqttFail why);
  // The nonce of the latest Probe came back on the probe topic (the platform layer compares it). Arms the watchdog.
  void onProbeEcho();
  // A beacon came in on the beacon topic, stating its period in seconds (the platform layer parses it). Arms the
  // beacon watch for this session and restarts its count.
  void onBeacon(uint32_t now, uint32_t period_s);
  // A beacon payload: a JSON object of at most 128 bytes with `"period_s"`, a whole number from 1 to 86400. Other
  // members are ignored. False for anything else, which then neither arms nor feeds the watch.
  static bool beaconPeriod(const uint8_t* payload, unsigned len, uint32_t* period_s);
  bool beaconArmed() const { return _state == MqttState::Connected && _beacon_armed; }
  // ms the armed watch allows before the session counts as silent (0 when not armed)
  uint32_t beaconWindowMs() const { return beaconArmed() ? _t.beacon_periods * _beacon_period_ms : 0; }
  // While true (an update download holds the link, #796) no probe is sent and none is counted missing; the next one
  // is due a full period after the hold ends.
  void setProbeHold(bool hold) { _probe_hold = hold; }
  bool probeArmed() const { return _state == MqttState::Connected && _probe_armed; }
  uint8_t probeMissed() const { return _state == MqttState::Connected ? _probe_missed : 0; }

  // ---- status
  MqttState state() const { return _state; }
  uint8_t current() const { return _state == MqttState::Connecting || _state == MqttState::Connected ? _cur : NONE; }
  bool browsing() const { return _browsing; }
  bool verified() const { return _verified; }
  MqttFail lastFail(uint8_t i) const;
  uint32_t connectedMs(uint32_t now) const { return _state == MqttState::Connected ? now - _connected_at : 0; }
  uint32_t connectCount() const { return _connect_count; }
  bool candidate(uint8_t cand, MqttCandidate& out) const;
  // What the last completed browse returned (for `get mqtt.status`): responders the platform reported, how many became
  // candidates (or were already), and how many were dropped by reason. One responder counts once.
  struct BrowseCounts { bool valid; uint32_t done_at; uint16_t found, cand, full, site, addr, plain; };
  const BrowseCounts& lastBrowse() const { return _last_browse; }
  static const char* stateName(MqttState s);
  static const char* failName(MqttFail f);

private:
  struct Per {
    MqttFail fail;
    bool cooling;
    uint32_t cool_until;
    uint8_t fails;       // consecutive, reset by a good session or an edit
    bool skip_hold;      // edited by the owner: the next selection ignores the hold-down
    bool echoed;         // this profile's broker has echoed a probe: its sessions start armed (RAM only, #820)
    uint8_t silent_fails;   // consecutive silent exits, reset by a session with an echo or an edit
    bool silent_cooling;
    uint32_t silent_until;
  };
  struct Cand {
    bool used;
    uint8_t prof;
    uint32_t addr;
    uint16_t port;
    bool vis;            // seen in the last browse (and so a candidate for a new connect)
    bool seen_now;       // seen in the browse in progress
    uint32_t vis_since;  // when the current run of consecutive sightings began
    bool cooling;
    uint32_t cool_until;
    uint8_t fails;
  };
  static constexpr uint8_t STATIC_OK = 0xFE;

  const MqttProfiles* _profiles = nullptr;
  MqttTiming _t;
  MqttState _state = MqttState::Off;
  uint8_t _posture = 0;
  bool _link = false;
  Per _p[MqttProfiles::COUNT];
  Cand _c[MAX_CANDS];
  uint8_t _cur = NONE;
  uint8_t _cur_cand = NONE;
  uint8_t _force = NONE;        // a switch-up chose this profile; the next Connect goes there
  uint8_t _force_cand = NONE;
  uint32_t _connected_at = 0;
  uint32_t _connect_count = 0;
  bool _verified = false;
  bool _pending_disconnect = false;
  bool _probe_armed = false;      // this session has echoed a probe
  bool _probe_out = false;        // the latest probe has not come back yet
  bool _probe_hold = false;
  bool _beacon_armed = false;     // this session has received a beacon (Issue #27)
  uint32_t _beacon_last = 0;      // when the latest one came, or the count restarted
  uint32_t _beacon_period_ms = 0; // the period it stated, held to the bounds
  uint8_t _probe_missed = 0;      // consecutive probes not answered while armed
  uint32_t _next_probe = 0;
  uint8_t _tier[MqttProfiles::COUNT];   // TIER_NONE until setTiers(); kept across configure(), which may come later
  bool _loopback_lan = false;           // kept across configure(), like the tiers
  bool _browsing = false;
  BrowseCounts _cur_browse = {};    // counts of the browse in progress
  BrowseCounts _last_browse = {};   // counts of the last completed browse
  uint32_t _browse_started = 0;
  uint32_t _next_browse = 0;

  static bool reached(uint32_t now, uint32_t deadline) { return (int32_t)(now - deadline) >= 0; }
  bool usable(uint8_t i) const;
  bool better(uint8_t a, uint8_t b) const;
  bool profileCooling(uint8_t i, uint32_t now);
  bool silentCooling(uint8_t i, uint32_t now);
  bool candCooling(Cand& c, uint32_t now);
  bool lanAddress(uint32_t addr) const;
  uint8_t availability(uint8_t i, uint32_t now, bool upgrade);   // NONE, STATIC_OK or a candidate index
  uint8_t pick(uint32_t now, bool upgrade, uint8_t* cand_out);
  bool browseWanted(uint32_t now);
  void startBrowse(uint32_t now);
  void failCurrent(uint32_t now, MqttFail why, bool session);
  uint32_t escalate(uint32_t base, uint32_t max, uint8_t fails) const;
  void dropCands(uint8_t prof);
  int findCand(uint8_t prof, uint32_t addr, uint16_t port) const;
  int freeCandSlot() const;
};
