#pragma once

// A breadcrumb that survives a watchdog reset: what the main loop was doing when it stopped.
//
// The nRF52's hardware watchdog is fed from the loop (NRF52Board::loop). When the loop blocks, the watchdog resets the board
// 120 s later and nothing says what the loop was waiting for. This record lives in RAM that the C runtime does not clear at
// boot (the .noinit section, boards/*.ld) and is kept up to date with plain stores as the loop runs:
//   - scope:   the innermost named piece of work (HeapScope: "request", "stream.inventory", ...), nullptr between pieces;
//   - section: the loop pass's named section (TimeScope: "mesh", "interfaces", "screen", ...);
//   - phase:   one of a handful of places where the loop can block (a USB frame write, the worker's wait, a flash write,
//              the radio's transmit or receive);
//   - pass_ms: millis() at the loop's last heartbeat (heapWatchTick, which every main loop calls once a pass);
//   - fed_ms / fed_s: the watchdog's last feed (millis() and uptime seconds).
// A write is one store: no locking, no flash, nothing that could itself block. The loop is the only writer that matters (a
// phase set on the worker task while the loop waits for it is the more exact answer, and is put back when it ends).
//
// At boot, once, capture() copies the record into a report if the reset was abnormal (the watchdog or a lockup) and the record
// is valid, then clears it; arm() starts a fresh one when the watchdog is armed. The report is in status.get (last_hang), in
// the boot event, and in `get mecon.lasthang`.
//
// Names are string literals in flash: only the pointer is kept, and capture() copies the text out, but only from a pointer
// inside the flash range it is given and only printable text, so a damaged record yields "?" and never a wild read.
//
// Pure logic: the caller passes the reset's kind, the watchdog's period and the flash range, so it runs in the native unit
// tests. On the nRF52 the record is g_hang_record (NRF52Board.cpp); elsewhere the guards compile to nothing.

#include <stdint.h>
#include <string.h>

namespace HangCrumb {

enum Phase : uint8_t {
  PH_NONE = 0,
  PH_SERIAL_TX,   // writing a frame to the USB or UART port
  PH_WORKER,      // waiting for the worker task's job
  PH_FLASH,       // a file system write (AtomicFile::save)
  PH_RADIO_TX,    // starting or finishing a transmission
  PH_RADIO_RX,    // reading a packet or starting a receive
  PH_COUNT
};

inline const char* phaseName(uint8_t p) {
  switch (p) {
    case PH_NONE: return "none";
    case PH_SERIAL_TX: return "serial_tx";
    case PH_WORKER: return "worker";
    case PH_FLASH: return "flash";
    case PH_RADIO_TX: return "radio_tx";
    case PH_RADIO_RX: return "radio_rx";
  }
  return "?";
}

static const uint32_t MAGIC = 0xC4B0A5E7u;

// The record in RAM. Plain words: it is read after a reset, so nothing here may need a constructor to have run.
struct Record {
  uint32_t magic;
  const char* scope;
  const char* section;
  uint32_t pass_ms;
  uint32_t fed_ms;
  uint32_t fed_s;
  uint8_t phase;
  uint8_t pad[3];
};

// What the previous boot's record said, copied out. All plain data, zero before the boot's capture.
struct Report {
  bool valid;
  char scope[24];        // "" when no named piece of work was running
  char section[16];      // "" when the loop was between sections
  uint8_t phase;
  uint32_t loop_age_ms;  // from the loop's last heartbeat to the reset
  uint32_t uptime_s;     // the previous boot's uptime at the reset
};

// Copy the text at p (a string literal in flash) into dst; "" for nullptr, "?" for a pointer outside [lo, hi) or text that is
// not printable ASCII or does not end within the buffer.
inline void copyName(char* dst, size_t n, const char* p, uintptr_t lo, uintptr_t hi) {
  if (!p) { dst[0] = 0; return; }
  const uintptr_t a = (uintptr_t)p;
  if (a < lo || a >= hi) { strcpy(dst, "?"); return; }
  size_t i = 0;
  for (; i + 1 < n; i++) {
    const char c = p[i];
    if (!c) break;
    if (c < 0x20 || c > 0x7e) { strcpy(dst, "?"); return; }
    dst[i] = c;
  }
  if (i + 1 >= n && p[i]) { strcpy(dst, "?"); return; }   // longer than the buffer: not one of ours
  dst[i] = 0;
}

// At boot, before anything writes the record. `abnormal`: this reset was the watchdog or a lockup. `wdt_ms`: the watchdog's
// period, which is how long after the last feed the reset came. [lo, hi): where a name pointer may point. Fills `out` when
// the record is valid and the reset abnormal; always clears the record, so a second reset (RESETREAS bits accumulate until
// written) cannot report it again. Returns whether `out` was filled.
inline bool capture(Record& r, bool abnormal, uint32_t wdt_ms, uintptr_t lo, uintptr_t hi, Report& out) {
  const bool report = abnormal && r.magic == MAGIC;
  if (report) {
    out.valid = true;
    copyName(out.scope, sizeof(out.scope), r.scope, lo, hi);
    copyName(out.section, sizeof(out.section), r.section, lo, hi);
    out.phase = r.phase < PH_COUNT ? r.phase : (uint8_t)PH_COUNT;   // phaseName() says "?" for one that is not ours
    const uint32_t reset_ms = r.fed_ms + wdt_ms;
    const int32_t age = (int32_t)(reset_ms - r.pass_ms);
    out.loop_age_ms = age < 0 ? 0 : (uint32_t)age;
    out.uptime_s = r.fed_s + wdt_ms / 1000;
  }
  memset(&r, 0, sizeof(r));
  return report;
}

// When the watchdog is armed: a fresh record is live from here.
inline void arm(Record& r) { *reinterpret_cast<volatile uint32_t*>(&r.magic) = MAGIC; }   // volatile, as every store below (put)

}  // namespace HangCrumb

// The platform part. On an nRF52 the record is in .noinit (g_hang_record, NRF52Board.cpp) and the guards store into it. Elsewhere
// the guards are empty, except in the native unit tests, which have a record of their own to look at.
#if defined(NRF52_PLATFORM) || !defined(ARDUINO)
  #define MECON_HANG_CRUMB 1
#endif

#ifdef MECON_HANG_CRUMB
  #if defined(NRF52_PLATFORM)
extern HangCrumb::Record g_hang_record;
    #define HANG_RECORD g_hang_record
  #else
inline HangCrumb::Record& hangRecordForTests() {
  static HangCrumb::Record r;
  return r;
}
    #define HANG_RECORD hangRecordForTests()
  #endif

namespace HangCrumb {

inline Record& record() { return HANG_RECORD; }

// The previous boot's report: filled by capture() at boot (zero before it, and after a normal boot).
inline Report& lastHang() {
  static Report r;
  return r;
}

// Where the loop can block: the phase is set for the guard's life and the one before it is put back (the worker may set its own
// while the loop waits on it).
// Every store into the record is volatile: a plain store just before a wait the compiler can see into (an inline spin on a
// flag) may be delayed past it, and so never made at all, since nothing in this thread reads it again. Volatile stores are
// made in order, at once. They cost what a plain store does.
template <class T> inline void put(T& field, T v) { *reinterpret_cast<volatile T*>(&field) = v; }

class InPhase {
public:
  explicit InPhase(uint8_t p) : _prev(record().phase) { put(record().phase, p); }
  ~InPhase() { put(record().phase, _prev); }
  InPhase(const InPhase&) = delete;
  InPhase& operator=(const InPhase&) = delete;
private:
  uint8_t _prev;
};

// The innermost named piece of work and the loop's current section.
inline void setScope(const char* s) { put(record().scope, s); }
// One copy, out of line: a section is entered at a dozen call sites, on builds with little flash left.
__attribute__((noinline)) inline const char* setSection(const char* s) {
  const char* prev = record().section;
  put(record().section, s);
  return prev;
}
// The loop's heartbeat: once a pass.
inline void passStart(uint32_t now_ms) { put(record().pass_ms, now_ms); }
// The watchdog was just fed.
inline void fed(uint32_t now_ms, uint32_t uptime_s) {
  put(record().fed_ms, now_ms);
  put(record().fed_s, uptime_s);
}

}  // namespace HangCrumb
#else
namespace HangCrumb {
class InPhase {
public:
  explicit InPhase(uint8_t) {}
};
}  // namespace HangCrumb
#endif
