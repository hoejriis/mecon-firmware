// The QSPI stage region (UpdQspi.h). Built only with UPD_STAGE_QSPI on the nRF52.
#if defined(NRF52_PLATFORM) && defined(UPD_STAGE_QSPI)
#include "UpdQspi.h"
#include <Arduino.h>
#include <nrfx_qspi.h>
#include <string.h>

namespace Upd {

namespace {
const size_t PROGRAM = 256;                 // the chip's program page
alignas(4) uint8_t g_bounce[PROGRAM];       // EasyDMA wants RAM, word-aligned, whole words

// Until the chip's write-in-progress bit clears, within `ms`: a 4 KB erase takes up to about 300 ms on the P25Q16H, a page
// program a few. The peripheral's READY can come once the command is sent, so a program or an erase is only done here.
bool idle(uint32_t ms) {
  const uint32_t t0 = millis();
  for (;;) {
    const nrfx_err_t e = nrfx_qspi_mem_busy_check();
    if (e == NRFX_SUCCESS) return true;
    if (e != NRFX_ERROR_BUSY || (uint32_t)(millis() - t0) >= ms) return false;
    delay(1);
  }
}
}  // namespace

bool QspiRegion::begin() {
  if (_on) return true;
  nrfx_qspi_config_t c;
  memset(&c, 0, sizeof(c));
  c.pins.sck_pin = g_ADigitalPinMap[PIN_QSPI_SCK];
  c.pins.csn_pin = g_ADigitalPinMap[PIN_QSPI_CS];
  c.pins.io0_pin = g_ADigitalPinMap[PIN_QSPI_IO0];
  c.pins.io1_pin = g_ADigitalPinMap[PIN_QSPI_IO1];
  c.pins.io2_pin = g_ADigitalPinMap[PIN_QSPI_IO2];
  c.pins.io3_pin = g_ADigitalPinMap[PIN_QSPI_IO3];
  c.prot_if.readoc = NRF_QSPI_READOC_FASTREAD;
  c.prot_if.writeoc = NRF_QSPI_WRITEOC_PP;
  c.prot_if.addrmode = NRF_QSPI_ADDRMODE_24BIT;
  c.prot_if.dpmconfig = false;
  c.phy_if.sck_freq = NRF_QSPI_FREQ_32MDIV2;   // 16 MHz
  c.phy_if.spi_mode = NRF_QSPI_MODE_0;
  c.phy_if.dpmen = false;
  if (nrfx_qspi_init(&c, nullptr, nullptr) != NRFX_SUCCESS) return false;   // no handler: every call blocks until done
  _on = true;
  return true;
}

void QspiRegion::end() {
  if (!_on) return;
  nrfx_qspi_uninit();
  _on = false;
}

bool QspiRegion::read(uint32_t off, void* buf, size_t n) {
  if (off > SIZE || n > SIZE - off || !begin()) return false;
  uint8_t* out = static_cast<uint8_t*>(buf);
  while (n) {
    const uint32_t start = off & ~3u;                     // whole words around the bytes asked for
    const size_t skip = off - start;
    size_t k = sizeof(g_bounce) - skip;
    if (k > n) k = n;
    const size_t len = (skip + k + 3) & ~(size_t)3;
    if (start + len > SIZE || nrfx_qspi_read(g_bounce, len, start) != NRFX_SUCCESS) return false;
    memcpy(out, g_bounce + skip, k);
    out += k;
    off += (uint32_t)k;
    n -= k;
  }
  return true;
}

bool QspiRegion::erasePage(uint32_t page) {
  if ((page + 1) * PAGE > SIZE || !begin()) return false;
  return nrfx_qspi_erase(NRF_QSPI_ERASE_LEN_4KB, page * PAGE) == NRFX_SUCCESS && idle(1000);
}

bool QspiRegion::programPage(uint32_t page, const void* buf) {
  if ((page + 1) * PAGE > SIZE || !begin()) return false;
  const uint8_t* p = static_cast<const uint8_t*>(buf);
  for (size_t at = 0; at < PAGE; at += PROGRAM) {
    memcpy(g_bounce, p + at, PROGRAM);
    if (nrfx_qspi_write(g_bounce, PROGRAM, page * PAGE + (uint32_t)at) != NRFX_SUCCESS || !idle(50)) return false;
  }
  return true;
}

}  // namespace Upd
#endif
