#pragma once
// The nRF52 loader layout on the Wio Tracker L1 Repeater and Room server (docs/contract/LORA_UPDATES.md, "The nRF52 apply
// loader"). The stock bootloader starts the application at 0x27000, the first byte after the S140 v7 SoftDevice: the
// loader is linked there (boards/loader_nrf52840_s140_v7.ld), and main above it
// (boards/nrf52840_s140_v7_loader_main.ld). Each linker script fails a build whose image would pass its end.
#include <stdint.h>

namespace LdrNrf {

const uint32_t LOADER_BASE = 0x27000;
const uint32_t LOADER_SIZE = 0x5000;                    // 20 KB
const uint32_t MAIN_BASE = LOADER_BASE + LOADER_SIZE;   // 0x2C000
const uint32_t RECORD_PAGE = 0xEA000;                   // kept by the bootloader across a serial DFU and a UF2
const uint32_t MAIN_SIZE = RECORD_PAGE - MAIN_BASE;     // 760 KB: main ends below the record page

// The QSPI chip: the stage in its first MB, the backup in its second, each 256 pages of 4 KB.
const uint32_t STAGE_FIRST = 0, BACKUP_FIRST = 256, WINDOW_PAGES = 256;

// The Adafruit bootloader's GPREGRET value for "stay in DFU" (its UF2 drive and serial DFU both).
const uint32_t DFU_MAGIC_UF2 = 0x57;

static_assert(MAIN_BASE % 4096 == 0 && MAIN_SIZE % 4096 == 0, "whole pages");

}  // namespace LdrNrf
