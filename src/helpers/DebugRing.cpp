#include "DebugRing.h"

#include <Arduino.h>

#if defined(ESP_PLATFORM)
  #include <esp_attr.h>
  #include <esp_system.h>
#endif

// Size over speed: a few short entries a second at most, and the nRF52 Companions have little flash left.
#pragma GCC optimize("Os")

namespace Debug {

namespace {
// Placed where a reset that is not a power-on leaves RAM alone; nothing zeroes it at boot, so capture() judges it.
#if defined(ESP_PLATFORM)
__NOINIT_ATTR Store g_store;
#elif defined(NRF52_PLATFORM)
Store g_store __attribute__((section(".noinit")));
#else
Store g_store;   // the simulator and the native tests: a process starts with zeroed memory
#endif
bool g_booted = false;
}  // namespace

}  // namespace Debug

#if defined(NRF52_PLATFORM)
extern uint32_t g_nrf52_reset_reason;   // NRF52Board.cpp: RESETREAS of this boot, 0 after a power-on reset
#endif

namespace Debug {

ClockFn& clockFn() {
  static ClockFn fn = nullptr;
  return fn;
}
void*& clockUser() {
  static void* u = nullptr;
  return u;
}

uint32_t upMs() { return millis(); }

bool resetKeepsRam() {
#if defined(ESP_PLATFORM)
  static_assert(ESP_RST_SW == 3 && ESP_RST_PANIC == 4 && ESP_RST_INT_WDT == 5 && ESP_RST_TASK_WDT == 6 && ESP_RST_WDT == 7,
                "espResetKeepsRam names the reasons by number");
  static_assert(ESP_RST_POWERON == 1 && ESP_RST_DEEPSLEEP == 8 && ESP_RST_BROWNOUT == 9, "and these keep nothing");
  return espResetKeepsRam((int)esp_reset_reason());
#elif defined(NRF52_PLATFORM)
  return nrfResetKeepsRam(::g_nrf52_reset_reason);
#else
  return true;   // nothing survives a process anyway: the store starts zeroed, so its magic does not match
#endif
}

void capture(Store& s, bool keep_before) {
  uint32_t n = 0;
  // A store with the magic and a sane count is one this firmware wrote. Its last BEFORE entries that still hold are kept,
  // oldest first; a slot that does not match its seq was overwritten or half written.
  if (keep_before && s.magic == MAGIC && s.written < 0x40000000u) {
    const uint32_t w = s.written;
    const uint32_t from = w > BEFORE ? w - BEFORE : 0;
    Entry keep[BEFORE];
    for (uint32_t q = from; q < w; q++) {
      const Entry& e = s.cur[q % CAPACITY];
      if (valid(e) && e.seq == q) keep[n++] = e;
    }
    memcpy(s.before, keep, n * sizeof(Entry));
  }
  memset(s.before + n, 0, (BEFORE - n) * sizeof(Entry));
  s.before_n = n;
  memset(s.cur, 0, sizeof(s.cur));
  s.written = 0;
  s.magic = MAGIC;
}

Store& store() {
  if (!g_booted) {
    g_booted = true;
    capture(g_store, resetKeepsRam());
  }
  return g_store;
}

void bootForTests(bool keep_before) {
  g_booted = true;
  capture(g_store, keep_before);
}

const Entry* at(uint32_t seq) {
  Store& s = store();
  if (seq >= s.written || seq < oldest()) return nullptr;
  const Entry& e = s.cur[seq % CAPACITY];
  return valid(e) && e.seq == seq ? &e : nullptr;
}

Rec::Rec(Ev e) {
  Store& s = store();
  const uint32_t seq = s.written++;
  _e = &s.cur[seq % CAPACITY];
  memset(_e, 0, sizeof(Entry));   // the slot does not hold until sealed
  _e->seq = seq;
  _e->up_ms = upMs();
  _e->ts = clockFn() ? clockFn()(clockUser()) : 0;
  _e->ev = e;
}

Rec::~Rec() {
  _e->flags |= F_SET;
  _e->check = checkOf(*_e);
}

Rec& Rec::member(const char* k, const char* value) {
  const size_t need = (_n ? 1 : 0) + strlen(k) + 3 + strlen(value);   // [,]"k":value
  if (_n + need >= FIELDS) { _e->flags |= F_CUT; return *this; }
  _n += (size_t)snprintf(_e->f + _n, FIELDS - _n, "%s\"%s\":%s", _n ? "," : "", k, value);
  return *this;
}

Rec& Rec::str(const char* k, const char* v) {
  if (!v) return null(k);
  char b[FIELDS];
  size_t n = 0;
  b[n++] = '"';
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(v); *p; p++) {
    if (n + 7 >= sizeof(b)) { _e->flags |= F_CUT; return *this; }   // the whole value or none of it
    if (*p == '"' || *p == '\\') { b[n++] = '\\'; b[n++] = (char)*p; }
    else if (*p < 0x20) n += (size_t)snprintf(b + n, sizeof(b) - n, "\\u%04x", *p);
    else b[n++] = (char)*p;
  }
  b[n++] = '"';
  b[n] = 0;
  return member(k, b);
}

Rec& Rec::list(const char* k, const List& l) {
  if (l.cut()) _e->flags |= F_CUT;
  return member(k, l.str());
}

bool List::add(const char* item) {
  const size_t len = strlen(item);
  const size_t need = (_count ? 1 : 0) + len;
  if (_n + need + 2 > _cap) { _cut = true; return false; }   // and the closing bracket and NUL
  if (_count) _o[_n++] = ',';
  memcpy(_o + _n, item, len);
  _n += len;
  _o[_n] = ']';
  _o[_n + 1] = 0;
  _count++;
  return true;
}

int format(char* out, size_t cap, const Entry& e, bool history) {
  const EvDef& d = evDef(e.ev);
  char ts[12], code[24];   // ,"skipped":2147483647 is 21 characters
  if (e.ts >= 1704067200) snprintf(ts, sizeof(ts), "%lu", (unsigned long)e.ts); else snprintf(ts, sizeof(ts), "null");
  code[0] = 0;
  if (d.has_code) {
    if (e.flags & F_CODE) snprintf(code, sizeof(code), ",\"code\":%ld", (long)e.code);
    else snprintf(code, sizeof(code), ",\"code\":null");
  } else if (e.flags & F_CODE) snprintf(code, sizeof(code), ",\"skipped\":%ld", (long)e.code);
  const int n = snprintf(out, cap, "{\"seq\":%lu,\"up_ms\":%lu,\"ts\":%s,\"sub\":\"%s\",\"ev\":\"%s\"%s%s%s%s%s}",
                         (unsigned long)e.seq, (unsigned long)e.up_ms, ts, d.sub, d.ev, code, e.f[0] ? "," : "", e.f,
                         (e.flags & F_CUT) ? ",\"cut\":true" : "", history ? ",\"history\":true" : "");
  return n > 0 && (size_t)n < cap ? n : -1;
}

}  // namespace Debug
