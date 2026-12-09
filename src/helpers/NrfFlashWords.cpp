// Word-by-word writes to the nRF52's internal flash (NrfFlashWords.h).
#if defined(NRF52_PLATFORM) && defined(NRF_FLASH_WRAP)
#include "NrfFlashWords.h"
#include <Arduino.h>
#include <string.h>
#include <nrf_sdm.h>
#include <nrf_soc.h>
#include <flash/flash_nrf5x.h>
#include "loader/nrf52/LdrFlash.h"

extern "C" {
int __real_flash_nrf5x_write(uint32_t dst, void const* src, uint32_t len);
void __real_flash_nrf5x_flush(void);
bool __real_flash_nrf5x_erase(uint32_t addr);
void __real_flash_nrf5x_event_cb(uint32_t event);
}

namespace {

SemaphoreHandle_t g_lock = nullptr;   // recursive: a core write may flush inside it
SemaphoreHandle_t g_done = nullptr;   // given by the SoC event of a write here
volatile bool g_mine = false;          // a write here is in flight: its event is ours
volatile uint32_t g_orphans = 0;       // writes here that timed out: their late events are ours too
volatile uint32_t g_result = NRF_EVT_FLASH_OPERATION_SUCCESS;

const uint32_t WAIT_MS = 2000;   // a page erase takes about 85 ms; a word, 41 us
const int RETRIES = 20;

bool scheduling() { return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING; }

void makeLocks() {
  if (g_lock) return;
  taskENTER_CRITICAL();
  if (!g_lock) {
    g_lock = xSemaphoreCreateRecursiveMutex();
    g_done = xSemaphoreCreateBinary();
  }
  taskEXIT_CRITICAL();
}

struct Lock {
  bool held = false;
  Lock() {
    if (!scheduling()) return;   // before the scheduler there is one thread and no SoC event task
    makeLocks();
    held = g_lock && xSemaphoreTakeRecursive(g_lock, portMAX_DELAY) == pdTRUE;
  }
  ~Lock() {
    if (held) xSemaphoreGiveRecursive(g_lock);
  }
};

bool softDeviceOn() {
  uint8_t on = 0;
  sd_softdevice_is_enabled(&on);
  return on != 0;
}

// One SoftDevice flash call, waited on through its SoC event. The lock is held, so no core operation is in flight and the
// next flash event is this call's.
template <typename F>
bool sdOp(F start) {
  for (int attempt = 0; attempt < RETRIES; attempt++) {
    xSemaphoreTake(g_done, 0);   // nothing stale
    g_mine = true;
    const uint32_t rc = start();
    if (rc == NRF_SUCCESS) {
      if (xSemaphoreTake(g_done, pdMS_TO_TICKS(WAIT_MS)) != pdTRUE) {
        g_orphans = g_orphans + 1;   // its event may still come: keep it from the core
        g_mine = false;
        return false;
      }
      g_mine = false;
      if (g_result == NRF_EVT_FLASH_OPERATION_SUCCESS) return true;
    } else {
      g_mine = false;
      if (rc != NRF_ERROR_BUSY) return false;
    }
    delay(1);
  }
  return false;
}

}  // namespace

extern "C" {

// The core's flash entry points, each under the lock (InternalFS and ExtraFS reach the flash only through these).
int __wrap_flash_nrf5x_write(uint32_t dst, void const* src, uint32_t len) {
  Lock l;
  return __real_flash_nrf5x_write(dst, src, len);
}
void __wrap_flash_nrf5x_flush(void) {
  Lock l;
  __real_flash_nrf5x_flush();
}
bool __wrap_flash_nrf5x_erase(uint32_t addr) {
  Lock l;
  return __real_flash_nrf5x_erase(addr);
}

// The SoftDevice's flash events, from the Bluefruit SoC task: a write here, or one that timed out, takes its own.
void __wrap_flash_nrf5x_event_cb(uint32_t event) {
  if (g_mine) {
    g_result = event;
    xSemaphoreGive(g_done);
    return;
  }
  if (g_orphans) {
    g_orphans = g_orphans - 1;
    return;
  }
  __real_flash_nrf5x_event_cb(event);
}

}  // extern "C"

namespace NrfFlash {

bool program(uint32_t addr, const void* buf, size_t n) {
  if ((addr & 3u) || (n & 3u)) return false;
  if (n == 0) return true;
  Lock l;
  if (!softDeviceOn()) return LdrNrf::flashWrite(addr, buf, n);
  if (!l.held) return false;
  // sd_flash_write reads its source until the event: a word-aligned copy that outlives the call.
  uint32_t words[64];
  const uint8_t* src = static_cast<const uint8_t*>(buf);
  for (size_t done = 0; done < n;) {
    const size_t chunk = (n - done) < sizeof(words) ? (n - done) : sizeof(words);
    memcpy(words, src + done, chunk);
    uint32_t* dst = reinterpret_cast<uint32_t*>(addr + done);
    if (!sdOp([&] { return sd_flash_write(dst, words, chunk / 4); })) return false;
    done += chunk;
  }
  return memcmp(reinterpret_cast<const void*>(addr), buf, n) == 0;
}

bool erasePage(uint32_t addr) {
  if (addr % PAGE) return false;
  Lock l;
  if (!softDeviceOn()) return LdrNrf::flashErase(addr);
  if (!l.held) return false;
  if (!sdOp([&] { return sd_flash_page_erase(addr / PAGE); })) return false;
  const uint32_t* p = reinterpret_cast<const uint32_t*>(addr);
  for (uint32_t i = 0; i < PAGE / 4; i++)
    if (p[i] != 0xFFFFFFFFu) return false;
  return true;
}

bool WordPage::read(uint32_t off, void* buf, size_t n) {
  if (off > PAGE || n > PAGE - off) return false;
  memcpy(buf, reinterpret_cast<const void*>(_addr + off), n);
  return true;
}

bool WordPage::write(uint32_t off, const void* buf, size_t n) {
  if (off > PAGE || n > PAGE - off) return false;
  return program(_addr + off, buf, n);
}

}  // namespace NrfFlash
#endif
