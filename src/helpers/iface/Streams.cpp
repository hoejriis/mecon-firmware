#include "Streams.h"
#include "../BootGuard.h"
#include "../RebootLoop.h"
#include "../HeapWatch.h"
#include "CompactReport.h"
#include "RawHeader.h"
#include "helpers/MemStats.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <Dispatcher.h>
#include <MeshCore.h>
#include "helpers/BootTimes.h"
#include "helpers/MeconVersion.h"
#include "helpers/Posture.h"
#include "helpers/SensorManager.h"
#include "Lpp.h"
#include "../cli/CliPolicy.h"
#include <math.h>

namespace Iface {

// TELEMETRY.md section 2.
const StreamDef STREAMS[STREAM_COUNT] = {
  {"health", 5, 3600, 60, Cli::C_READ, false},
  {"radio", 5, 3600, 60, Cli::C_READ, false},
  {"power", 30, 3600, 300, Cli::C_READ, false},
  {"runtime", 60, 3600, 300, Cli::C_READ, false},
  {"observations", 0, 0, 0, Cli::C_READ, false},
  {"connectivity", 10, 3600, 60, Cli::C_READ, false},
  {"environment", 30, 3600, 300, Cli::C_READ, false},
  {"inventory", 300, 3600, 3600, Cli::C_PRIVATE, false},   // entries on the Companion; counts only on the server roles
  {"logs", 0, 0, 0, Cli::C_POSTURE, false},   // the audit ring: the same class as `get audit`
  {"location", 30, 3600, 300, Cli::C_PRIVATE, false},   // private: the broker, the device's own links, a signed request
  {"rf", 0, 0, 0, Cli::C_PRIVATE, false},   // the replies to this Companion's rf.request: the managed devices' own results
  {"screen", 5, 3600, 60, Cli::C_PRIVATE, false},   // private: a frame can show message text; parts, sent by ScreenFeed
  {"debug", 0, 0, 0, Cli::C_POSTURE, true},   // the debug ring (DEBUG.md): a key to the device, on a link that may carry it
};

int streamIndex(const char* name, size_t len) {
  for (int i = 0; i < STREAM_COUNT; i++)
    if (strlen(STREAMS[i].name) == len && memcmp(STREAMS[i].name, name, len) == 0) return i;
  return -1;
}

static const int64_t LIFE_MIN_S = 10, LIFE_MAX_S = 600, LIFE_DEFAULT_S = 300;

// The stream named in the request's args; -1 with c.error set when it is missing or not produced here.
static int streamArg(OpContext& c, uint32_t supported) {
  char name[16];
  const int t = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "stream") : -1;
  if (!jsonGetString(*c.doc, t, name, sizeof(name), CS_NAME, 1)) return -1;
  const int s = streamIndex(name, strlen(name));
  if (s < 0 || !(supported & (1u << s))) { c.error = "unknown-stream"; return -1; }
  return s;
}

Status subStart(OpContext& c, SubSet* set, uint32_t supported, uint32_t now, int* started, StreamAllowFn allow,
                void* allow_user, KeyedAllowFn keyed) {
  *started = -1;
  const int s = streamArg(c, supported);
  if (s < 0) return ST_INVALID;
  const StreamDef& def = STREAMS[s];
  if (def.keyed) {   // before anything else of the request is looked at
    const char* why = keyed ? keyed(allow_user, def.cls) : "not-permitted";
    if (why) { c.error = why; return ST_REFUSED; }
  } else if (!allow || !allow(allow_user, def.cls)) {
    return ST_REFUSED;
  }
  int64_t period = def.default_s, life = LIFE_DEFAULT_S;
  const int pt = jsonFind(*c.doc, c.req->args, "period_s"), lt = jsonFind(*c.doc, c.req->args, "lifetime_s");
  if (pt >= 0 && def.events()) { c.error = "no-period"; return ST_INVALID; }   // an event stream has no period
  // Each names its field: a client tells a bound it missed from a malformed request (#408)
  if (pt >= 0 && !jsonGetInt(*c.doc, pt, def.min_s, def.max_s, &period)) { c.error = "bad-period"; return ST_INVALID; }
  if (lt >= 0 && !jsonGetInt(*c.doc, lt, LIFE_MIN_S, LIFE_MAX_S, &life)) { c.error = "bad-lifetime"; return ST_INVALID; }
  if (!set) { c.error = "no-transport"; return ST_FAILED; }
  Sub& sub = set->s[s];
  if (!sub.active && !def.events()) *started = s;   // a new subscriber gets the current state at once
  sub.active = true;
  sub.period_ms = (uint32_t)period * 1000;
  sub.until = now + (uint32_t)life * 1000;
  JsonWriter& w = *c.out;
  w.key("stream"); w.str(def.name);
  w.key("period_s"); if (def.events()) w.null(); else w.num(period);
  w.key("lifetime_s"); w.num(life);
  return ST_OK;
}

Status subStop(OpContext& c, SubSet* set, uint32_t supported) {
  const int s = streamArg(c, supported);
  if (s < 0) return ST_INVALID;
  if (set) set->s[s].active = false;
  c.out->key("stream"); c.out->str(STREAMS[s].name);
  c.out->key("active"); c.out->boolean(false);
  return ST_OK;
}

uint32_t StreamClock::due(SubSet* const* sets, int nsets, uint32_t now) {
  uint32_t mask = 0;
  for (int s = 0; s < STREAM_COUNT; s++) {
    uint32_t period = 0;
    for (int i = 0; i < nsets; i++) {
      if (!sets[i]) continue;
      Sub& sub = sets[i]->s[s];
      if (sub.active && (int32_t)(now - sub.until) >= 0) sub.active = false;
      if (sub.active && (!period || sub.period_ms < period)) period = sub.period_ms;
    }
    if (!period || (int32_t)(now - next[s]) < 0) continue;
    next[s] = now + period;
    mask |= 1u << s;
  }
  return mask;
}

int writeObservation(char* ev, size_t cap, StreamClock& clock, uint32_t epoch, bool ts_known, uint32_t ts, float snr,
                     float rssi, const uint8_t* raw, int len, const ObserveInfo& info, uint32_t dropped) {
  const uint8_t* fp = info.fp;
  if (len < 0 || len > 255) return -1;
  // Built on the heap: this runs in the radio's receive path, where the loop task's stack is short.
  const size_t data_cap = 2 * 255 + 256;
  char* data = static_cast<char*>(malloc(data_cap));
  if (!data) return -1;
  static const char H[] = "0123456789abcdef";
  int n = snprintf(data, data_cap, "{\"raw\":\"");
  for (int i = 0; i < len; i++) { data[n++] = H[raw[i] >> 4]; data[n++] = H[raw[i] & 15]; }
  const RawHeader hdr = parseRawHeader(raw, len);
  char path[8];
  char fps[96];
  fps[0] = 0;
  int k = 0;
  if (fp) {
    k = snprintf(fps, sizeof(fps), ",\"fp\":\"");
    for (int i = 0; i < 8; i++) { fps[k++] = H[fp[i] >> 4]; fps[k++] = H[fp[i] & 15]; }
    fps[k++] = '"'; fps[k] = 0;
  }
  if (info.freq_known) k += snprintf(fps + k, sizeof(fps) - k, ",\"freq_mhz\":%.3f,\"bw_khz\":%.4g", (double)info.freq_mhz, (double)info.bw_khz);
  if (k > (int)sizeof(fps) - 24) k = (int)sizeof(fps) - 24;   // the figures are bounded; this only keeps the arithmetic safe
  if (info.mod_known) snprintf(fps + k, sizeof(fps) - k, ",\"sf\":%u,\"cr\":%u", (unsigned)info.sf, (unsigned)info.cr);
  static const char* const OUTCOMES[] = {"null", "\"forwarded\"", "\"duplicate\"", "\"not-next-hop\"", "\"filtered\"", "\"no-route\"", "\"unparsable\""};
  const char* outcome = OUTCOMES[info.outcome < sizeof(OUTCOMES) / sizeof(OUTCOMES[0]) ? info.outcome : 0];
  if (hdr.path_known) snprintf(path, sizeof(path), "%u", (unsigned)hdr.path_len); else snprintf(path, sizeof(path), "null");
  n += snprintf(data + n, data_cap - n,
                "\",\"len\":%d,\"type\":%u,\"route\":\"%s\",\"path_len\":%s%s,\"outcome\":%s,\"rssi_dbm\":%d,\"snr_db\":%.2f,\"dropped\":%lu}",
                len, (unsigned)hdr.type, hdr.route, path, fps, outcome, (int)rssi, (double)snr, (unsigned long)dropped);
  int out = -1;
  if (n > 0 && (size_t)n < data_cap)
    out = writeEvent(ev, cap, STREAMS[SID_OBSERVATIONS].name, ++clock.seq[SID_OBSERVATIONS], epoch, ts_known, ts, data);
  free(data);
  return out;
}

int writeLog(char* ev, size_t cap, StreamClock& clock, uint32_t epoch, bool ts_known, uint32_t ts,
             const Posture::AuditEntry& a, uint32_t dropped) {
  char data[160];
  if (formatLogData(data, sizeof(data), a, dropped) < 0) return -1;
  return writeEvent(ev, cap, STREAMS[SID_LOGS].name, ++clock.seq[SID_LOGS], epoch, ts_known, ts, data);
}

void writeStreamCapabilities(JsonWriter& w, uint32_t supported) {
  char cap[24];
  for (int s = 0; s < STREAM_COUNT; s++) {
    if (!(supported & (1u << s))) continue;
    snprintf(cap, sizeof(cap), "stream.%s", STREAMS[s].name);
    w.str(cap);
  }
}

// ---- radio

void writeRadio(JsonWriter& w, mesh::Dispatcher& d, mesh::Radio& r, const RadioCounts& counts) {
  w.key("rx"); w.beginObject();
  w.key("flood"); w.unum(d.getNumRecvFlood());
  w.key("direct"); w.unum(d.getNumRecvDirect());
  if (counts.known) { w.key("total"); w.unum(counts.rx_total); w.key("errors"); w.unum(counts.rx_errors); }
  w.key("dup"); w.unum(d.getNumRxDup());
  w.key("dropped"); w.unum(d.getNumRxDropped());
  w.key("unparsable"); w.unum(d.getNumRxUnparsable());
  w.endObject();
  w.key("tx"); w.beginObject();
  w.key("flood"); w.unum(d.getNumSentFlood());
  w.key("direct"); w.unum(d.getNumSentDirect());
  if (counts.known) { w.key("total"); w.unum(counts.tx_total); }
  w.key("failed"); w.unum(d.getNumTxFail());
  w.endObject();
  const uint16_t err = d.getErrFlags();
  w.key("queue_full"); w.boolean((err & ERR_EVENT_FULL) != 0);
  w.key("queue_full_count"); w.unum(d.getNumQueueFull());
  w.key("cad_timeout"); w.boolean((err & ERR_EVENT_CAD_TIMEOUT) != 0);
  w.key("cad_busy_retries"); w.unum(d.getNumCadRetries());
  w.key("duty_holds"); w.unum(d.getNumDutyHolds());
  if (counts.now_known) { w.key("report_now_expired"); w.unum(counts.report_now_expired); }
  w.key("queue"); w.beginObject();
  w.key("depth"); w.num(d.getOutboundDepth());
  w.key("free"); w.num(d.getPoolFree());
  w.endObject();
  w.key("startrx_timeout"); w.boolean((err & ERR_EVENT_STARTRX_TIMEOUT) != 0);
  // A noise floor of 0 dBm is not a reading: the driver reports 0 until it has calibrated.
  const int nf = r.getNoiseFloor();
  w.key("noise_floor_dbm"); if (nf != 0) w.num(nf); else w.null();
  w.key("last"); w.beginObject();
  const bool heard = d.getNumRecvFlood() + d.getNumRecvDirect() > 0 || (counts.known && counts.rx_total > 0);
  w.key("rssi_dbm"); if (heard) w.num((int64_t)r.getLastRSSI()); else w.null();
  w.key("snr_db");
  if (heard) {
    char snr[16];
    snprintf(snr, sizeof(snr), "%.2f", (double)r.getLastSNR());
    w.raw(snr);
  } else {
    w.null();
  }
  w.endObject();
  w.key("airtime"); w.beginObject();
  w.key("tx_ms"); w.unum(d.getTotalAirTime());
  w.key("rx_ms"); w.unum(d.getReceiveAirTime());
  w.endObject();
  w.key("duty"); w.beginObject();
  w.key("limit_bp"); w.unum(d.getDutyLimitBp());
  w.key("limit_ms"); w.unum(d.getDutyLimitMs());
  w.key("used_ms"); w.unum(d.getTrailingAirtimeMs());
  w.endObject();
}

// ---- power

void writePower(JsonWriter& w, mesh::MainBoard& b) { writePowerOf(w, b); }

// ---- environment

static const size_t LPP_CAP = 160;

int writeEnvironment(JsonWriter& w, SensorManager& s, mesh::MainBoard& b) {
  CayenneLPP lpp(LPP_CAP);
  s.querySensors(TELEM_PERM_ENVIRONMENT, lpp);
  w.key("readings"); w.beginArray();
  int n = decodeLpp(lpp.getBuffer(), lpp.getSize(), w);
  w.endArray();
  if (n < 0) n = 0;   // what decoded before a malformed entry stays; the rest is not guessed at
  const float t = b.getMCUTemperature();
  if (!isnan(t)) {
    char num[16];
    snprintf(num, sizeof(num), "%.1f", (double)t);
    w.key("mcu_temp_c"); w.raw(num);
    n++;
  }
  return n;
}

int countEnvironment(SensorManager& s, mesh::MainBoard& b) {
  char scratch[512];
  JsonWriter w(scratch, sizeof(scratch));
  w.beginObject();
  return writeEnvironment(w, s, b);
}

// ---- location

bool readLocation(LocationProvider* p, LocationFix& out) {
  if (!p) return false;
  out = LocationFix();
  out.fix = p->isValid();
  const long sats = p->satellitesCount();
  out.sats = (uint8_t)(sats < 0 ? 0 : sats > 255 ? 255 : sats);
  if (out.fix) {
    out.lat_e6 = (int32_t)p->getLatitude();   // millionths of a degree, as MicroNMEA keeps them
    out.lon_e6 = (int32_t)p->getLongitude();
    out.alt_m = (int32_t)(p->getAltitude() / 1000);   // MicroNMEA: thousandths of a metre
  }
  uint32_t ms = 0;
  if (p->fixAgeMs(ms)) out.age_s = (int32_t)(ms / 1000);
  return true;
}

// ---- inventory

void writeCount(JsonWriter& w, const char* key, int count, int capacity) {
  w.key(key); w.beginObject();
  w.key("count"); w.num(count);
  w.key("capacity"); w.num(capacity);
  w.endObject();
}

// ---- runtime

static bool containsNoCase(const char* s, const char* word) {
  const size_t n = strlen(word);
  for (; *s; s++) {
    size_t i = 0;
    while (i < n && s[i] && tolower((unsigned char)s[i]) == word[i]) i++;
    if (i == n) return true;
  }
  return false;
}

int abnormalReset(mesh::MainBoard& b) {
  const char* why = b.getResetReasonString(b.getResetReason());
  if (!why || strcmp(why, "Not available") == 0) return -1;
  return containsNoCase(why, "panic") || containsNoCase(why, "watchdog") || containsNoCase(why, "brownout") ||
         containsNoCase(why, "lockup");
}

void writeRuntime(JsonWriter& w, mesh::MainBoard& b, LoopGap& gap, int heap_low, const Posture::StaleLogins* stale) {
  const char* why = b.getResetReasonString(b.getResetReason());
  const bool known = why && strcmp(why, "Not available") != 0;
  w.key("reset_reason"); if (known) w.str(why); else w.null();
  w.key("abnormal_reset");
  const int ab = abnormalReset(b);
  if (ab < 0) w.null(); else w.boolean(ab == 1);
  w.key("boot_ms"); w.beginObject();
  static const char* const STAGE[] = {"store", "mesh", "setup"};
  for (int s = 0; s < mecon::boot::N_STAGES; s++) {
    w.key(STAGE[s]);
    const mecon::boot::Stage st = (mecon::boot::Stage)s;
    if (mecon::boot::isMarked(st)) w.unum(mecon::boot::at(st)); else w.null();
  }
  w.endObject();
  w.key("loop_gap_ms"); w.beginObject();
  w.key("max"); w.unum(gap.take());
  w.endObject();
  if (heap_low >= 0) { w.key("heap_low"); w.boolean(heap_low != 0); }
#if defined(NRF52_PLATFORM)
  const bool lows_wanted = true;    // the nRF52 builds check no floor, but track the lows and the loop stack's
#else
  const bool lows_wanted = heap_low >= 0;
#endif
  if (lows_wanted) {
    // What was running at the lowest of each figure (HeapWatch.h): null until the first look.
    const HeapWatch::Low* lows[2] = {&heapWatch().largest(), &heapWatch().minFree()};
    static const char* const NAMES[2] = {"largest", "min_free"};
    w.key("heap_lows"); w.beginObject();
#if defined(NRF52_PLATFORM)
    const HeapWatch::Low* const all[3] = {lows[0], lows[1], &heapWatch().loopStack()};   // the loop stack: tracked on nRF52 only
    static const char* const KEYS[3] = {NAMES[0], NAMES[1], "loop_stack_free"};
    for (int i = 0; i < 3; i++) {
      const HeapWatch::Low* l = all[i];
      if (i == 2 && !l->seen) break;
      w.key(KEYS[i]);
#else
    for (int i = 0; i < 2; i++) {
      const HeapWatch::Low* l = lows[i];
      w.key(NAMES[i]);
#endif
      if (!l->seen) { w.null(); continue; }
      w.beginObject();
      w.key("bytes"); w.unum(l->bytes);
      w.key("by"); w.str(l->by);
      w.key("at_s"); w.unum(l->at_s);
      w.endObject();
    }
    w.endObject();
  }
  if (stale) {
    w.key("stale_logins"); w.unum(stale->count);
    w.key("stale_login_last");
    if (stale->count) {
      char hex[9];
      snprintf(hex, sizeof(hex), "%02x%02x%02x%02x", stale->last[0], stale->last[1], stale->last[2], stale->last[3]);
      w.str(hex);
    } else {
      w.null();
    }
  }
  GnssHealth g;
  if (b.getGnssHealth(g)) writeGnss(w, g);   // absent on a board without a receiver
}

__attribute__((noinline)) void writeLastHang(JsonWriter& w) {   // one copy: the boot event, status.get on two roles
#ifdef MECON_HANG_CRUMB
  writeHang(w, HangCrumb::lastHang());
#endif
#ifdef MECON_BOOT_GUARD
  // fs_recovery: a file system formatted after boots in a row ended while reading it (BootGuard.h), until a power-on reset.
  const BootGuard::Record& g = BootGuard::record();
  if (BootGuard::valid(g) && g.last_action != BootGuard::ACT_NONE) {
    w.key("fs_recovery"); w.beginObject();
    w.key("action"); w.str(BootGuard::actionName(g.last_action));
    w.key("boots"); w.unum(g.last_count);
    w.endObject();
  }
#endif
#if defined(ESP_PLATFORM)
  // reboot_loop: the firmware's own watchdog reboots in a row (RebootLoop.h), while a run lasts.
  const RebootLoop::Record& rl = RebootLoop::record();
  if (RebootLoop::valid(rl) && rl.count) {
    w.key("reboot_loop"); w.beginObject();
    w.key("count"); w.unum(rl.count);
    w.key("last"); w.str(RebootLoop::reasonName(rl.last));
    w.endObject();
  }
#endif
  (void)w;
}

void writeBoot(JsonWriter& w, mesh::MainBoard& b, const char* role, const char* hardware) {
  w.key("boot"); w.boolean(true);
  w.key("firmware"); w.str(mecon::versionFull());
  w.key("upstream"); w.str(MECON_UPSTREAM_BASE);
  w.key("hardware"); w.str(hardware);
  w.key("role"); w.str(role);
  const char* why = b.getResetReasonString(b.getResetReason());
  w.key("reset_reason");
  if (why && strcmp(why, "Not available") != 0) w.str(why); else w.null();
  writeLastHang(w);
}

void fillReportCommon(ReportData& d, mesh::MainBoard& b, uint32_t uptime_s) {
  d.uptime_s = uptime_s;
  const MemStats ms = memStats();
  if (ms.known) d.heap_free_kb = (uint16_t)(ms.free / 1024);
  const uint16_t mv = b.getBattMilliVolts();
  if (mv) d.battery_mv = mv;
}

void fillReportRadio(ReportData& d, mesh::Dispatcher& disp, mesh::Radio& r, const RadioCounts& counts) {
  if (counts.known) { d.rx_total = counts.rx_total; d.tx_total = counts.tx_total; }
  else { d.rx_total = disp.getNumRecvFlood() + disp.getNumRecvDirect(); d.tx_total = disp.getNumSentFlood() + disp.getNumSentDirect(); }
  d.err_flags = (uint8_t)disp.getErrFlags();
  const int nf = r.getNoiseFloor();
  if (nf != 0) d.noise_dbm = (int8_t)nf;
  if (d.rx_total > 0) {
    d.last_rssi = (int8_t)r.getLastRSSI();
    d.last_snr_q = (int8_t)(r.getLastSNR() * 4);
  }
}

void fillReportCounters(ReportData& d, mesh::Dispatcher& disp) {
  d.rx_dup = (uint16_t)disp.getNumRxDup(); d.rx_dropped = (uint16_t)disp.getNumRxDropped(); d.rx_unparsable = (uint16_t)disp.getNumRxUnparsable();
  d.tx_failed = (uint16_t)disp.getNumTxFail(); d.queue_full = (uint16_t)disp.getNumQueueFull();
  d.cad_retries = (uint16_t)disp.getNumCadRetries(); d.duty_holds = (uint16_t)disp.getNumDutyHolds();
  const int depth = disp.getOutboundDepth(), free = disp.getPoolFree();
  d.queue_depth = (uint8_t)(depth < 0 ? 0 : depth > 255 ? 255 : depth);
  d.queue_free = (uint8_t)(free < 0 ? 0 : free > 255 ? 255 : free);
}

static ReportConnFn s_report_conn = nullptr;
void setReportConnectivity(ReportConnFn fn) { s_report_conn = fn; }
bool fillReportConnectivity(ReportData& d) {
  if (!s_report_conn) return false;
  s_report_conn(d);
  return true;
}

void fillReportLocation(ReportData& d, const LocationFix& f) {
  d.fix = f.fix;
  d.sats = (uint8_t)f.sats;
  if (f.fix) {
    d.lat_e6 = f.lat_e6; d.lon_e6 = f.lon_e6; d.alt_m = (int16_t)f.alt_m;
    d.age_s = f.age_s > 0xFFFE ? 0xFFFE : (uint16_t)f.age_s;
  }
}

}  // namespace Iface
