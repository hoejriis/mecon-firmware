#pragma once
// Telemetry streams (docs/contract/TELEMETRY.md): the stream table, per-transport subscriptions, sub.start / sub.stop,
// and the writers for the families every role can produce. The role glue (MeconIface, ConsoleIface) owns its
// transports and says which streams its build can produce; this file owns their meaning, so a stream reads the same on
// every role and transport.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "IfaceDispatch.h"
#include "Observe.h"
#include "../AuditRing.h"
#include "IfaceJson.h"
#include "../GnssHealth.h"
#include "../BatteryLevel.h"
#include "../BatteryGuard.h"
#include "../BatterySleep.h"
#ifdef MECON_BATTERY_TEST_OFFSET
#include "../BatterySleepRun.h"
#endif
#include "../HangCrumb.h"

namespace mesh { class Dispatcher; class Radio; class MainBoard; }
namespace Posture { struct StaleLogins; }
class SensorManager;
class LocationProvider;

namespace Iface {

enum StreamId : uint8_t { SID_HEALTH = 0, SID_RADIO, SID_POWER, SID_RUNTIME, SID_OBSERVATIONS, SID_CONNECTIVITY, SID_ENVIRONMENT, SID_INVENTORY, SID_LOGS, SID_LOCATION, SID_RF, SID_SCREEN, SID_DEBUG, STREAM_COUNT };

struct StreamDef {
  const char* name;
  uint16_t min_s, max_s, default_s;   // period bounds and default, seconds; all 0 for an event stream (no period)
  uint8_t cls;                        // the CLI privilege class a subscriber needs (Cli::Class: 0 read ... 3 posture)
  bool keyed;                         // only for a key to the device, on a link that may carry it (DEBUG.md section 1)
  bool events() const { return default_s == 0; }
};
extern const StreamDef STREAMS[STREAM_COUNT];
int streamIndex(const char* name, size_t len);   // -1 when there is no such stream

// A periodic stream's data is built whole, then put in its envelope and signed (streamTick in both roles' interfaces).
// STREAM_DATA_BYTES holds the longest health snapshot with every member at its widest: 597 bytes on an nRF52 bench
// build with the guard's block filled in, 590 on an ESP32, leaving room for a member or a longer reason to come
// (test_health_size fails before one outgrows it). The event buffer is sized from it, so the two cannot drift apart. STREAM_NAME_MAX covers every name in STREAMS
// (sim/tests/test_stream_sizes.py).
const size_t STREAM_NAME_MAX = 16;
const size_t STREAM_DATA_BYTES = 640;
const size_t STREAM_EVENT_BYTES = EVENT_ENVELOPE_FIXED + STREAM_NAME_MAX + (STREAM_DATA_BYTES - 1) + EVENT_SIGN_ROOM;

inline uint32_t streamBit(StreamId s) { return 1u << s; }

struct Sub {
  bool active = false;
  uint32_t period_ms = 0;
  uint32_t until = 0;        // millis() at which it lapses unless renewed
};
struct SubSet {
  Sub s[STREAM_COUNT];
  void clear() { for (Sub& x : s) x = Sub(); }
};

// sub.start {"stream", "period_s", "lifetime_s"} and sub.stop {"stream"} against one transport's set. supported is the
// bit mask of streams this build produces; any other stream is unknown-stream. *started gets the stream a new
// subscription began on (so the caller can send its first event at once), or -1.
// allow(user, cls) says whether the caller may use a stream of that class; it decides with the caller's real context,
// like the CLI line the data would come from. A caller that may not gets ST_REFUSED.
typedef bool (*StreamAllowFn)(void* user, uint8_t cls);
// A keyed stream (the debug stream) is decided by keyed(user, cls) instead: null to allow, else the refusal's reason,
// which the answer carries. No keyed callback: a keyed stream is refused.
typedef const char* (*KeyedAllowFn)(void* user, uint8_t cls);
Status subStart(OpContext& c, SubSet* set, uint32_t supported, uint32_t now, int* started, StreamAllowFn allow,
                void* allow_user, KeyedAllowFn keyed = nullptr);
Status subStop(OpContext& c, SubSet* set, uint32_t supported);

// Device-wide pacing: a stream runs at the shortest period any transport asked for, and each event is built once and
// goes, with the same (epoch, seq), to every transport subscribed.
struct StreamClock {
  uint32_t seq[STREAM_COUNT] = {0};
  uint32_t next[STREAM_COUNT] = {0};
  // Lapses expired subscriptions in each set, and returns the bit mask of streams due now (advancing their clocks).
  uint32_t due(SubSet* const* sets, int nsets, uint32_t now);
  // A new subscriber's first snapshot goes at once, unless another stream's first snapshot is due within FIRST_GAP_MS:
  // then it takes the next turn. A manager that starts every stream together (the Backend does) would otherwise queue
  // every first snapshot at once; on a Heltec V3 over wss that burst set the session's heap low-water (#100). Periodic
  // snapshots keep the spacing their first one was given.
  static const uint32_t FIRST_GAP_MS = 500;
  uint32_t first_at = 0;
  bool first_any = false;
  void scheduleNow(int stream, uint32_t now) {
    if (stream < 0) return;
    uint32_t at = now;
    if (first_any && (int32_t)(first_at + FIRST_GAP_MS - now) > 0) at = first_at + FIRST_GAP_MS;
    next[stream] = at;
    first_at = at;
    first_any = true;
  }
};

// A rate limit for an event stream: at most RATE events a second (a burst of RATE), then dropped and counted; the next
// event that goes out says how many were dropped before it.
template <uint32_t RATE>
struct RateLimiter {
  uint32_t tokens = RATE;
  uint32_t last_ms = 0;
  uint32_t dropped = 0;
  bool take(uint32_t now) {
    const uint32_t refill = (now - last_ms) * RATE / 1000;
    if (refill) {
      tokens = tokens + refill > RATE ? RATE : tokens + refill;
      last_ms = now;
    }
    if (!tokens) { dropped++; return false; }
    tokens--;
    return true;
  }
};
// The observations stream: at most OBS_RATE events a second.
const uint32_t OBS_RATE = 10;
typedef RateLimiter<OBS_RATE> ObsLimiter;

// The logs stream (class posture): each entry the audit ring recorded since the last poll, at most LOGS_RATE a second.
// The main loop polls the ring's `recorded` counter (nothing is pushed from the task that records). An entry the ring
// no longer shows (evicted, or folded into a later repeat) and an entry over the rate are dropped and counted in
// `dropped` of the next event sent. A folded repeat is sent again with its new count.
const uint32_t LOGS_RATE = 5;
struct LogFeed {
  RateLimiter<LOGS_RATE> limit;
  uint32_t seen = 0;   // ring.recorded at the last poll
  // Nobody is subscribed: what is recorded now is history.
  void skip(const Posture::AuditRing& r) { seen = r.recorded; }
  // The entries to send now, oldest first, into out (room for AuditRing::CAPACITY); *dropped is the count to report
  // with the first. Entries not sent stay counted until an event goes out.
  int poll(uint32_t now, const Posture::AuditRing& r, Posture::AuditEntry* out, uint32_t* dropped) {
    const uint32_t fresh = r.recorded - seen;
    if (!fresh) return 0;
    seen = r.recorded;
    uint32_t held = 0;
    int n = 0;
    for (int i = 0; i < r.n; i++) {
      if ((int32_t)(r.serial[i] - (r.recorded - fresh)) <= 0) continue;   // recorded before the last poll
      held++;
      if (limit.take(now)) out[n++] = r.e[i];
    }
    limit.dropped += fresh - held;   // recorded since, but no longer shown
    if (!n) return 0;
    *dropped = limit.dropped;
    limit.dropped = 0;
    return n;
  }
};
// The data object of one logs event: names, never codes, and nothing but what the audit entry holds (it holds no
// secret, command argument or password). ts is null while the entry's clock was not set. Returns the length written,
// or -1 when it does not fit.
inline int formatLogData(char* out, size_t cap, const Posture::AuditEntry& a, uint32_t dropped) {
  char ts[16];
  if (a.ts >= 1704067200) snprintf(ts, sizeof(ts), "%lu", (unsigned long)a.ts);
  else snprintf(ts, sizeof(ts), "null");
  const int n = snprintf(out, cap, "{\"ts\":%s,\"event\":\"%s\",\"caller\":\"%s\",\"what\":\"%s\",\"count\":%u,\"dropped\":%lu}", ts,
                         Posture::AuditRing::eventName(a.event), Posture::AuditRing::callerName(a.caller),
                         Posture::AuditRing::whatName(a.event, a.what), (unsigned)a.count, (unsigned long)dropped);
  return n > 0 && (size_t)n < cap ? n : -1;
}
// Writes one logs event envelope (seq advanced in clock) into ev; its length, or -1.
int writeLog(char* ev, size_t cap, StreamClock& clock, uint32_t epoch, bool ts_known, uint32_t ts,
             const Posture::AuditEntry& a, uint32_t dropped);

// Writes one observations event envelope (seq advanced in clock) into ev; its length, or -1 when it does not fit.
int writeObservation(char* ev, size_t cap, StreamClock& clock, uint32_t epoch, bool ts_known, uint32_t ts, float snr,
                     float rssi, const uint8_t* raw, int len, const ObserveInfo& info, uint32_t dropped);

// The capability names of the streams in supported ("stream.health", ...), for hello.
void writeStreamCapabilities(JsonWriter& w, uint32_t supported);

// ---- family writers (TELEMETRY.md section 3); each writes members into an open object

// What the role's radio driver counts: the driver classes differ, so the role reads them and passes the numbers.
struct RadioCounts {
  bool known = false;
  uint32_t rx_total = 0, tx_total = 0, rx_errors = 0;
  bool now_known = false;            // the role sends reports: report.now requests held for airtime and dropped unsent
  uint32_t report_now_expired = 0;
};
void writeRadio(JsonWriter& w, mesh::Dispatcher& d, mesh::Radio& r, const RadioCounts& counts);

// Power facts the board can tell; a board that cannot tell leaves the field null (or absent, for detection hardware it
// does not have).
void writePower(JsonWriter& w, mesh::MainBoard& b);

// The longest pass of the main loop since the last read: ticked once per pass by the glue, read and reset by the
// runtime stream. 0 until two passes have been seen.
struct LoopGap {
  uint32_t last = 0, max = 0;
  void tick(uint32_t now) {
    if (last && now - last > max) max = now - last;
    last = now;
  }
  uint32_t take() { uint32_t m = max; max = 0; return m; }
};

// The environment stream: the attached sensors' readings (decoded from the LPP their manager produces, environment
// permission only, never location) and the MCU temperature where the board reads one. Returns how many readings it
// wrote; countEnvironment answers the same without writing, for the stream's discovery.
int writeEnvironment(JsonWriter& w, SensorManager& s, mesh::MainBoard& b);
int countEnvironment(SensorManager& s, mesh::MainBoard& b);

// One inventory count: {"count", "capacity"} under key.
void writeCount(JsonWriter& w, const char* key, int count, int capacity);

// Reset reason, boot times, and the loop's longest gap since the previous runtime event.
// heap_low: 1 or 0 where the build checks the heap floor (the Companion), -1 to leave the field out.
// stale: where the role takes remote logins (the Repeater and Room server), null to leave its fields out.
void writeRuntime(JsonWriter& w, mesh::MainBoard& b, LoopGap& gap, int heap_low = -1,
                  const Posture::StaleLogins* stale = nullptr);

// The location stream (TELEMETRY.md): a GNSS fix as integers, never floats. lat_e6/lon_e6 in millionths of a degree,
// alt_m in metres; position members are null without a fix; age_s is null when the provider cannot tell or has had no
// fix this boot. Private: class C_PRIVATE, never in logs or any other stream.
struct LocationFix {
  bool fix = false;
  int32_t lat_e6 = 0, lon_e6 = 0, alt_m = 0;
  uint8_t sats = 0;
  int32_t age_s = -1;
};
inline void writeLocation(JsonWriter& w, const LocationFix& f) {
  w.key("fix"); w.boolean(f.fix);
  w.key("lat_e6"); if (f.fix) w.num(f.lat_e6); else w.null();
  w.key("lon_e6"); if (f.fix) w.num(f.lon_e6); else w.null();
  w.key("alt_m"); if (f.fix) w.num(f.alt_m); else w.null();
  w.key("sats"); w.unum(f.sats);
  w.key("age_s"); if (f.age_s >= 0) w.unum((uint32_t)f.age_s); else w.null();
}
// The fix of a location provider (sensors.getLocationProvider()); false when there is none.
bool readLocation(LocationProvider* p, LocationFix& out);

// The compact report's fields, from the same producers as the streams above.
struct ReportData;
void fillReportCommon(ReportData& d, mesh::MainBoard& b, uint32_t uptime_s);
void fillReportRadio(ReportData& d, mesh::Dispatcher& disp, mesh::Radio& r, const RadioCounts& counts);
void fillReportCounters(ReportData& d, mesh::Dispatcher& disp);   // the radio stream's diagnostic counters, as 16 bits
// The connectivity field (#790): the role's main registers what fills it, from the links it owns. None registered: the
// field is not produced here (unsupported-field), never sent as made-up values.
typedef void (*ReportConnFn)(ReportData& d);
void setReportConnectivity(ReportConnFn fn);
bool fillReportConnectivity(ReportData& d);   // false when no main registered a source
void fillReportLocation(ReportData& d, const LocationFix& f);

// Inventory entries (TELEMETRY.md, class private): a snapshot of the Companion's contacts and channels in pages, each
// page one event under the transport limit. Never a secret: no channel key, no shared secret, no path bytes.
struct ContactEntry {
  uint8_t key[32];
  const char* name;
  uint8_t type;          // ADV_TYPE_*
  bool fav;
  uint32_t last_advert;  // their clock
  int16_t hops;          // hops of the known path (path length & 63); -1: none, flood
  bool has_pos;
  int32_t lat_e6, lon_e6;
};
// The members of a contact, shared by the inventory entry and the contact.* results: one shape, never a secret.
inline void writeContactFields(JsonWriter& w, const ContactEntry& c) {
  static const char H[] = "0123456789abcdef";
  char key[65];
  for (int i = 0; i < 32; i++) { key[2 * i] = H[c.key[i] >> 4]; key[2 * i + 1] = H[c.key[i] & 15]; }
  key[64] = 0;
  static const char* const TYPES[] = {"none", "chat", "repeater", "room", "sensor"};
  w.key("key"); w.str(key);
  w.key("name"); w.str(c.name);
  w.key("type"); w.str(c.type < 5 ? TYPES[c.type] : "other");
  w.key("fav"); w.boolean(c.fav);
  w.key("last_advert"); w.unum(c.last_advert);
  w.key("hops"); w.num(c.hops);
  if (c.has_pos) { w.key("lat_e6"); w.num(c.lat_e6); w.key("lon_e6"); w.num(c.lon_e6); }
}
inline void writeContactEntry(JsonWriter& w, const ContactEntry& c) {
  w.beginObject();
  w.key("kind"); w.str("contact");
  writeContactFields(w, c);
  w.endObject();
}
inline void writeChannelEntry(JsonWriter& w, int index, const char* name) {
  w.beginObject();
  w.key("kind"); w.str("channel");
  w.key("index"); w.num(index);
  w.key("name"); w.str(name);
  w.endObject();
}

// One page of an inventory snapshot, built in out: {"snapshot":n,"part":p,"contacts":{...},"channels":{...},
// "entries":[...],"last":bool}. add() takes one entry's complete JSON and returns false, leaving the page as it was,
// when the entry would not fit with the page's closing bytes; finish() closes it and returns its length (0 on error).
class InventoryPage {
public:
  InventoryPage(char* out, size_t cap) : _o(out), _cap(cap) {}
  bool begin(uint32_t snapshot, uint32_t part, int contacts, int contacts_cap, int channels, int channels_cap) {
    const int n = snprintf(_o, _cap, "{\"snapshot\":%lu,\"part\":%lu,\"contacts\":{\"count\":%d,\"capacity\":%d},"
                           "\"channels\":{\"count\":%d,\"capacity\":%d},\"entries\":[",
                           (unsigned long)snapshot, (unsigned long)part, contacts, contacts_cap, channels, channels_cap);
    if (n < 0 || (size_t)n >= _cap) return false;
    _n = (size_t)n; _count = 0;
    return true;
  }
  bool add(const char* entry, size_t len) {
    const size_t need = (_count ? 1 : 0) + len + TAIL;
    if (_n + need >= _cap) return false;
    if (_count) _o[_n++] = ',';
    memcpy(_o + _n, entry, len); _n += len; _count++;
    _o[_n] = 0;
    return true;
  }
  size_t finish(bool last) {
    const int n = snprintf(_o + _n, _cap - _n, "],\"last\":%s}", last ? "true" : "false");
    if (n < 0 || _n + (size_t)n >= _cap) return 0;
    _n += (size_t)n;
    return _n;
  }
  int count() const { return _count; }
private:
  static const size_t TAIL = 16;   // "],\"last\":false}" and the NUL
  char* _o;
  size_t _cap, _n = 0;
  int _count = 0;
};
// Whether the last reset was abnormal (a panic, the watchdog, a brownout or a lockup): 1 or 0, -1 when the board cannot
// tell. The runtime stream's abnormal_reset, and the job table's boot rule (OPERATIONS.md section 3.3).
int abnormalReset(mesh::MainBoard& b);

// The power stream's fields from any board type (mesh::MainBoard in the firmware, a fake one in the native test).
// The defaults answer false whether or not the board can tell, so external and charging are reported only by an
// initialised power manager or a board with its own detect pins (hasPowerDetect); otherwise they are null.
template <class Board> void writePowerOf(JsonWriter& w, Board& b) {
  const uint16_t mv = b.getBattMilliVolts();
  w.key("battery_mv"); if (mv) w.unum(mv); else w.null();
  const bool can_tell = b.isPwrMgtInitialised() || b.hasPowerDetect();
  w.key("external"); if (can_tell) w.boolean(b.isExternalPowered()); else w.null();
  w.key("charging"); if (can_tell) w.boolean(b.isChargerActive()); else w.null();
  if (b.hasUsbPowerDetect()) { w.key("usb_power"); w.boolean(b.isUsbPowered()); }
  if (b.hasSolarChargerDetect()) { w.key("solar"); w.boolean(b.isSolarChargerActive()); }
  const uint16_t boot_mv = b.getBootVoltage();
  if (boot_mv) { w.key("boot_mv"); w.unum(boot_mv); }
}

// The protective sleep's members of the health stream's battery_guard object (TELEMETRY.md). Each count is null while
// the guard keeps no block (off, or before its first loop pass), so a null is never a zero.
inline void writeSleepState(JsonWriter& w, const BatteryLevel& bl) {
  const BatterySleep::Controller& c = BatterySleep::controller();
  const BatterySleep::State* s = c.state();
  char eff[40];
  c.effective(eff, sizeof(eff));
  w.key("effective"); w.str(eff);
  const char* e = s ? BatterySleep::entryName(s->entry) : nullptr;
  const char* v = s ? BatterySleep::recoveryName(s->recovery) : nullptr;
  w.key("last_entry"); if (e) w.str(e); else w.null();
  w.key("last_recovery"); if (v) w.str(v); else w.null();
  w.key("failed_recoveries"); if (s) w.unum(s->failed); else w.null();
  w.key("sleeps"); if (s) w.unum(s->sleeps); else w.null();
  w.key("interval_s"); if (s) w.unum(s->interval_s); else w.null();
  w.key("recover_mv"); if (s) w.unum(BatterySleep::recoverMv(*s)); else w.null();
#ifdef MECON_BATTERY_TEST_OFFSET
  w.key("test_offset_mv"); w.unum((uint32_t)BatterySleep::testOffset());   // a bench build only
#endif
  (void)bl;
}

// The health snapshot's first members, as both roles write them (status.get and the health stream): uptime, the heap
// and the battery. `stream`: the health stream, which adds the battery level and the guard (writeBatteryLevelOf).
struct HealthHead {
  uint32_t uptime_s = 0;
  bool heap_known = false;   // false on a platform without a heap API: heap is null
  uint32_t free = 0, largest = 0, min_free = 0, loop_stack_free = 0, worker_stack_free = 0, psram = 0;
  uint16_t battery_mv = 0;
};
template <class Board> void writeBatteryLevelOf(JsonWriter& w, Board* b, bool guard_role = true);
template <class Board> void writeHealthHead(JsonWriter& w, const HealthHead& h, Board* b, bool stream, bool guard_role = true) {
  w.key("uptime_s"); w.unum(h.uptime_s);
  w.key("heap");
  if (!h.heap_known) w.null();
  else {
    w.beginObject();
    w.key("free"); w.unum(h.free);
    w.key("largest"); w.unum(h.largest);
    w.key("min_free"); if (h.min_free) w.unum(h.min_free); else w.null();
    w.key("loop_stack_free"); if (h.loop_stack_free) w.unum(h.loop_stack_free); else w.null();
    if (h.worker_stack_free) { w.key("worker_stack_free"); w.unum(h.worker_stack_free); }   // nRF52 (#158)
    if (h.psram) { w.key("psram_free"); w.unum(h.psram); }
    w.endObject();
  }
  w.key("battery_mv"); if (h.battery_mv) w.unum(h.battery_mv); else w.null();
  if (stream) writeBatteryLevelOf(w, b, guard_role);
}
// A Companion's contact store in its health snapshot.
inline void writeContactCounts(JsonWriter& w, uint32_t count, uint32_t capacity) {
  w.key("contacts"); w.beginObject();
  w.key("count"); w.unum(count);
  w.key("capacity"); w.unum(capacity);
  w.endObject();
}

// The health stream's battery level (TELEMETRY.md), from the tracker the role's loop feeds, and where the board can tell,
// what it runs from. `power_source` is `external` or `battery` only on a board that senses USB power (hasUsbPowerDetect);
// every other board says `unknown`, and a voltage is never taken for a source. `b` may be null (no board: unknown).
// `guard_role`: false on the roles that have no battery guard (the Room server, the Sensor): `supported` is then false.
template <class Board> void writeBatteryLevelOf(JsonWriter& w, Board* b, bool guard_role) {
  const BatteryLevel& bl = batteryLevel();
  w.key("battery_level"); w.str(BatteryLevel::name(bl.level()));
  w.key("battery_level_method"); w.str(BatteryLevel::method());
  w.key("battery_level_changes"); w.unum(bl.changes());
  w.key("power_source");
  w.str(b && b->hasUsbPowerDetect() ? (b->isUsbPowered() ? "external" : "battery") : "unknown");
  // The guard's own state. A board and role without the protective sleep reports and answers a dry run only:
  // `effective` is `report-only`. With it (BatterySleep.h), what the guard does now and the block it keeps.
  w.key("battery_guard"); w.beginObject();
  w.key("enabled"); w.boolean(bl.settings().enabled != 0);
  w.key("supported"); w.boolean(guard_role && BatteryGuard::supported());
#ifdef BATTERY_SLEEP_BOARD
  if (guard_role) {
    writeSleepState(w, bl);
    w.endObject();
    return;
  }
#endif
  w.key("effective"); w.str("report-only");
  w.endObject();
}

// Feed the tracker from the board when a reading is due. Called every loop pass.
template <class Board> void tickBatteryLevel(uint32_t now, Board* b) {
  BatteryLevel& bl = batteryLevel();
#ifdef MECON_BATTERY_TEST_OFFSET
  if (b && bl.due(now)) bl.sample(now, BatterySleep::offsetReading(b->getBattMilliVolts()));   // the bench offset
#else
  if (b && bl.due(now)) bl.sample(now, b->getBattMilliVolts());
#endif
}

// The runtime stream's `gnss` object. Called only for a board that has a receiver, so it is absent
// otherwise. `fix` is null while the receiver is off; `fix_age_s` is null before the first fix of the boot.
inline void writeGnss(JsonWriter& w, const GnssHealth& g) {
  w.key("gnss"); w.beginObject();
  w.key("powered"); w.boolean(g.powered);
  w.key("fix"); if (g.fix < 0) w.null(); else w.boolean(g.fix != 0);
  w.key("sats"); w.unum(g.sats);
  w.key("fix_age_s"); if (g.fix_age_s < 0) w.null(); else w.unum((uint32_t)g.fix_age_s);
  w.endObject();
}

// The boot event of a runtime subscription: sent once per epoch, right after the first snapshot, so a consumer learns
// what is running without a hello. The members are the ones hello carries, plus the reset reason.
void writeBoot(JsonWriter& w, mesh::MainBoard& b, const char* role, const char* hardware);

// last_hang: what the loop was doing when the previous boot ended in a watchdog reset (helpers/HangCrumb.h): {"scope",
// "section", "phase", "loop_age_ms", "uptime_s"}, scope and section null when none was running. Written only when the record
// is valid, so a normal boot, and any platform that does not keep one, has no such member. In status.get (not over LoRa,
// where the answer is near the size of one signed reply) and in the boot event.
void writeLastHang(JsonWriter& w);
// The member's body, for the record `h` (nothing when it holds none).
inline void writeHang(JsonWriter& w, const HangCrumb::Report& h) {
  if (!h.valid) return;
  w.key("last_hang"); w.beginObject();
  w.key("scope"); if (h.scope[0]) w.str(h.scope); else w.null();
  w.key("section"); if (h.section[0]) w.str(h.section); else w.null();
  w.key("phase"); w.str(HangCrumb::phaseName(h.phase));
  w.key("loop_age_ms"); w.unum(h.loop_age_ms);
  w.key("uptime_s"); w.unum(h.uptime_s);
  w.endObject();
}

}  // namespace Iface
