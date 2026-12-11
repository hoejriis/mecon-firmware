#pragma once

// A guard against a reboot loop driven by the firmware's own watchdogs (#805).
//
// The Wi-Fi reboot net (WifiCore, reboot_after_ms) reboots a board whose joins keep timing out with the network in view, after
// the stack restarts did not help (#787). Where the network is broken for good (a wrong setting on the access point, a
// network that answers the scan but never the join), every boot ends the same way, and without a guard the board would
// reboot every ten minutes for as long as the fault lasts.
//
// The guard counts the watchdog reboots in a row. The first FREE of them come after the watchdog's own wait; each one after
// that waits twice as long as the one before, up to WAIT_MAX_MS. A healthy period (the watched link held for HEALTHY_MS)
// ends the run and the count starts again. So a board in a loop reboots at most three times in its first half hour or so,
// then less and less often, down to once every six hours, and the Backend sees the count in the boot event and status.
//
// The record lives in RAM that a reset does not clear (RTC memory on the ESP32), never in flash: a loop must not wear the
// flash. A power-on reset starts the count at zero, as the battery guard's and the boot guard's do.
//
// Pure logic: the caller says whether the reset was a power-on reset, so it runs in the native unit tests.

#include <stdint.h>

namespace RebootLoop {

static const uint32_t MAGIC = 0x4EB0071Cu;
static const uint8_t FREE = 3;                              // watchdog reboots in a row that wait only the watchdog's own time
static const uint32_t WAIT_MAX_MS = 6UL * 3600UL * 1000UL;  // the longest a watchdog waits before rebooting: 6 hours
static const uint32_t HEALTHY_MS = 30UL * 60UL * 1000UL;    // a link held this long ends the run

enum Reason : uint8_t { R_NONE = 0, R_WIFI = 1 };

// The record in RAM. Plain bytes: it is read after a reset, before any constructor could have run.
struct Record {
  uint32_t magic;
  uint8_t count;   // watchdog reboots in a row, since the last healthy period or power-on (saturates at 255)
  uint8_t last;    // the reason of the last one (Reason)
  uint8_t pad[2];
  uint32_t check;  // ~magic ^ the bytes above: a record half-written or left by another image reads as invalid
};

inline uint32_t checkOf(const Record& r) {
  return ~r.magic ^ ((uint32_t)r.count | ((uint32_t)r.last << 8) | ((uint32_t)r.pad[0] << 16) | ((uint32_t)r.pad[1] << 24));
}

inline bool valid(const Record& r) { return r.magic == MAGIC && r.check == checkOf(r); }

inline void seal(Record& r) {
  r.magic = MAGIC;
  r.check = checkOf(r);
}

inline void clear(Record& r) {
  r.count = 0;
  r.last = R_NONE;
  r.pad[0] = r.pad[1] = 0;
  seal(r);
}

// Once at boot, before a watchdog asks for its wait.
inline void onBoot(Record& r, bool power_on) {
  if (power_on || !valid(r)) clear(r);
}

// How long a watchdog whose own wait is `base_ms` waits before it reboots, given the reboots in a row so far.
inline uint32_t waitMs(const Record& r, uint32_t base_ms) {
  if (!valid(r) || r.count < FREE || base_ms >= WAIT_MAX_MS) return base_ms;
  uint32_t ms = base_ms;
  for (uint8_t k = FREE; k <= r.count && ms < WAIT_MAX_MS; k++) ms = ms > WAIT_MAX_MS / 2 ? WAIT_MAX_MS : ms * 2;
  return ms;
}

// A watchdog is about to reboot the board.
inline void noteReboot(Record& r, Reason why) {
  if (!valid(r)) clear(r);
  if (r.count < 255) r.count++;
  r.last = why;
  seal(r);
}

// The watched link has been healthy for HEALTHY_MS: the run is over.
inline void noteHealthy(Record& r) {
  if (valid(r) && r.count == 0) return;
  r.count = 0;
  if (!valid(r)) r.last = R_NONE;
  seal(r);
}

inline const char* reasonName(uint8_t why) {
  switch (why) {
    case R_NONE: return "none";
    case R_WIFI: return "wifi";
  }
  return "?";
}

}  // namespace RebootLoop

// The platform part. On an ESP32 the record is in RTC memory (RebootLoopEsp32.cpp), and a power-on reset is ESP_RST_POWERON.
// Elsewhere the record is plain RAM, so every boot starts at zero: the guard never lengthens a wait there.
namespace RebootLoop {
Record& record();   // checked against the reset reason on first use
}  // namespace RebootLoop
