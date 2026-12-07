#pragma once
// The nRF52 apply loader as a program (docs/contract/LORA_UPDATES.md, "The nRF52 apply loader"): the Wio Tracker L1
// Repeater's flash layout in the loader layout, and what the program does with Ldr::boot()'s outcome. Pure and
// platform-free, host-tested in test/test_loader_program; the hardware side (flash, QSPI, the jump) is in src/loader/nrf52/.
//
// Internal flash (nRF52840, 4 KB pages):
//   0x00000  MBR, then the S140 v7 SoftDevice
//   0x27000  the loader, at most 8 KB: the application the stock bootloader starts (boards/apply_loader_s140_v7.ld)
//   0x29000  the main image, up to 0xEA000 (boards/nrf52840_s140_v7_floor_eb_loader.ld)
//   0xEA000  the loader's record page; 0xEB000 the security floor's page; 0xEC000 the provisioned marker's page. The
//            bootloader keeps 0xEA000-0xF4000 across a serial DFU and a UF2.
// External QSPI flash (2 MB, 4 KB sectors): the stage in the first megabyte, the backup in the second.
#include <stdint.h>
#include "helpers/updates/UpdLoader.h"

namespace LdrBoot {

const uint32_t FLASH_PAGE = 0x1000;
const uint32_t LOADER_START = 0x27000;   // the application's start after the S140 v7 SoftDevice: where the bootloader jumps
const uint32_t LOADER_MAX = 0x2000;      // the loader's room; its link fails above it
const uint32_t MAIN_START = LOADER_START + LOADER_MAX;
const uint32_t RECORD_PAGE = 0xEA000;
const uint32_t FLOOR_PAGE = 0xEB000;
const uint32_t MARKER_PAGE = 0xEC000;
const uint32_t MAIN_END = RECORD_PAGE;   // the main image ends below the record page
const uint32_t MAIN_SIZE = MAIN_END - MAIN_START;

const uint32_t QSPI_SIZE = 0x200000;
const uint32_t STAGE_START = 0;
const uint32_t STAGE_SIZE = 0x100000;
const uint32_t BACKUP_START = STAGE_START + STAGE_SIZE;
const uint32_t BACKUP_SIZE = 0x100000;

// The application's RAM (above the SoftDevice's) and the top of the part: where a main image's stack may start.
const uint32_t APP_RAM_START = 0x20006000;
const uint32_t RAM_END = 0x20040000;

static_assert(MAIN_START % FLASH_PAGE == 0 && MAIN_END % FLASH_PAGE == 0, "main is whole pages");
static_assert(MAIN_SIZE / FLASH_PAGE <= Ldr::MAX_PAGES, "the record's logs hold every page of main");
static_assert(RECORD_PAGE + FLASH_PAGE == FLOOR_PAGE && FLOOR_PAGE + FLASH_PAGE == MARKER_PAGE, "record, floor, marker");
static_assert(Ldr::REC_SIZE == FLASH_PAGE, "the record is one page");
static_assert(STAGE_SIZE >= MAIN_SIZE && BACKUP_SIZE >= MAIN_SIZE, "the stage and the backup hold a whole main");
static_assert(BACKUP_START >= STAGE_START + STAGE_SIZE && BACKUP_START + BACKUP_SIZE <= QSPI_SIZE, "QSPI split");
static_assert(STAGE_START % FLASH_PAGE == 0 && BACKUP_START % FLASH_PAGE == 0, "QSPI areas on sector boundaries");

// Main's first two vector words name a stack inside the application's RAM and a reset handler inside main, past its
// vector table, in Thumb state. Erased flash, a loader-only board or a main linked for another address fails, and the
// loader then stays in the bootloader's USB DFU rather than jump into it.
inline bool vectorsStartable(uint32_t sp, uint32_t reset) {
  if ((sp & 3) || sp <= APP_RAM_START || sp > RAM_END) return false;
  if (!(reset & 1)) return false;
  const uint32_t pc = reset & ~1u;
  return pc >= MAIN_START + Ldr::IMG_DESC_OFF && pc < MAIN_END;
}

// What the program does once Ldr::boot() returns.
enum Hw {
  JUMP_MAIN,   // forward the SoftDevice's interrupts to main's vector table and start main
  RESET,       // a halt the record counted: reset, and the next boot tries again (at most Ldr::HALT_TRIES times)
  ENTER_DFU    // stay in the bootloader's USB DFU (serial DFU and UF2): start nothing until a USB install or a reset
};

inline Hw hwAction(const Ldr::Outcome& o, bool main_startable) {
  switch (o.action) {
    case Ldr::BOOT_MAIN:
      return main_startable ? JUMP_MAIN : ENTER_DFU;
    case Ldr::HALT:
      // Ldr::halt() returns HALT only once its entry is in the halt log, so the resets end in HALTED. The one HALT with
      // no entry, the step limit (state CORRUPT, which no step returns as a halt), would reset for ever: DFU instead.
      return o.state == Ldr::CORRUPT ? ENTER_DFU : RESET;
    default:
      return ENTER_DFU;
  }
}

// The Adafruit bootloader's GPREGRET value that keeps it in USB DFU (UF2 drive and serial DFU) at the next reset.
const uint8_t DFU_MAGIC_UF2_RESET = 0x57;

}  // namespace LdrBoot
