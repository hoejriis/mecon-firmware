#pragma once
// The Wio Tracker L1's 2 MB QSPI flash (a PUYA P25Q16H) as the loader's Region (UpdLoader.h): the stage of the nRF52 apply
// path (docs/contract/LORA_UPDATES.md section 8). Built only with UPD_STAGE_QSPI, on the Repeater and Room server, whose
// QSPI flash holds nothing else (the Companion's holds its data, and it has no LoRa updates).
//
// The driver is nrfx_qspi in blocking mode, single-line fast read and page program at 16 MHz, 24-bit addresses, as the
// Companion's flash library starts it. Each erase and program waits for the chip's write-in-progress bit to clear, within
// a bound. It is started on first use and stopped by end(), so an idle Repeater does not keep it powered.
//
// nrfx_qspi moves data by EasyDMA: RAM buffers, word-aligned, lengths and flash addresses in whole words. read() takes any
// offset and length through a small aligned buffer; programPage() copies the page through it in 256-byte program pages.
#include <stddef.h>
#include <stdint.h>
#include "UpdLoader.h"

namespace Upd {

class QspiRegion : public Ldr::Region {
public:
  static const size_t PAGE = 4096;                 // the chip's sector: the smallest erase
  static const size_t SIZE = 2u * 1024u * 1024u;   // the whole chip

  size_t size() const override { return SIZE; }
  size_t pageSize() const override { return PAGE; }
  bool read(uint32_t off, void* buf, size_t n) override;
  bool erasePage(uint32_t page) override;
  bool programPage(uint32_t page, const void* buf) override;

  void end();   // stops the peripheral; the next call starts it again

private:
  bool begin();
  bool _on = false;
};

}  // namespace Upd
