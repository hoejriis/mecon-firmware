#pragma once
// Word-by-word writes to a page of the nRF52's internal flash, for the pages whose power-cut handling rests on a write
// that only clears bits: the provisioned marker (src/helpers/deployment/DepMarker.cpp), the security floor
// (src/helpers/updates/UpdFloor.cpp) and, on a loader board, the apply loader's record (src/helpers/updates/UpdSlot.cpp).
//
// The core's flash_nrf5x_write cannot serve them: its flush (flash_cache_flush) erases the whole 4 KB page and programs it
// again whenever the page differs, so a power cut between the two leaves the page erased. Here a write programs only the
// words it is given, and an erase is only ever the caller's own (a slot log compacting a full page).
//
// With the SoftDevice disabled (the Repeater and Room server) the words go through the NVMC directly. With it enabled (a
// BLE Companion) they go through sd_flash_write and sd_flash_page_erase, whose completion the SoftDevice reports as a SoC
// event. The core routes that event to its own flash_nrf5x_event_cb and waits on a semaphore of its own, so this file
// wraps the core's flash entry points at link time (-Wl,--wrap, set with NRF_FLASH_WRAP in platformio.ini's nrf52_base):
// one lock covers every core flash operation (InternalFS, ExtraFS) and every write here, and while a write here is in
// flight its event comes here and never reaches the core. Either path reads the words back, so a word the flash did not
// take fails the call.
#include <stddef.h>
#include <stdint.h>
#include "helpers/deployment/DepMarkerPage.h"

namespace NrfFlash {

const uint32_t PAGE = 4096;

// `n` bytes at `addr`, both word-aligned: programmed, then read back. False when unaligned, not taken, or (SoftDevice
// enabled) not completed within its time.
bool program(uint32_t addr, const void* buf, size_t n);
// The page at `addr` (page-aligned): erased, then read back as all 0xFF.
bool erasePage(uint32_t addr);

// One flash page at `addr`, read directly and written through program() and erasePage().
class WordPage : public Dep::FlashPage {
public:
  explicit WordPage(uint32_t addr) : _addr(addr) {}
  size_t size() const override { return PAGE; }
  bool read(uint32_t off, void* buf, size_t n) override;
  bool write(uint32_t off, const void* buf, size_t n) override;
  bool erase() override { return erasePage(_addr); }

private:
  uint32_t _addr;
};

}  // namespace NrfFlash
