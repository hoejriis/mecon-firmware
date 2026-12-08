#pragma once
#include <stdint.h>
#include "BatterySleep.h"

// The arithmetic of the protective sleep on the nRF52 boards (the Wio Tracker L1 and the T1000-E). Platform-free,
// tested natively (test/test_battery_sleep_nrf52); the platform part is src/helpers/BatterySleepNrf52.cpp.
//
// The sleep there is SYSTEMOFF, which has no timer. It wakes on USB VBUS, the user button, the reset pin, and, where
// the board can keep its battery divider on through SYSTEMOFF, the low-power comparator (LPCOMP) on that divider's
// input. The comparator compares the input with a fraction of VDD, k/16 for k = 1 to 15, and its UP event fires only on
// a rising crossing. So:
//   - the fraction is chosen at sleep time from VDD as measured then: the smallest k whose battery equivalent
//     (VDD x k/16 x the divider) is at or above the recovery voltage (BatterySleep::recoverMv);
//   - when no k fits, or VDD reads outside its range, the comparator cannot wake the device: a board that relies on it
//     does not sleep;
//   - when the comparator already reads above the chosen fraction right after it is armed, an UP edge would never
//     come, and the ADC (which says critical) and the comparator disagree: the device does not sleep then either.
// While VDD follows the cell (below the regulator's output), the input and the reference both scale with the cell, so
// with k above 8 (a divider of 2) the comparator cannot fire until the cell is back above regulation. That suits a
// recovery voltage above the regulator's output. None of this has been measured on the boards.
namespace BatterySleepNrf52 {

static const uint16_t VDD_MIN_MV = 1700;   // the nRF52840's VDD range, 1.7 to 3.6 V: a reading outside it is a fault
static const uint16_t VDD_MAX_MV = 3600;
static const uint8_t K_MAX = 15;           // 15/16 of VDD, the comparator's highest fraction

// The comparator's REFSEL value for k/16 of VDD: the eighths are 0 to 6 (1/8 to 7/8, the even sixteenths), the odd
// sixteenths 8 to 15 (1/16, 3/16 ... 15/16). k is 1 to 15.
inline uint8_t refselOf(uint8_t k) { return (k & 1) ? (uint8_t)(8 + (k - 1) / 2) : (uint8_t)(k / 2 - 1); }

// The battery voltage the comparator's threshold k/16 of VDD stands for, through the divider (x1000: 2000 is x2).
inline uint32_t batteryEquivalentMv(uint16_t vdd_mv, uint8_t k, uint16_t divider_x1000) {
  return ((uint32_t)vdd_mv * k * divider_x1000 + 8000) / 16000;
}

struct Ref {
  uint8_t k;            // 0: none fits; the comparator cannot be armed
  uint16_t battery_mv;  // the battery voltage the threshold stands for (0 when k is 0)
};

// The smallest fraction whose battery equivalent is at or above want_mv, starting at k_from (1 for the first try).
inline Ref chooseRef(uint16_t vdd_mv, uint16_t want_mv, uint16_t divider_x1000, uint8_t k_from = 1) {
  Ref r = {0, 0};
  if (vdd_mv < VDD_MIN_MV || vdd_mv > VDD_MAX_MV || !divider_x1000 || !want_mv) return r;
  for (uint8_t k = k_from ? k_from : 1; k <= K_MAX; k++) {
    const uint32_t mv = batteryEquivalentMv(vdd_mv, k, divider_x1000);
    if (mv >= want_mv) {
      r.k = k;
      r.battery_mv = (uint16_t)(mv > 0xFFFF ? 0xFFFF : mv);
      return r;
    }
  }
  return r;
}

// The RAM section that holds an address, for System OFF retention (POWER.RAM[block].POWERSET, bit 16 + section).
// The nRF52840's 256 KB: blocks 0 to 7 are 8 KB of two 4 KB sections each, block 8 is 192 KB of six 32 KB sections.
struct RamSection {
  uint8_t block;    // 9: the address is not in RAM
  uint8_t section;
};
static const uint32_t RAM_BASE = 0x20000000u;
static const uint32_t RAM_SIZE = 0x40000u;
inline RamSection ramSectionOf(uint32_t addr) {
  if (addr < RAM_BASE || addr - RAM_BASE >= RAM_SIZE) return {9, 0};
  const uint32_t o = addr - RAM_BASE;
  if (o < 0x10000u) return {(uint8_t)(o / 0x2000u), (uint8_t)((o % 0x2000u) / 0x1000u)};
  return {8, (uint8_t)((o - 0x10000u) / 0x8000u)};
}

// RESETREAS bits on the nRF52840 (the product specification's POWER chapter).
static const uint32_t RR_RESETPIN = 1u << 0, RR_DOG = 1u << 1, RR_SREQ = 1u << 2, RR_LOCKUP = 1u << 3,
                      RR_OFF = 1u << 16, RR_LPCOMP = 1u << 17, RR_DIF = 1u << 18, RR_NFC = 1u << 19,
                      RR_VBUS = 1u << 20;

// What started this boot, for the policy (BatterySleep::boot): a comparator wake is a recheck, a GPIO wake from
// SYSTEMOFF is the user button (the only GPIO armed), a VBUS wake is external power, no bit at all is a power-on reset
// (a brownout, as far as the guard can tell: a block that survived it in RAM means the device was up with the guard on),
// and anything else (the reset pin, a watchdog, a soft reset) is a reset.
inline BatterySleep::Wake wakeOf(uint32_t resetreas) {
  if (resetreas & RR_LPCOMP) return BatterySleep::W_COMPARATOR;
  if (resetreas & RR_OFF) return BatterySleep::W_BUTTON;
  if (resetreas & RR_VBUS) return BatterySleep::W_EXTERNAL;
  if (!resetreas) return BatterySleep::W_BROWNOUT;
  return BatterySleep::W_OTHER;
}

}  // namespace BatterySleepNrf52
