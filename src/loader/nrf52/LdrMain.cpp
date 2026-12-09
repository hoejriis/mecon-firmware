// The nRF52 apply loader as a program (docs/contract/LORA_UPDATES.md, "The nRF52 apply loader"): it reads the record,
// takes the apply's next steps by src/helpers/updates/UpdLoader.h, and then starts main, resets to try again, or stays
// in the bootloader's USB DFU. It runs with the SoftDevice disabled, interrupts off, and no framework: it starts here
// from the stock bootloader through the SoftDevice, as the application at 0x27000, and leaves the chip as reset left it
// (the QSPI peripheral stopped) before it starts main.
//
// Built only in env WioTrackerL1_loader (variants/wio-tracker-l1/platformio.ini).
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <nrf.h>
#include <nrf_sdm.h>
#include "helpers/updates/UpdLoader.h"
#include "LdrFlash.h"
#include "LdrLayout.h"
#include "LdrQspi.h"

using namespace LdrNrf;

namespace {

// A vector table is plausible when its stack pointer is in RAM and its reset handler is a Thumb address inside main.
bool mainPlausible() {
  const uint32_t* v = reinterpret_cast<const uint32_t*>(MAIN_BASE);
  const uint32_t sp = v[0], pc = v[1];
  return sp > 0x20000000u && sp <= 0x20040000u && (sp & 3u) == 0 && (pc & 1u) && pc > MAIN_BASE &&
         pc < MAIN_BASE + MAIN_SIZE;
}

[[noreturn]] void resetInto(uint32_t gpregret) {
  NRF_POWER->GPREGRET = gpregret;
  NVIC_SystemReset();
  for (;;) {}
}

// Main's interrupts go to its own table: the SoftDevice forwards to the address set here, which it keeps once main
// enables it. Then main starts as if from reset, with its own stack.
[[noreturn]] void startMain() {
  if (!mainPlausible() || sd_softdevice_vector_table_base_set(MAIN_BASE) != NRF_SUCCESS) resetInto(DFU_MAGIC_UF2);
  const uint32_t* v = reinterpret_cast<const uint32_t*>(MAIN_BASE);
  const uint32_t sp = v[0], pc = v[1];
  __asm volatile(
      "msr msp, %0\n"
      "bx %1\n"
      :
      : "r"(sp), "r"(pc));
  for (;;) {}
}

}  // namespace

int main() {
  FlashPage record(RECORD_PAGE);
  QspiChip chip;
  Ldr::Window stage(chip, STAGE_FIRST, WINDOW_PAGES), backup(chip, BACKUP_FIRST, WINDOW_PAGES);
  FlashRegion mainRegion(MAIN_BASE, MAIN_SIZE);
  const Ldr::Outcome o = Ldr::boot(record, stage, backup, mainRegion);
  chip.end();
  switch (o.action) {
    case Ldr::BOOT_MAIN:
      startMain();
    case Ldr::HALT:
      resetInto(0);   // counted in the halt log: after 3 the record reads halted, which is final
    case Ldr::DFU:
    default:
      resetInto(DFU_MAGIC_UF2);
  }
}
