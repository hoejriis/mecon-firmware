// The nRF52 apply loader as a program, for the Wio Tracker L1 Repeater in the loader layout (docs/contract/LORA_UPDATES.md,
// "The nRF52 apply loader"; the layout in src/helpers/updates/UpdLoaderBoot.h). The stock Adafruit bootloader starts it as
// the application at 0x27000. At every reset it runs the apply's steps (Ldr::boot(), src/helpers/updates/UpdLoader.h)
// against the record page, main in internal flash and the stage and backup in the QSPI flash, then starts main, resets
// after a counted halt, or stays in the bootloader's USB DFU.
//
// Bare metal: no framework, no interrupts, no heap. The bootloader hands over in thread mode with PRIMASK clear and the
// SoftDevice disabled, with the MBR forwarding interrupts to the SoftDevice and the SoftDevice forwarding them to 0x27000
// (sd_softdevice_vector_table_base_set(), as the bootloader's bootloader_app_start() makes it). The loader enables no
// interrupt; a fault or a stray interrupt ends in USB DFU, never in a reset loop.
//
// Flash is written through the NVMC directly (the SoftDevice is disabled, so its flash API is not needed) and the QSPI
// through the QSPI peripheral in single-line SPI (FAST_READ and PP), polled. Every page operation feeds the watchdog the
// main image may have started before a reset (it keeps running through a soft reset), so a long copy is not cut by it.
//
// Linked by boards/apply_loader_s140_v7.ld (8 KB at 0x27000), built by the WioTrackerL1_loader env and joined to the
// main image by bin/mecon_loader.py.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "nrf.h"
#include "nrf_sdm.h"
#include "helpers/updates/UpdLoaderBoot.h"

using namespace LdrBoot;

extern "C" {
extern uint32_t __data_start, __data_end, __data_load, __bss_start, __bss_end, __stack_top;
void Loader_Reset(void);
void Loader_Fault(void);
// No exceptions, no heap: the deleting destructors of the abstract classes name these, and nothing calls them.
void __cxa_pure_virtual(void) { Loader_Fault(); }
}
void operator delete(void*) noexcept {}
void operator delete(void*, size_t) noexcept {}

// --- The watchdog ---

static void feedWdt() {
  if (!NRF_WDT->RUNSTATUS) return;
  const uint32_t en = NRF_WDT->RREN;
  for (uint32_t i = 0; i < 8; i++)
    if (en & (1u << i)) NRF_WDT->RR[i] = WDT_RR_RR_Reload;
}

// --- Internal flash, through the NVMC ---

static void nvmcWait() {
  while (!NRF_NVMC->READY) {}
}
static void nvmcMode(uint32_t mode) {
  NRF_NVMC->CONFIG = mode;
  nvmcWait();
}
static bool nvmcErase(uint32_t addr) {
  feedWdt();
  nvmcMode(NVMC_CONFIG_WEN_Een);
  NRF_NVMC->ERASEPAGE = addr;
  nvmcWait();
  nvmcMode(NVMC_CONFIG_WEN_Ren);
  const uint32_t* p = (const uint32_t*)addr;
  for (uint32_t i = 0; i < FLASH_PAGE / 4; i++)
    if (p[i] != Ldr::ERASED) return false;
  return true;
}
// Words from a buffer of any alignment, read back.
static bool nvmcWrite(uint32_t addr, const void* buf, size_t n) {
  feedWdt();
  const uint8_t* b = (const uint8_t*)buf;
  nvmcMode(NVMC_CONFIG_WEN_Wen);
  for (size_t i = 0; i < n; i += 4) {
    uint32_t w;
    memcpy(&w, b + i, 4);
    *(volatile uint32_t*)(addr + i) = w;
    nvmcWait();
  }
  nvmcMode(NVMC_CONFIG_WEN_Ren);
  return memcmp((const void*)addr, buf, n) == 0;
}

// Main: internal flash from MAIN_START, in 4 KB pages.
class InternalRegion : public Ldr::Region {
public:
  InternalRegion(uint32_t base, uint32_t size) : base_(base), size_(size) {}
  size_t size() const override { return size_; }
  size_t pageSize() const override { return FLASH_PAGE; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > size_ || n > size_ - off) return false;
    memcpy(buf, (const void*)(base_ + off), n);
    return true;
  }
  bool erasePage(uint32_t page) override {
    return page < size_ / FLASH_PAGE && nvmcErase(base_ + page * FLASH_PAGE);
  }
  bool programPage(uint32_t page, const void* buf) override {
    return page < size_ / FLASH_PAGE && nvmcWrite(base_ + page * FLASH_PAGE, buf, FLASH_PAGE);
  }

private:
  uint32_t base_, size_;
};

// The record: one internal page.
class InternalPage : public Dep::FlashPage {
public:
  explicit InternalPage(uint32_t addr) : addr_(addr) {}
  size_t size() const override { return FLASH_PAGE; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > FLASH_PAGE || n > FLASH_PAGE - off) return false;
    memcpy(buf, (const void*)(addr_ + off), n);
    return true;
  }
  bool write(uint32_t off, const void* buf, size_t n) override {
    if ((off & 3) || (n & 3) || off > FLASH_PAGE || n > FLASH_PAGE - off) return false;
    return nvmcWrite(addr_ + off, buf, n);
  }
  bool erase() override { return nvmcErase(addr_); }

private:
  uint32_t addr_;
};

// --- The QSPI flash (P25Q16H on the Wio Tracker L1), single-line SPI, polled ---

// Physical pins, from variants/wio-tracker-l1/variant.cpp's pin map (Arduino pins 19-24).
const uint32_t QSPI_PIN_SCK = 21, QSPI_PIN_CSN = 25, QSPI_PIN_IO0 = 20, QSPI_PIN_IO1 = 24, QSPI_PIN_IO2 = 22,
               QSPI_PIN_IO3 = 23;
const uint32_t QSPI_SPIN = 4000000;   // polls of a READY event or WIP before a command counts as failed

enum QspiState { Q_OFF, Q_ON, Q_FAILED };
static QspiState g_qspi = Q_OFF;

static bool qspiReady() {
  for (uint32_t i = 0; i < QSPI_SPIN; i++)
    if (NRF_QSPI->EVENTS_READY) return true;
  return false;
}
// A custom instruction: opcode, then `len` - 1 bytes of CINSTRDAT0 out (and in). IO2 and IO3 held high (WP#, HOLD#
// inactive). Returns the first data byte read, or -1.
static int qspiCmd(uint8_t opcode, uint32_t len, uint32_t out = 0) {
  NRF_QSPI->CINSTRDAT0 = out;
  NRF_QSPI->EVENTS_READY = 0;
  NRF_QSPI->CINSTRCONF = ((uint32_t)opcode << QSPI_CINSTRCONF_OPCODE_Pos) | (len << QSPI_CINSTRCONF_LENGTH_Pos) |
                         QSPI_CINSTRCONF_LIO2_Msk | QSPI_CINSTRCONF_LIO3_Msk;
  if (!qspiReady()) return -1;
  return (int)(NRF_QSPI->CINSTRDAT0 & 0xFF);
}
// Waits until the chip's write-in-progress bit clears (status register, opcode 0x05).
static bool qspiIdle() {
  for (uint32_t i = 0; i < QSPI_SPIN; i++) {
    feedWdt();
    const int s = qspiCmd(0x05, 2);
    if (s < 0) return false;
    if (!(s & 1)) return true;
  }
  return false;
}
static bool qspiTask(volatile uint32_t* task) {
  NRF_QSPI->EVENTS_READY = 0;
  *task = 1;
  return qspiReady() && qspiIdle();
}

static bool qspiStart() {
  if (g_qspi != Q_OFF) return g_qspi == Q_ON;
  g_qspi = Q_FAILED;
  NRF_QSPI->PSEL.SCK = QSPI_PIN_SCK;
  NRF_QSPI->PSEL.CSN = QSPI_PIN_CSN;
  NRF_QSPI->PSEL.IO0 = QSPI_PIN_IO0;
  NRF_QSPI->PSEL.IO1 = QSPI_PIN_IO1;
  NRF_QSPI->PSEL.IO2 = QSPI_PIN_IO2;
  NRF_QSPI->PSEL.IO3 = QSPI_PIN_IO3;
  NRF_QSPI->XIPOFFSET = 0;
  NRF_QSPI->IFCONFIG0 = (QSPI_IFCONFIG0_READOC_FASTREAD << QSPI_IFCONFIG0_READOC_Pos) |
                        (QSPI_IFCONFIG0_WRITEOC_PP << QSPI_IFCONFIG0_WRITEOC_Pos) |
                        (QSPI_IFCONFIG0_ADDRMODE_24BIT << QSPI_IFCONFIG0_ADDRMODE_Pos) |
                        (QSPI_IFCONFIG0_PPSIZE_256Bytes << QSPI_IFCONFIG0_PPSIZE_Pos);
  // 32 MHz / (3 + 1) = 8 MHz, SPI mode 0, the reset value's SCK delay
  NRF_QSPI->IFCONFIG1 = (3u << QSPI_IFCONFIG1_SCKFREQ_Pos) | (1u << QSPI_IFCONFIG1_SCKDELAY_Pos);
  NRF_QSPI->ENABLE = QSPI_ENABLE_ENABLE_Enabled;
  NRF_QSPI->EVENTS_READY = 0;
  NRF_QSPI->TASKS_ACTIVATE = 1;
  if (!qspiReady()) return false;
  if (qspiCmd(0xAB, 1) < 0) return false;   // release from deep power-down, in case the main image left it there
  for (volatile uint32_t i = 0; i < 2000; i++) {}   // tRES1 (a few microseconds)
  const int maker = qspiCmd(0x9F, 2);           // JEDEC ID: the first byte, the manufacturer
  if (maker <= 0 || maker == 0xFF) return false;   // no chip answering
  if (!qspiIdle()) return false;
  g_qspi = Q_ON;
  return true;
}

// Leaves the QSPI peripheral as the main image expects to find it: disabled, its pins released.
static void qspiStop() {
  if (g_qspi == Q_OFF) return;
  NRF_QSPI->EVENTS_READY = 0;
  NRF_QSPI->TASKS_DEACTIVATE = 1;
  *(volatile uint32_t*)0x40029054ul = 1ul;   // nRF52840 anomaly 122, as nrfx_qspi_uninit() applies it
  NRF_QSPI->ENABLE = QSPI_ENABLE_ENABLE_Disabled;
  NRF_QSPI->EVENTS_READY = 0;
  NRF_QSPI->PSEL.SCK = NRF_QSPI->PSEL.CSN = NRF_QSPI->PSEL.IO0 = NRF_QSPI->PSEL.IO1 = NRF_QSPI->PSEL.IO2 =
      NRF_QSPI->PSEL.IO3 = 0xFFFFFFFFu;
  g_qspi = Q_OFF;
}

// One area of the QSPI flash, in 4 KB sectors. EasyDMA moves whole words between RAM and the chip; a read of any other
// shape goes through a small aligned buffer.
class QspiRegion : public Ldr::Region {
public:
  QspiRegion(uint32_t base, uint32_t size) : base_(base), size_(size) {}
  size_t size() const override { return size_; }
  size_t pageSize() const override { return FLASH_PAGE; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > size_ || n > size_ - off || !qspiStart()) return false;
    uint8_t* out = (uint8_t*)buf;
    if (!((off | n | (uint32_t)(uintptr_t)out) & 3)) return dmaRead(base_ + off, out, n);
    static uint32_t bounce[16];
    while (n) {
      const uint32_t at = (base_ + off) & ~3u, skip = (base_ + off) - at;
      size_t k = sizeof(bounce) - skip;
      if (k > n) k = n;
      if (!dmaRead(at, bounce, sizeof(bounce))) return false;
      memcpy(out, (const uint8_t*)bounce + skip, k);
      out += k;
      off += k;
      n -= k;
    }
    return true;
  }
  bool erasePage(uint32_t page) override {
    if (page >= size_ / FLASH_PAGE || !qspiStart() || !wren()) return false;
    feedWdt();
    NRF_QSPI->ERASE.PTR = base_ + page * FLASH_PAGE;
    NRF_QSPI->ERASE.LEN = QSPI_ERASE_LEN_LEN_4KB;
    return qspiTask(&NRF_QSPI->TASKS_ERASESTART) && readsErased(base_ + page * FLASH_PAGE);
  }
  // One whole sector, in 256-byte program pages (each through a word-aligned RAM copy, as EasyDMA needs), read back.
  bool programPage(uint32_t page, const void* buf) override {
    if (page >= size_ / FLASH_PAGE || !qspiStart()) return false;
    const uint32_t at = base_ + page * FLASH_PAGE;
    const uint8_t* b = (const uint8_t*)buf;
    static uint32_t chunk[64];
    for (uint32_t i = 0; i < FLASH_PAGE; i += sizeof(chunk)) {
      if (!wren()) return false;
      feedWdt();
      memcpy(chunk, b + i, sizeof(chunk));
      NRF_QSPI->WRITE.SRC = (uint32_t)(uintptr_t)chunk;
      NRF_QSPI->WRITE.DST = at + i;
      NRF_QSPI->WRITE.CNT = sizeof(chunk);
      if (!qspiTask(&NRF_QSPI->TASKS_WRITESTART)) return false;
    }
    return matches(at, b);
  }

private:
  static bool wren() { return qspiCmd(0x06, 1) >= 0; }   // write enable, before every erase and program
  static bool dmaRead(uint32_t at, void* dst, size_t n) {
    feedWdt();
    NRF_QSPI->READ.SRC = at;
    NRF_QSPI->READ.DST = (uint32_t)(uintptr_t)dst;
    NRF_QSPI->READ.CNT = n;
    NRF_QSPI->EVENTS_READY = 0;
    NRF_QSPI->TASKS_READSTART = 1;
    return qspiReady();
  }
  static bool readsErased(uint32_t at) {
    static uint32_t chunk[16];
    for (uint32_t i = 0; i < FLASH_PAGE; i += sizeof(chunk)) {
      if (!dmaRead(at + i, chunk, sizeof(chunk))) return false;
      for (uint32_t w : chunk)
        if (w != Ldr::ERASED) return false;
    }
    return true;
  }
  static bool matches(uint32_t at, const uint8_t* want) {
    static uint32_t chunk[16];
    for (uint32_t i = 0; i < FLASH_PAGE; i += sizeof(chunk)) {
      if (!dmaRead(at + i, chunk, sizeof(chunk)) || memcmp(chunk, want + i, sizeof(chunk))) return false;
    }
    return true;
  }
  uint32_t base_, size_;
};

// --- Leaving the loader ---

static void enterDfu() __attribute__((noreturn));
static void enterDfu() {
  NRF_POWER->GPREGRET = DFU_MAGIC_UF2_RESET;
  NVIC_SystemReset();
}

// Interrupts forwarded by the SoftDevice now go to main's vector table; then main starts on its own stack pointer, in
// thread mode, as the bootloader's bootloader_util_reset() starts an application.
static void jumpMain() __attribute__((noreturn));
static void jumpMain() {
  if (sd_softdevice_vector_table_base_set(MAIN_START) != NRF_SUCCESS) enterDfu();
  const uint32_t sp = ((const uint32_t*)MAIN_START)[0];
  const uint32_t pc = ((const uint32_t*)MAIN_START)[1];
  __asm volatile(
      "msr msp, %0\n"
      "bx %1\n"
      :
      : "r"(sp), "r"(pc));
  __builtin_unreachable();
}

static void loaderMain() __attribute__((noreturn));
static void loaderMain() {
  feedWdt();
  InternalPage rec(RECORD_PAGE);
  InternalRegion main(MAIN_START, MAIN_SIZE);
  QspiRegion stage(STAGE_START, STAGE_SIZE), backup(BACKUP_START, BACKUP_SIZE);
  const Ldr::Outcome o = Ldr::boot(rec, stage, backup, main);
  qspiStop();
  nvmcMode(NVMC_CONFIG_WEN_Ren);
  const uint32_t* v = (const uint32_t*)MAIN_START;
  switch (hwAction(o, vectorsStartable(v[0], v[1]))) {
    case JUMP_MAIN:
      jumpMain();
    case RESET:
      NVIC_SystemReset();
    default:
      enterDfu();
  }
}

// --- Startup ---

extern "C" void Loader_Reset(void) {
  for (uint32_t *s = &__data_load, *d = &__data_start; d < &__data_end;) *d++ = *s++;
  for (uint32_t* d = &__bss_start; d < &__bss_end;) *d++ = 0;
  loaderMain();
}

// A fault, or an interrupt the loader never enables: USB DFU, so that a fault in the loader can never loop on power.
extern "C" void Loader_Fault(void) { enterDfu(); }

// 16 core vectors and the nRF52840's 48 interrupts. The SoftDevice forwards every interrupt here until jumpMain().
typedef void (*Vector)(void);
extern "C" __attribute__((section(".loader_vectors"), used)) const Vector loader_vectors[16 + 48] = {
    (Vector)&__stack_top, Loader_Reset,
#define F8 Loader_Fault, Loader_Fault, Loader_Fault, Loader_Fault, Loader_Fault, Loader_Fault, Loader_Fault, Loader_Fault
    Loader_Fault, Loader_Fault, Loader_Fault, Loader_Fault, Loader_Fault, Loader_Fault, F8, F8, F8, F8, F8, F8, F8,
#undef F8
};
