// The protective sleep's platform part on the nRF52 boards (the Wio Tracker L1 and the T1000-E): SYSTEMOFF, woken by
// USB VBUS, the user button, the reset pin and, where the board defines BATTERY_SLEEP_LPCOMP_AIN (the Wio), the
// low-power comparator on the battery divider. The guard's block is kept in RAM that is retained through SYSTEMOFF.
// Policy and state: BatterySleep.h; the threshold arithmetic: BatterySleepNrf52.h; the board-independent part:
// BatterySleepRun.h. No current in SYSTEMOFF, with or without the comparator or the retained RAM, has been measured.
#if defined(NRF52_PLATFORM) && defined(BATTERY_SLEEP_BOARD) && defined(ENABLE_MECON_IFACE)

#include <Arduino.h>
#include <target.h>
#include <nrf_soc.h>
#include "BatterySleepRun.h"
#include "BatterySleepNrf52.h"
#include "updates/UpdSlot.h"

#ifndef BATTERY_SLEEP_DIVIDER_X1000
#define BATTERY_SLEEP_DIVIDER_X1000 2000   // both boards read the cell through a divider of 2 (variant.h)
#endif
#ifndef USER_BTN_PRESSED
#define USER_BTN_PRESSED LOW
#endif

static const uint8_t SHUTDOWN_LOW_VOLTAGE = 0x4C;   // GPREGRET2, as upstream's SHUTDOWN_REASON_LOW_VOLTAGE

extern uint32_t g_nrf52_reset_reason;   // NRF52Board.cpp: RESETREAS, read before SystemInit

// In .noinit, which the C runtime neither zeroes nor loads (boards/*.ld), and which SYSTEMOFF keeps once its RAM
// section is set to be retained (deepSleep). A power-on leaves it random: the magic and the CRC tell.
static BatterySleep::State g_state __attribute__((section(".noinit"), aligned(32)));
#ifdef MECON_BATTERY_TEST_OFFSET
static uint32_t g_offset_word __attribute__((section(".noinit"), aligned(32)));   // offset low, complement high
static uint32_t g_bench_word __attribute__((section(".noinit"), aligned(32)));    // bit 0 SYSTEMOFF, bit 1 arm; complement high
#endif

static const char* g_refusal = "timer-failed";

static uint32_t ramPowerMask(uint8_t section) { return (POWER_RAM_POWER_S0RETENTION_Msk << section); }

// Keep the RAM section that holds p through SYSTEMOFF.
static void retain(const void* p, bool sd) {
  const BatterySleepNrf52::RamSection r = BatterySleepNrf52::ramSectionOf((uint32_t)(uintptr_t)p);
  if (r.block > 8) return;
  if (sd) sd_power_ram_power_set(r.block, ramPowerMask(r.section));
  else NRF_POWER->RAM[r.block].POWERSET = ramPowerMask(r.section);
}

static bool softdevice() {
  uint8_t sd = 0;
  sd_softdevice_is_enabled(&sd);
  return sd != 0;
}

#ifdef BATTERY_SLEEP_LPCOMP_AIN
static void lpcompOff() {
  NRF_LPCOMP->TASKS_STOP = 1;
  NRF_LPCOMP->ENABLE = LPCOMP_ENABLE_ENABLE_Disabled;
  NRF_LPCOMP->INTENCLR = 0xFFFFFFFF;
}

// VDD in mV, through the SAADC's own VDD input: the internal 0.6 V reference with a gain of 1/6 is a 3.6 V range.
static uint16_t readVddMv() {
  analogReadResolution(12);
  analogReference(AR_INTERNAL);
  delay(1);
  const uint32_t raw = analogReadVDD();
  return (uint16_t)((raw * 3600UL + 2048) / 4096);
}

// Arm the comparator's UP wake for the threshold k/16 of VDD. False, with the comparator off and g_refusal set, when it
// already reads above the threshold: no rising edge would come.
static bool armComparator(uint8_t k) {
  lpcompOff();
  NRF_LPCOMP->PSEL = ((uint32_t)BATTERY_SLEEP_LPCOMP_AIN << LPCOMP_PSEL_PSEL_Pos) & LPCOMP_PSEL_PSEL_Msk;
  NRF_LPCOMP->REFSEL = ((uint32_t)BatterySleepNrf52::refselOf(k) << LPCOMP_REFSEL_REFSEL_Pos) & LPCOMP_REFSEL_REFSEL_Msk;
  NRF_LPCOMP->HYST = LPCOMP_HYST_HYST_Enabled;
  NRF_LPCOMP->ANADETECT = LPCOMP_ANADETECT_ANADETECT_Up;
  NRF_LPCOMP->EVENTS_READY = 0;
  NRF_LPCOMP->EVENTS_DOWN = 0;
  NRF_LPCOMP->EVENTS_UP = 0;
  NRF_LPCOMP->EVENTS_CROSS = 0;
  NRF_LPCOMP->ENABLE = LPCOMP_ENABLE_ENABLE_Enabled;
  NRF_LPCOMP->TASKS_START = 1;
  for (uint8_t i = 0; i < 40 && !NRF_LPCOMP->EVENTS_READY; i++) delayMicroseconds(50);
  if (!NRF_LPCOMP->EVENTS_READY) {
    lpcompOff();
    g_refusal = "lpcomp-not-ready";
    return false;
  }
  NRF_LPCOMP->TASKS_SAMPLE = 1;
  delayMicroseconds(50);
  if (NRF_LPCOMP->RESULT & LPCOMP_RESULT_RESULT_Msk) {   // above already: the ADC and the comparator disagree
    lpcompOff();
    g_refusal = "lpcomp-above";
    return false;
  }
  NRF_LPCOMP->EVENTS_UP = 0;
  NRF_LPCOMP->INTENSET = LPCOMP_INTENSET_UP_Msk;   // a SYSTEMOFF wake needs the event enabled
  return true;
}
#endif

#ifdef MECON_BATTERY_TEST_OFFSET
static uint16_t benchBits() {
  const uint16_t lo = (uint16_t)(g_bench_word & 0xFFFF), hi = (uint16_t)(g_bench_word >> 16);
  return (uint16_t)~lo == hi && lo <= 3 ? lo : 0;   // a power-on's random RAM reads as nothing set
}
static void benchBitsSet(uint16_t lo) { g_bench_word = ((uint32_t)(uint16_t)~lo << 16) | lo; }
static bool benchSystemOff() { return (benchBits() & 1) != 0; }
#endif

namespace BatterySleep {

State& rtc() { return g_state; }
void rtcCommit() {}   // the RAM is the store; deepSleep() sets it to be retained
Wake wakeCause() { return BatterySleepNrf52::wakeOf(g_nrf52_reset_reason); }
bool trialPending() { return Upd::runningState() == Upd::RS_PENDING; }
uint16_t readMv() { return offsetReading(board.getBattMilliVolts()); }
void restoreAdc(uint16_t) {}
void early() {}
const char* sleepRefusal() { return g_refusal; }

bool deepSleep(uint32_t secs, bool peripherals_up) {
  (void)secs;   // SYSTEMOFF has no timer
  (void)peripherals_up;   // shutdownPeripherals() is safe either way: it resets the radio before powering it down
#ifdef BATTERY_SLEEP_LPCOMP_AIN
  // The comparator's threshold for the recovery voltage, from VDD as it is now. In a bench build the guard reads the
  // cell lower by the offset, the comparator sees the real cell: the threshold rises by the offset, so the cell is under
  // it, as it would be.
  uint32_t want = recoverMv(g_state);
#ifdef MECON_BATTERY_TEST_OFFSET
  want += (uint32_t)testOffset();
#endif
  const uint16_t vdd = readVddMv();
  const BatterySleepNrf52::Ref r =
      BatterySleepNrf52::chooseRef(vdd, (uint16_t)(want > 0xFFFF ? 0xFFFF : want), BATTERY_SLEEP_DIVIDER_X1000);
  if (!r.k) {
    g_refusal = vdd < BatterySleepNrf52::VDD_MIN_MV || vdd > BatterySleepNrf52::VDD_MAX_MV ? "vdd-invalid" : "no-threshold";
    return false;
  }
  if (!armComparator(r.k)) return false;
  Serial.printf("guard: SYSTEMOFF, wake at %u mV (lpcomp %u/16 of VDD %u mV, recovery %u mV)\r\n",
                (unsigned)r.battery_mv, (unsigned)r.k, (unsigned)vdd, (unsigned)recoverMv(g_state));
#else
  Serial.printf("guard: SYSTEMOFF, wake by USB power, the button or reset (recovery %u mV)\r\n",
                (unsigned)recoverMv(g_state));
#endif
#ifdef MECON_BATTERY_TEST_OFFSET
  if (!benchSystemOff()) {   // a bench build stops here unless `battery test systemoff 1` was set
#ifdef BATTERY_SLEEP_LPCOMP_AIN
    lpcompOff();
#endif
    Serial.printf("guard: bench-dry, not entered\r\n");
    g_refusal = "bench-dry";
    return false;
  }
#endif
  board.shutdownPeripherals();
#ifdef T1000_E
  // The sensor and GNSS rails off, as the board's powerOff() leaves them. The battery divider is on PIN_3V3_EN too, so
  // the comparator is not used on this board: a standing load on a critical cell (BATTERY_SLEEP_LPCOMP_AIN unset).
#ifdef HAS_GPS
  digitalWrite(GPS_VRTC_EN, LOW);
  digitalWrite(GPS_RESET, LOW);
  digitalWrite(GPS_SLEEP_INT, LOW);
  digitalWrite(GPS_RTC_INT, LOW);
  digitalWrite(GPS_EN, LOW);
#endif
#ifdef BUZZER_EN
  digitalWrite(BUZZER_EN, LOW);
#endif
#ifdef PIN_3V3_EN
  digitalWrite(PIN_3V3_EN, LOW);
#endif
#ifdef PIN_3V3_ACC_EN
  digitalWrite(PIN_3V3_ACC_EN, LOW);
#endif
#endif
#ifdef PIN_USER_BTN
  // The user button wakes it for a maintenance lease (a GPIO wake from SYSTEMOFF reads as OFF in RESETREAS).
  nrf_gpio_cfg_sense_input(PIN_USER_BTN, USER_BTN_PRESSED == LOW ? NRF_GPIO_PIN_PULLUP : NRF_GPIO_PIN_NOPULL,
                           USER_BTN_PRESSED == LOW ? NRF_GPIO_PIN_SENSE_LOW : NRF_GPIO_PIN_SENSE_HIGH);
#endif
  const bool sd = softdevice();
  retain(&g_state, sd);
#ifdef MECON_BATTERY_TEST_OFFSET
  retain(&g_offset_word, sd);
  retain(&g_bench_word, sd);
#endif
  if (sd) {
    sd_power_usbdetected_enable(1);   // VBUS: plugging in a charger wakes it
    sd_power_gpregret_clr(1, 0xFF);
    sd_power_gpregret_set(1, SHUTDOWN_LOW_VOLTAGE);
  } else {
    NRF_POWER->EVENTS_USBDETECTED = 0;
    NRF_POWER->INTENSET = POWER_INTENSET_USBDETECTED_Msk;
    NRF_POWER->GPREGRET2 = SHUTDOWN_LOW_VOLTAGE;
  }
  Serial.flush();
  delay(20);
  if (sd) sd_power_system_off();
  NRF_POWER->SYSTEMOFF = POWER_SYSTEMOFF_SYSTEMOFF_Enter;
  NVIC_SystemReset();   // not reached; a reset boots normally (the guard reads it as a reset)
  return false;
}

#ifdef MECON_BATTERY_TEST_OFFSET
int16_t& testOffset() {
  static int16_t off = 0;
  static bool loaded = false;
  if (!loaded) {
    loaded = true;
    const uint16_t lo = (uint16_t)(g_offset_word & 0xFFFF), hi = (uint16_t)(g_offset_word >> 16);
    if ((uint16_t)~lo == hi && lo <= 2000) off = (int16_t)lo;
  }
  return off;
}
void testOffsetCommit() {
  const uint16_t lo = (uint16_t)testOffset();
  g_offset_word = ((uint32_t)(uint16_t)~lo << 16) | lo;
}
bool testSystemOff() { return benchSystemOff(); }
void testSystemOffSet(bool on) { benchBitsSet((uint16_t)((benchBits() & ~1u) | (on ? 1u : 0u))); }
bool testArm() { return (benchBits() & 2) != 0; }
void testArmSet(bool on) { benchBitsSet((uint16_t)((benchBits() & ~2u) | (on ? 2u : 0u))); }
#endif

}  // namespace BatterySleep

#endif
