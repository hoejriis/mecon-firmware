#pragma once
// The nRF52840's internal flash, as the loader's main Region and its record page (src/helpers/updates/UpdLoader.h). It
// is written through the NVMC with the SoftDevice disabled: the loader runs before main, which is the only one that
// enables it.
//
// The NVMC programs whole 32-bit words, and a word may only have bits cleared between two erases. Every write here is
// word-aligned and word-sized; one that is not is refused. A write is read back, so a word the flash did not take
// fails the call.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <nrf.h>
#include "helpers/deployment/DepMarkerPage.h"
#include "helpers/updates/UpdLoader.h"

namespace LdrNrf {

const uint32_t FLASH_PAGE = 4096;

// A running watchdog outlives a soft reset, so one that main started still runs through a copy here: it is fed after
// every erase and every program. Only the reload registers main enabled are written.
inline void feedWatchdog() {
  if (!(NRF_WDT->RUNSTATUS & WDT_RUNSTATUS_RUNSTATUS_Msk)) return;
  for (uint32_t i = 0; i < 8; i++)
    if (NRF_WDT->RREN & (1u << i)) NRF_WDT->RR[i] = WDT_RR_RR_Reload;
}

inline void nvmcWait() {
  while (NRF_NVMC->READY == NVMC_READY_READY_Busy) {}
}

inline bool flashErase(uint32_t addr) {
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Een;
  nvmcWait();
  NRF_NVMC->ERASEPAGE = addr;
  nvmcWait();
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
  nvmcWait();
  feedWatchdog();
  const uint32_t* p = reinterpret_cast<const uint32_t*>(addr);
  for (uint32_t i = 0; i < FLASH_PAGE / 4; i++)
    if (p[i] != 0xFFFFFFFFu) return false;
  return true;
}

inline bool flashWrite(uint32_t addr, const void* buf, size_t n) {
  if ((addr & 3u) || (n & 3u)) return false;
  const uint8_t* src = static_cast<const uint8_t*>(buf);
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Wen;
  nvmcWait();
  for (size_t i = 0; i < n; i += 4) {
    uint32_t w;
    memcpy(&w, src + i, 4);
    *reinterpret_cast<volatile uint32_t*>(addr + i) = w;
    nvmcWait();
  }
  NRF_NVMC->CONFIG = NVMC_CONFIG_WEN_Ren;
  nvmcWait();
  feedWatchdog();
  return memcmp(reinterpret_cast<const void*>(addr), buf, n) == 0;
}

// Main: whole flash pages from `base`.
class FlashRegion : public Ldr::Region {
public:
  FlashRegion(uint32_t base, uint32_t size) : _base(base), _size(size) {}
  size_t size() const override { return _size; }
  size_t pageSize() const override { return FLASH_PAGE; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > _size || n > _size - off) return false;
    memcpy(buf, reinterpret_cast<const void*>(_base + off), n);
    return true;
  }
  bool erasePage(uint32_t page) override {
    if ((page + 1) * FLASH_PAGE > _size) return false;
    return flashErase(_base + page * FLASH_PAGE);
  }
  bool programPage(uint32_t page, const void* buf) override {
    if ((page + 1) * FLASH_PAGE > _size) return false;
    return flashWrite(_base + page * FLASH_PAGE, buf, FLASH_PAGE);
  }

private:
  uint32_t _base, _size;
};

// The record: one flash page.
class FlashPage : public Dep::FlashPage {
public:
  explicit FlashPage(uint32_t addr) : _addr(addr) {}
  size_t size() const override { return FLASH_PAGE; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > FLASH_PAGE || n > FLASH_PAGE - off) return false;
    memcpy(buf, reinterpret_cast<const void*>(_addr + off), n);
    return true;
  }
  bool write(uint32_t off, const void* buf, size_t n) override {
    if (off > FLASH_PAGE || n > FLASH_PAGE - off) return false;
    return flashWrite(_addr + off, buf, n);
  }
  bool erase() override { return flashErase(_addr); }

private:
  uint32_t _addr;
};

}  // namespace LdrNrf
