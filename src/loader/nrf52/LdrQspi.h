#pragma once
// The Wio Tracker L1's 2 MB QSPI flash (a PUYA P25Q16H) for the loader, driven by the QSPI peripheral's registers. The
// running image's driver (src/helpers/updates/UpdQspi.cpp) uses nrfx_qspi and the Arduino core, which the loader does
// not link. The settings are the same: single-line fast read and page program, 24-bit addresses, SPI mode 0, 16 MHz.
//
// The peripheral moves data by EasyDMA: RAM buffers, word-aligned, lengths and flash addresses in whole words. read()
// takes any offset and length through a small aligned buffer. The peripheral sends the write enable itself before each
// program and erase; each then waits for the chip's write-in-progress bit (status register bit 0) to clear, within a
// bound of polls, as there is no timer here.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <nrf.h>
#include "helpers/updates/UpdLoader.h"
#include "LdrFlash.h"

namespace LdrNrf {

// The Wio Tracker L1's QSPI pins (variants/wio-tracker-l1/variant.cpp), all on port 0.
const uint32_t QSPI_SCK = 21, QSPI_CSN = 25, QSPI_IO0 = 20, QSPI_IO1 = 24, QSPI_IO2 = 22, QSPI_IO3 = 23;

class QspiChip : public Ldr::Region {
public:
  static const size_t PAGE = 4096;                 // the chip's sector: the smallest erase
  static const size_t SIZE = 2u * 1024u * 1024u;   // the whole chip
  static const size_t PROGRAM = 256;               // the chip's program page

  size_t size() const override { return SIZE; }
  size_t pageSize() const override { return PAGE; }

  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > SIZE || n > SIZE - off || !begin()) return false;
    uint8_t* out = static_cast<uint8_t*>(buf);
    while (n) {
      const uint32_t start = off & ~3u;
      const size_t skip = off - start;
      size_t k = sizeof(_bounce) - skip;
      if (k > n) k = n;
      const size_t len = (skip + k + 3) & ~(size_t)3;
      if (start + len > SIZE) return false;
      NRF_QSPI->READ.SRC = start;
      NRF_QSPI->READ.DST = reinterpret_cast<uint32_t>(_bounce);
      NRF_QSPI->READ.CNT = len;
      if (!run(&NRF_QSPI->TASKS_READSTART)) return false;
      memcpy(out, reinterpret_cast<const uint8_t*>(_bounce) + skip, k);
      out += k;
      off += (uint32_t)k;
      n -= k;
    }
    return true;
  }

  bool erasePage(uint32_t page) override {
    if ((page + 1) * PAGE > SIZE || !begin()) return false;
    NRF_QSPI->ERASE.PTR = page * PAGE;
    NRF_QSPI->ERASE.LEN = QSPI_ERASE_LEN_LEN_4KB;
    const bool ok = run(&NRF_QSPI->TASKS_ERASESTART) && idle(ERASE_POLLS);
    feedWatchdog();
    return ok;
  }

  bool programPage(uint32_t page, const void* buf) override {
    if ((page + 1) * PAGE > SIZE || !begin()) return false;
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    for (size_t at = 0; at < PAGE; at += PROGRAM) {
      memcpy(_bounce, p + at, PROGRAM);
      NRF_QSPI->WRITE.DST = page * PAGE + (uint32_t)at;
      NRF_QSPI->WRITE.SRC = reinterpret_cast<uint32_t>(_bounce);
      NRF_QSPI->WRITE.CNT = PROGRAM;
      if (!run(&NRF_QSPI->TASKS_WRITESTART) || !idle(PROGRAM_POLLS)) return false;
    }
    feedWatchdog();
    return true;
  }

  // Stops the peripheral and its pins, so main starts it from reset (nRF52840 erratum 122: write 1 to 0x40029054 after
  // the deactivate, or the disabled peripheral keeps drawing current).
  void end() {
    if (!_on) return;
    NRF_QSPI->EVENTS_READY = 0;
    NRF_QSPI->TASKS_DEACTIVATE = 1;
    *reinterpret_cast<volatile uint32_t*>(0x40029054u) = 1;
    NRF_QSPI->ENABLE = QSPI_ENABLE_ENABLE_Disabled;
    NRF_QSPI->PSEL.SCK = 0xFFFFFFFFu;
    NRF_QSPI->PSEL.CSN = 0xFFFFFFFFu;
    NRF_QSPI->PSEL.IO0 = 0xFFFFFFFFu;
    NRF_QSPI->PSEL.IO1 = 0xFFFFFFFFu;
    NRF_QSPI->PSEL.IO2 = 0xFFFFFFFFu;
    NRF_QSPI->PSEL.IO3 = 0xFFFFFFFFu;
    _on = false;
  }

private:
  // Polls of the ready event, and of the status register: a 4 KB erase takes up to about 300 ms on the P25Q16H, a page
  // program a few. One status poll is a 2-byte transfer at 16 MHz plus its set-up, a few microseconds, so these bounds
  // are a few seconds, well past the chip's worst case.
  static const uint32_t READY_POLLS = 4000000u;
  static const uint32_t ERASE_POLLS = 2000000u;
  static const uint32_t PROGRAM_POLLS = 200000u;

  bool begin() {
    if (_on) return true;
    NRF_QSPI->PSEL.SCK = QSPI_SCK;
    NRF_QSPI->PSEL.CSN = QSPI_CSN;
    NRF_QSPI->PSEL.IO0 = QSPI_IO0;
    NRF_QSPI->PSEL.IO1 = QSPI_IO1;
    NRF_QSPI->PSEL.IO2 = QSPI_IO2;
    NRF_QSPI->PSEL.IO3 = QSPI_IO3;
    NRF_QSPI->IFCONFIG0 = (QSPI_IFCONFIG0_READOC_FASTREAD << QSPI_IFCONFIG0_READOC_Pos) |
                          (QSPI_IFCONFIG0_WRITEOC_PP << QSPI_IFCONFIG0_WRITEOC_Pos) |
                          (QSPI_IFCONFIG0_ADDRMODE_24BIT << QSPI_IFCONFIG0_ADDRMODE_Pos) |
                          (QSPI_IFCONFIG0_DPMENABLE_Disable << QSPI_IFCONFIG0_DPMENABLE_Pos) |
                          (QSPI_IFCONFIG0_PPSIZE_256Bytes << QSPI_IFCONFIG0_PPSIZE_Pos);
    NRF_QSPI->IFCONFIG1 = (1u << QSPI_IFCONFIG1_SCKDELAY_Pos) |
                          (QSPI_IFCONFIG1_DPMEN_Exit << QSPI_IFCONFIG1_DPMEN_Pos) |
                          (QSPI_IFCONFIG1_SPIMODE_MODE0 << QSPI_IFCONFIG1_SPIMODE_Pos) |
                          (1u << QSPI_IFCONFIG1_SCKFREQ_Pos);   // 32 MHz / (1 + 1)
    NRF_QSPI->ENABLE = QSPI_ENABLE_ENABLE_Enabled;
    _on = true;
    if (run(&NRF_QSPI->TASKS_ACTIVATE)) return true;
    end();   // the pins and the enable undone; the next call tries again
    return false;
  }

  // Starts a task and waits for the ready event.
  bool run(volatile uint32_t* task) {
    NRF_QSPI->EVENTS_READY = 0;
    *task = 1;
    for (uint32_t i = 0; i < READY_POLLS; i++)
      if (NRF_QSPI->EVENTS_READY) {
        NRF_QSPI->EVENTS_READY = 0;
        return true;
      }
    return false;
  }

  // Until the status register's write-in-progress bit clears: the read status instruction (0x05) as a custom
  // instruction of one data byte, with IO2 and IO3 held high (write protect and hold off).
  bool idle(uint32_t polls) {
    for (uint32_t i = 0; i < polls; i++) {
      NRF_QSPI->EVENTS_READY = 0;
      NRF_QSPI->CINSTRCONF = (0x05u << QSPI_CINSTRCONF_OPCODE_Pos) |
                             (QSPI_CINSTRCONF_LENGTH_2B << QSPI_CINSTRCONF_LENGTH_Pos) |
                             (1u << QSPI_CINSTRCONF_LIO2_Pos) | (1u << QSPI_CINSTRCONF_LIO3_Pos);
      uint32_t j = 0;
      while (!NRF_QSPI->EVENTS_READY)
        if (++j >= READY_POLLS) return false;
      NRF_QSPI->EVENTS_READY = 0;
      if (!(NRF_QSPI->CINSTRDAT0 & 1u)) return true;
    }
    return false;
  }

  alignas(4) uint8_t _bounce[PROGRAM];
  bool _on = false;
};

// A window of a region: `pages` whole pages from page `first`. The stage is the chip's first MB and the backup its
// second (docs/contract/LORA_UPDATES.md, "The nRF52 apply loader").
class Window : public Ldr::Region {
public:
  Window(Ldr::Region& g, uint32_t first, uint32_t pages) : _g(g), _first(first), _pages(pages) {}
  size_t size() const override { return (size_t)_pages * _g.pageSize(); }
  size_t pageSize() const override { return _g.pageSize(); }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > size() || n > size() - off) return false;
    return _g.read(_first * (uint32_t)_g.pageSize() + off, buf, n);
  }
  bool erasePage(uint32_t page) override { return page < _pages && _g.erasePage(_first + page); }
  bool programPage(uint32_t page, const void* buf) override { return page < _pages && _g.programPage(_first + page, buf); }

private:
  Ldr::Region& _g;
  uint32_t _first, _pages;
};

}  // namespace LdrNrf
