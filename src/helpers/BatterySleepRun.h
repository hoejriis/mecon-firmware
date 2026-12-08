#pragma once
// The protective sleep on a board: the boot guard, the loop's part and the bench offset (BatterySleep.h has the policy).
// Built where BATTERY_SLEEP_BOARD and the device interface are: the Heltec V3 and V4, the Wio Tracker L1 and the T1000-E
// Companion and Repeater, and the simulated board. The platform part is src/helpers/BatterySleepEsp32.cpp,
// src/helpers/BatterySleepNrf52.cpp and variants/sim/sim_battery.cpp.
#include <Arduino.h>
#include <MeshCore.h>
#include "BatterySleep.h"
#include "AuditLog.h"

#if defined(BATTERY_SLEEP_BOARD) && defined(ENABLE_MECON_IFACE)
#define BATTERY_SLEEP 1
#endif

namespace BatterySleep {

// The platform's part.
State& rtc();                       // the block in RTC memory (the simulated board: a file beside its data directory)
void rtcCommit();                   // the simulated board writes the file; on the ESP32 the memory is the store
Wake wakeCause();                   // what started this boot
bool trialPending();                // the running image is on trial (installed, not yet marked valid)
uint16_t readMv();                  // one battery reading through the board, the bench offset taken off
void restoreAdc(uint16_t x1000);    // the ADC factor the block carries, before the prefs load it (0: the default)
// Sleep for secs. Arms the timer first: false when it cannot, and then nothing has been turned off and the device
// keeps running. Otherwise it never returns. peripherals_up: the display, the radio and the GPS have started.
bool deepSleep(uint32_t secs, bool peripherals_up);
const char* sleepRefusal();         // why the last deepSleep() returned false (BatterySleep::Controller::sleepFailed)
void early();                       // first thing in setup(): let go of the pads a protective sleep held

// The bench test offset (MECON_BATTERY_TEST_OFFSET, never in a release build): mV taken off each reading the guard
// sees, kept in RTC memory so it survives the sleep. The cable's `battery test offset <mV>` sets it.
#ifdef MECON_BATTERY_TEST_OFFSET
int16_t& testOffset();
void testOffsetCommit();
// `battery test arm 0|1`: the guard acts as armed whatever the stored setting says. In RAM only, never saved: kept beside
// the offset (RTC memory, retained RAM, the simulated board's file), so it survives a protective sleep and a reboot, not a
// power-on, and the stored `battery.guard` is never touched. For a bench run on an enrolled board, whose stored setting
// only a signed request may change.
bool testArm();
void testArmSet(bool on);
#ifdef NRF52_PLATFORM
// Whether a protective sleep really enters SYSTEMOFF (`battery test systemoff 1`). Off by default: a bench build logs
// the threshold it would arm and stays up (`blocked:bench-dry`), because a board in SYSTEMOFF has left the USB bus and
// only a hand (USB re-plugged, the button, reset) brings it back. Kept in retained RAM.
bool testSystemOff();
void testSystemOffSet(bool on);
#endif
#endif

// Whether the device runs from external power, as far as the board can tell: USB power where it senses that, or its
// external-power pin (the T1000-E). A board that senses neither never says so, and a voltage is never taken for it. In a
// bench build with an offset set, an nRF52 board on its USB cable is taken as on battery, or the offset could never
// put it to sleep there (its sleep is SYSTEMOFF, which the cable's VBUS does not hold off). Defined below.

inline uint16_t offsetReading(uint16_t mv) {
#ifdef MECON_BATTERY_TEST_OFFSET
  const int16_t off = testOffset();
  if (mv && off > 0) return mv > (uint16_t)off ? (uint16_t)(mv - off) : 1;   // 1: below the valid range, so unknown
#endif
  return mv;
}

// Why the device may not sleep now (BusyGate.h), from the role's job service and update service.
template <class Jobs, class Updates> const char* busyOf(Jobs& jobs, const Updates& updates, bool emergency) {
  BusyGate::Inputs in;
  in.flash_write = BusyGate::flashWrites() != 0;
  auto* t = jobs.peek();
  in.job_open = t && t->openJob();
  in.update_transfer = updates.transferBusy();
  in.update_trial = trialPending();
  return BusyGate::reason(in, emergency);
}

// What the boot guard found, for the loop's first pass.
inline uint8_t& bootNote() {
  static uint8_t n = V_NONE;
  return n;
}

inline bool externalSensed(mesh::MainBoard* b) {
  if (!b) return false;
#if defined(MECON_BATTERY_TEST_OFFSET) && defined(NRF52_PLATFORM)
  if (testOffset() > 0) return false;
#endif
  const bool su = b->hasUsbPowerDetect(), sp = b->hasPowerDetect();
  return externalPower(su, su && b->isUsbPowered(), sp, sp && b->isExternalPowered());
}

#ifdef BATTERY_SLEEP
// Whether RTC memory holds a guard block, valid or damaged: false with the guard off and after a power-on.
inline bool holdsBlock() { return rtc().magic == MAGIC; }

// The boot guard: right after board.begin(), before the display, the radio, the file system and any network. On a
// timer wake below the recovery voltage it does not return. With the guard off (no block in RTC memory) it reads
// nothing and returns at once.
inline void bootGuard() {
  State& s = rtc();
  if (s.magic != MAGIC) return;   // a power-on, or the guard off: nothing to decide, nothing read
  restoreAdc(s.adc_x1000);
  Io io;
  io.read = [](void*) -> uint16_t { return readMv(); };
  io.wait = [](void*, uint32_t ms) { delay(ms); };
  io.sleep = [](void*, uint32_t secs) -> bool { rtcCommit(); return deepSleep(secs, false); };
  io.user = nullptr;
  const Boot b = boot(s, wakeCause(), trialPending(), io);
  rtcCommit();
  bootNote() = b.note;
}

// The loop's part, after the level tracker's reading. busy: BusyGate::reason over the role's jobs and update service.
// before: called once the guard decided to sleep and before the timer is armed (the Companion saves dirty contacts).
// ts: the clock, for the audit entry a refused sleep writes.
inline void loopTick(uint32_t now, const BatteryLevel& bl, mesh::MainBoard* b, Controller::BusyFn busy, void* user,
                     void (*before)(void*), uint32_t ts = 0) {
  static const char* audited = nullptr;   // one audit entry per run of the same refusal, not one per window
  if (bl.level() != BatteryLevel::CRITICAL) audited = nullptr;   // the episode is over
#ifdef MECON_BATTERY_TEST_OFFSET
  controller().benchArm(testArm());
#endif
  State& s = rtc();
  const State was = s;
  const bool external = externalSensed(b);
  const float adc = b ? b->getAdcMultiplier() : 0.0f;
  const uint16_t adc_x1000 = adc > 0.0f && adc < 60.0f ? (uint16_t)(adc * 1000.0f + 0.5f) : 0;
  const uint32_t secs = controller().tick(now, s, bl, external, adc_x1000, busy, user, bootNote());
  if (secs) {
    rtcCommit();
    if (before) before(user);
    if (!deepSleep(secs, true)) {
      const char* why = sleepRefusal();
      controller().sleepFailed(s, why);
      // A device the guard wanted asleep and could not put there: it is critical and up, so a manager sees it in the
      // audit log (`refused system guard-sleep`) as well as in the health stream's `effective`.
      if (why != audited) Posture::audit().add(ts, Posture::EV_REFUSED, Posture::CALLER_SYSTEM, Posture::W_GUARD_SLEEP);
      audited = why;
    }
  }
  if (memcmp(&was, &s, sizeof(s)) != 0) rtcCommit();
}
#endif

#ifdef MECON_BATTERY_TEST_OFFSET
// "battery test offset" (reads it) and "battery test offset <0-2000>" (sets it). The role calls this for its USB
// cable's lines only. False when the line is not this one.
inline bool testLine(const char* cmd, char* reply, size_t cap) {
  static const char A[] = "battery test arm";
  const size_t a = sizeof(A) - 1;
  if (memcmp(cmd, A, a) == 0 && (cmd[a] == 0 || cmd[a] == ' ')) {
    if (!cmd[a]) {
      snprintf(reply, cap, "> %d", testArm() ? 1 : 0);
    } else if ((cmd[a + 1] == '0' || cmd[a + 1] == '1') && !cmd[a + 2]) {
      testArmSet(cmd[a + 1] == '1');
      snprintf(reply, cap, cmd[a + 1] == '1' ? "OK - armed in RAM, not saved (bench build)"
                                             : "OK - disarmed in RAM; the stored setting decides (bench build)");
    } else {
      snprintf(reply, cap, "Err - battery test arm 0 or 1");
    }
    return true;
  }
#ifdef NRF52_PLATFORM
  static const char Q[] = "battery test systemoff";
  const size_t q = sizeof(Q) - 1;
  if (memcmp(cmd, Q, q) == 0 && (cmd[q] == 0 || cmd[q] == ' ')) {
    if (!cmd[q]) {
      snprintf(reply, cap, "> %d", testSystemOff() ? 1 : 0);
    } else if ((cmd[q + 1] == '0' || cmd[q + 1] == '1') && !cmd[q + 2]) {
      testSystemOffSet(cmd[q + 1] == '1');
      snprintf(reply, cap, "OK - battery test systemoff %c (bench build: 1 enters SYSTEMOFF, 0 stops before it)",
               cmd[q + 1]);
    } else {
      snprintf(reply, cap, "Err - battery test systemoff 0 or 1");
    }
    return true;
  }
#endif
  static const char P[] = "battery test offset";
  const size_t n = sizeof(P) - 1;
  if (memcmp(cmd, P, n) != 0 || (cmd[n] != 0 && cmd[n] != ' ')) return false;
  if (!cmd[n]) {
    snprintf(reply, cap, "> %d", (int)testOffset());
    return true;
  }
  const char* v = cmd + n + 1;
  uint32_t x = 0;
  size_t k = 0;
  for (; v[k] >= '0' && v[k] <= '9' && k < 5; k++) x = x * 10 + (uint32_t)(v[k] - '0');
  if (!k || v[k] || x > 2000) {
    snprintf(reply, cap, "Err - battery test offset 0 to 2000 (mV)");
    return true;
  }
  testOffset() = (int16_t)x;
  testOffsetCommit();
  snprintf(reply, cap, "OK - battery test offset %u mV (bench build: the guard reads the battery that much lower)",
           (unsigned)x);
  return true;
}
#endif

}  // namespace BatterySleep
