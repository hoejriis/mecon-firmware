#pragma once

// A guard against a boot loop caused by a damaged file system.
//
// The nRF52 builds keep LittleFS (v1.7) with its runtime assertions on: damaged metadata makes a read, a remove or a
// directory walk assert, and an assert ends in a reset. Nothing the firmware can catch. A board whose file system is damaged
// then resets at every boot, at the same read, and no remote path reaches it: a reflash or an update keeps the file systems,
// and the boot never gets far enough to take a factory reset.
//
// The guard counts the boots that ended while they were reading the file systems. The phase starts just before the first
// mount and ends once the role's begin() has loaded what it keeps (fsDone). A record in RAM that the C runtime does not clear
// (the .noinit section, as HangCrumb's) says whether the previous boot was still inside that phase when it ended. Any boot that
// leaves the phase clears the count, so planned reboots, updates, watchdog resets in the loop and power cuts never add to it.
// A power-on reset starts the count at zero (the RAM is not kept then).
//
// After EXTRA_AFTER such boots in a row, the second file system (ExtraFS: contacts, channels, advert blobs) is formatted
// where the board has one; after ALL_AFTER, the main one too (identity, settings, the Deployment record). The action taken is
// kept in the record for the status report until a power-on reset.
//
// Pure logic: the caller says whether the reset was a power-on reset and what the board has, so it runs in the native unit
// tests. On the nRF52 the record is g_boot_guard (NRF52Board.cpp).

#include <stdint.h>

namespace BootGuard {

static const uint32_t MAGIC = 0xB0071A9Du;
static const uint8_t EXTRA_AFTER = 3;   // boots in a row that died reading the file systems before ExtraFS is formatted
static const uint8_t ALL_AFTER = 5;     // ... before the main file system is formatted too

enum Action : uint8_t { ACT_NONE = 0, ACT_FORMAT_EXTRA = 1, ACT_FORMAT_ALL = 2 };

enum Policy : uint8_t {
  POLICY_REPORT_ONLY = 0,   // count and report, never format
  POLICY_EXTRA_ONLY = 1,    // format ExtraFS at most
  POLICY_ALL = 2            // ExtraFS, then the main file system
};

// The record in RAM. Plain bytes: it is read after a reset, before any constructor could have run.
struct Record {
  uint32_t magic;
  uint8_t in_fs;         // 1 from the start of the phase until fsDone()
  uint8_t count;         // boots in a row that ended inside the phase
  uint8_t last_action;   // the last action taken (Action), kept for the report until a power-on reset
  uint8_t last_count;    // the count at which it was taken
  uint32_t check;        // ~magic ^ the four bytes above: a record half-written or left by another image reads as invalid
};

inline uint32_t checkOf(const Record& r) {
  return ~r.magic ^ ((uint32_t)r.in_fs | ((uint32_t)r.count << 8) | ((uint32_t)r.last_action << 16) |
                     ((uint32_t)r.last_count << 24));
}

inline bool valid(const Record& r) { return r.magic == MAGIC && r.check == checkOf(r); }

inline void seal(Record& r) {
  r.magic = MAGIC;
  r.check = checkOf(r);
}

// At boot, before the first mount. Returns what to do to the file systems before anything reads them, and marks this boot as
// inside the phase. `has_extra`: the board has a second file system. The count saturates at 255.
inline Action onBoot(Record& r, bool power_on, bool has_extra, Policy policy) {
  if (power_on || !valid(r)) {
    r.in_fs = 0;
    r.count = 0;
    r.last_action = ACT_NONE;
    r.last_count = 0;
  }
  if (r.in_fs && r.count < 255) r.count++;   // a boot that left the phase cleared the count in fsDone()
  Action a = ACT_NONE;
  if (policy == POLICY_ALL && r.count >= ALL_AFTER && (r.count - ALL_AFTER) % ALL_AFTER == 0) {
    a = ACT_FORMAT_ALL;   // at 5, 10, 15...: formatting at every boot would wear the flash for nothing
  } else if (policy != POLICY_REPORT_ONLY && has_extra && r.count == EXTRA_AFTER) {
    a = ACT_FORMAT_EXTRA;
  }
  if (a != ACT_NONE) {
    r.last_action = a;
    r.last_count = r.count;
  }
  r.in_fs = 1;
  seal(r);
  return a;
}

// Once the role has loaded what it keeps from the file systems: the boot got through, the count starts again.
inline void fsDone(Record& r) {
  r.in_fs = 0;
  r.count = 0;
  seal(r);
}

inline const char* actionName(uint8_t a) {
  switch (a) {
    case ACT_NONE: return "none";
    case ACT_FORMAT_EXTRA: return "format-extra";
    case ACT_FORMAT_ALL: return "format-all";
  }
  return "?";
}

}  // namespace BootGuard

// The platform part. On an nRF52 the record is in .noinit (g_boot_guard, NRF52Board.cpp) and a power-on reset is a RESETREAS of
// zero (g_nrf52_reset_reason, read before anything else at boot). Elsewhere nothing is counted.
#if defined(NRF52_PLATFORM)
  #define MECON_BOOT_GUARD 1
  #ifndef MECON_BOOT_GUARD_POLICY
    #define MECON_BOOT_GUARD_POLICY BootGuard::POLICY_ALL
  #endif
extern BootGuard::Record g_boot_guard;
extern uint32_t g_nrf52_reset_reason;
namespace BootGuard {
// Before the first mount: what to format right after mounting, before anything is read.
inline Action begin(bool has_extra) {
  return onBoot(g_boot_guard, g_nrf52_reset_reason == 0, has_extra, (Policy)(MECON_BOOT_GUARD_POLICY));
}
// Once the role's begin() has loaded what it keeps.
inline void done() { fsDone(g_boot_guard); }
inline const Record& record() { return g_boot_guard; }
}  // namespace BootGuard
#endif
