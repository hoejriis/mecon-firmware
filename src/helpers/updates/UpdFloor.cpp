#include "UpdFloor.h"
#include "UpdSlot.h"

#if defined(SIM_FREE_HEAP)   // the simulated board: sim_base sets it, no firmware build does
#include "sim_config.h"
#include <errno.h>
#include <stdio.h>
#include <string>

namespace Upd {

static std::string floorPath() {
  std::string d = g_sim.dir;
  while (d.size() > 1 && d.back() == '/') d.pop_back();
  return d + ".floor";   // beside the data directory, so a simulated format leaves it
}

bool floorRead(uint32_t* out) {
  *out = 0;
  if (slotIsLoaderBoard()) return slotLoaderFloorRead(out);   // a floor page, with the loader's holds
  FILE* f = fopen(floorPath().c_str(), "rb");
  if (!f) return errno == ENOENT;   // nothing stored; any other failure is unreadable
  unsigned long v = 0;
  const int n = fscanf(f, "%lu", &v);
  fclose(f);
  if (n != 1) return false;
  *out = (uint32_t)v;
  return true;
}

bool floorSupported() { return true; }

bool floorRaise(uint32_t v) {
  if (slotIsLoaderBoard()) return slotLoaderFloorRaise(v);
  uint32_t cur;
  if (!floorRead(&cur)) return false;
  if (cur >= v) return true;
  FILE* f = fopen(floorPath().c_str(), "wb");
  if (!f) return false;
  fprintf(f, "%lu\n", (unsigned long)v);
  fclose(f);
  return floorRead(&cur) && cur >= v;
}

// The file holds one number and no slots, so nothing in an unreadable one verifies: the compiled version is written, and
// the file's content counts as one torn slot.
FloorRecoverOutcome floorRecover(uint32_t compiled, FloorRecovery* r) {
  *r = FloorRecovery{compiled, false, false, 0, false, 1};
  uint32_t cur;
  if (floorRead(&cur)) { r->torn_slots = 0; return FLOOR_PAGE_READABLE; }
  FILE* f = fopen(floorPath().c_str(), "wb");
  if (!f) return FLOOR_RECOVER_IO;
  const bool wrote = fprintf(f, "%lu\n", (unsigned long)compiled) > 0;
  if (fclose(f) != 0 || !wrote) return FLOOR_RECOVER_IO;
  return floorRead(&cur) && cur >= compiled ? FLOOR_RECOVERED : FLOOR_RECOVER_IO;   // read back
}

}  // namespace Upd

#elif defined(ESP_PLATFORM)
#include <nvs.h>
#include <nvs_flash.h>

namespace Upd {

static const char NS[] = "mecon";
static const char KEY[] = "secfloor";

static esp_err_t openNs(nvs_open_mode_t mode, nvs_handle_t* h) {
  esp_err_t e = nvs_open(NS, mode, h);
  if (e == ESP_ERR_NVS_NOT_INITIALIZED) {   // right after a factory reset's erase, in the same boot
    if (nvs_flash_init() != ESP_OK) return e;
    e = nvs_open(NS, mode, h);
  }
  return e;
}

bool floorRead(uint32_t* out) {
  *out = 0;
  nvs_handle_t h;
  const esp_err_t o = openNs(NVS_READONLY, &h);
  if (o == ESP_ERR_NVS_NOT_FOUND) return true;   // the namespace was never created: nothing stored
  if (o != ESP_OK) return false;
  uint32_t v = 0;
  const esp_err_t e = nvs_get_u32(h, KEY, &v);
  nvs_close(h);
  if (e == ESP_ERR_NVS_NOT_FOUND) return true;
  if (e != ESP_OK) return false;
  *out = v;
  return true;
}

bool floorSupported() { return true; }

bool floorRaise(uint32_t v) {
  uint32_t cur;
  if (!floorRead(&cur)) return false;
  if (cur >= v) return true;
  nvs_handle_t h;
  if (openNs(NVS_READWRITE, &h) != ESP_OK) return false;
  const bool ok = nvs_set_u32(h, KEY, v) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  return ok && floorRead(&cur) && cur >= v;
}

}  // namespace Upd

#elif defined(NRF52_PLATFORM) && defined(MECON_FLOOR_PAGE)
// One flash page named by the env (MECON_FLOOR_PAGE): in the bootloader's preserved app-data region, below the
// provisioned marker's page, and in no file system of that build. Written word by word (src/helpers/NrfFlashWords.h), so a
// raise only clears bits and an erase is only the slot log's own compaction.
#include <flash/flash_nrf5x.h>
#include "UpdFloorPage.h"
#include "helpers/NrfFlashWords.h"
#ifndef NRF_FLASH_WRAP
#error "the floor page is written through NrfFlashWords, which needs nrf52_base's NRF_FLASH_WRAP and its --wrap flags"
#endif

extern "C" uint32_t __etext, __data_start__, __data_end__;

namespace Upd {

namespace {

class NrfFloorPage : public NrfFlash::WordPage {
public:
  NrfFloorPage() : NrfFlash::WordPage((uint32_t)MECON_FLOOR_PAGE) {}
};

// Page-aligned and above the whole firmware image: an image grown into the page would make it code.
bool pageUsable() {
  const uint32_t image_end = (uint32_t)&__etext + ((uint32_t)&__data_end__ - (uint32_t)&__data_start__);
  return ((uint32_t)MECON_FLOOR_PAGE % FLASH_NRF52_PAGE_SIZE) == 0 && image_end <= (uint32_t)MECON_FLOOR_PAGE;
}

}  // namespace

bool floorSupported() { return pageUsable(); }

bool floorRead(uint32_t* out) {
  *out = 0;
  if (!pageUsable()) return false;   // no store: unreadable, so no install passes
  if (slotIsLoaderBoard()) return slotLoaderFloorRead(out);
  NrfFloorPage p;
  return floorPageRead(p, out);
}

bool floorRaise(uint32_t v) {
  if (!pageUsable()) return false;
  if (slotIsLoaderBoard()) return slotLoaderFloorRaise(v);   // only through the loader record
  NrfFloorPage p;
  return floorPageRaise(p, v);
}

FloorRecoverOutcome floorRecover(uint32_t compiled, FloorRecovery* r) {
  if (!pageUsable()) { *r = FloorRecovery{0, false, false, 0, false, 0}; return FLOOR_RECOVER_IO; }   // no store to write
  NrfFloorPage p;
  return floorPageRecover(p, compiled, r);
}

}  // namespace Upd

#elif defined(NRF52_PLATFORM)
// An nRF52 env that names no floor page. It has nowhere to keep a floor, so it reads as unreadable and every install is refused, never taken without one.

namespace Upd {
bool floorSupported() { return false; }
bool floorRead(uint32_t* out) { *out = 0; return false; }
bool floorRaise(uint32_t) { return false; }
}  // namespace Upd

#else

namespace Upd {
bool floorSupported() { return false; }
bool floorRead(uint32_t* out) { *out = 0; return true; }   // not kept here (see UpdFloor.h)
bool floorRaise(uint32_t) { return false; }
}  // namespace Upd

#endif
