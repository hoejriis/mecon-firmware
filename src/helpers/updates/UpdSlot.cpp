#include "UpdSlot.h"
#include "UpdFeatures.h"
#include <string.h>
#include "helpers/MeconVersion.h"
#include "helpers/deployment/DepHmac.h"

#if defined(SIM_FREE_HEAP)   // the simulated board: sim_base sets it, no firmware build does
#include "sim_config.h"
#include <stdio.h>
#include <string>
#include <unistd.h>

namespace Upd {

namespace {

// The slot table: the slot running now, the slot the next boot runs, and the state of the running image, as the ESP32
// bootloader keeps them in its otadata.
enum { ST_VALID = 0, ST_NEW = 1, ST_PENDING = 2 };
struct OtaData { int run, boot, state; };

uint32_t g_size = 0, g_written = 0;
bool g_open = false;

std::string base() {
  std::string d = g_sim.dir;
  while (d.size() > 1 && d.back() == '/') d.pop_back();
  return d;
}
std::string slotPath(int s) { return base() + (s ? ".ota1" : ".ota0"); }

OtaData readOta() {
  OtaData o = {0, 0, ST_VALID};
  FILE* f = fopen((base() + ".otadata").c_str(), "r");
  if (f) {
    if (fscanf(f, "%d %d %d", &o.run, &o.boot, &o.state) != 3 || o.run < 0 || o.run > 1 || o.boot < 0 || o.boot > 1)
      o = {0, 0, ST_VALID};
    fclose(f);
  }
  return o;
}
bool writeOta(const OtaData& o) {
  FILE* f = fopen((base() + ".otadata").c_str(), "w");
  if (!f) return false;
  fprintf(f, "%d %d %d\n", o.run, o.boot, o.state);
  return fclose(f) == 0;
}
int inactive() { return 1 - readOta().run; }

}  // namespace

// As the ESP32 bootloader with app rollback: a new entry boots on trial; a reset while on trial returns to the other slot.
void slotBoot() {
  OtaData o = readOta();
  if (o.state == ST_PENDING) {   // reset before the image was marked valid: back to the previous slot
    o.run = o.boot = 1 - o.run;
    o.state = ST_VALID;
  } else if (o.state == ST_NEW) {
    o.run = o.boot;
    o.state = ST_PENDING;
  } else if (o.boot != o.run) {
    o.run = o.boot;
  }
  writeOta(o);
}

uint32_t slotCapacity() { return 0x640000; }   // the Heltec V4's app partition, so the simulated board answers as one

bool slotOpen(uint32_t size) {
  if (size > slotCapacity()) return false;
  FILE* f = fopen(slotPath(inactive()).c_str(), "wb");
  if (!f) return false;
  fclose(f);
  g_open = true;
  g_size = size;
  g_written = 0;
  return true;
}

// A cut write goes on (UpdSlot.h). The file is the slot: what lies at or past `offset` is what an ESP32 would erase and
// write again, so it is cut off here, and the write appends at `offset`.
bool slotResume(uint32_t size, uint32_t offset) {
  if (size > slotCapacity() || offset > size) return false;
  const std::string path = slotPath(inactive());
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return false;
  const bool long_enough = fseek(f, 0, SEEK_END) == 0 && ftell(f) >= (long)offset;
  fclose(f);
  if (!long_enough || truncate(path.c_str(), (off_t)offset) != 0) return false;
  g_open = true;
  g_size = size;
  g_written = offset;
  return true;
}

bool slotWrite(uint32_t offset, const uint8_t* p, size_t n) {
  if (!g_open || offset != g_written || n > g_size - g_written) return false;
  FILE* f = fopen(slotPath(inactive()).c_str(), "ab");
  if (!f) return false;
  const bool ok = fwrite(p, 1, n, f) == n;
  if (fclose(f) != 0 || !ok) return false;
  g_written += (uint32_t)n;
  return true;
}

bool slotRead(uint32_t offset, uint8_t* p, size_t n) {
  FILE* f = fopen(slotPath(inactive()).c_str(), "rb");
  if (!f) return false;
  const bool ok = fseek(f, (long)offset, SEEK_SET) == 0 && fread(p, 1, n, f) == n;
  fclose(f);
  return ok;
}

// As esp_ota_end, which refuses anything that is not an ESP32 image: the first byte is the image magic, 0xE9.
bool slotFinish() {
  if (!g_open || g_written != g_size || g_size == 0) return false;
  uint8_t magic = 0;
  g_open = false;
  return slotRead(0, &magic, 1) && magic == 0xE9;
}

// A stage board keeps only whole 4 KB pages across a reboot, as the QSPI stage does (its last page collects in RAM).
uint32_t slotKept() { return slotIsStageBoard() ? g_written - g_written % 4096 : g_written; }

void slotAbandon() {
  g_open = false;
  FILE* f = fopen(slotPath(inactive()).c_str(), "wb");   // emptied: no bootable image left
  if (f) fclose(f);
}

bool slotEraseStep() { return false; }   // abandon() already emptied the file

bool slotActivate() {
  OtaData o = readOta();
  o.boot = 1 - o.run;
  o.state = ST_NEW;
  return writeOta(o);
}

uint32_t slotRunning() { return (uint32_t)readOta().run + 1; }
uint32_t slotBooting() { return (uint32_t)readOta().boot + 1; }
uint32_t slotWritten() { return (uint32_t)inactive() + 1; }

// As esp_ota_set_boot_partition with app rollback (ESP-IDF 4.4, esp_rewrite_ota_data): a new otadata entry in state NEW,
// so the named image boots on trial, even one that ran before.
bool slotSetBoot(uint32_t id) {
  if (id != 1 && id != 2) return false;
  OtaData o = readOta();
  if ((int)id - 1 == o.run && o.state == ST_PENDING) return false;
  o.boot = (int)id - 1;
  o.state = ST_NEW;
  return writeOta(o);
}

static bool marker(const char* suffix) {
  FILE* f = fopen((base() + suffix).c_str(), "r");
  if (f) fclose(f);
  return f != nullptr;
}

bool slotIsDfuBoard() {
  static const bool known = marker(".dfu-board");   // read once a boot
  return known;
}

bool slotIsStageBoard() {
  static const bool known = marker(".stage-board");
  return known;
}

void slotEnterDfu() {
  fflush(nullptr);
  exit(76);   // the test plays the bootloader: it installs the image (declares its version) and starts the node again
}

bool runningHash(uint8_t out[32]) {
  if (slotIsDfuBoard()) return false;   // as the nRF52: the image the bootloader wrote is not hashed here
  Dep::Sha256Ctx c;
  Dep::sha256Init(&c);
  FILE* f = fopen(slotPath(readOta().run).c_str(), "rb");
  size_t total = 0;
  if (f) {
    uint8_t buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) { Dep::sha256Update(&c, buf, n); total += n; }
    fclose(f);
  }
  if (!total) {   // the image the node was started with: no file stands for it
    static const char FACTORY[] = "mecon-sim-factory-image";
    Dep::sha256Update(&c, reinterpret_cast<const uint8_t*>(FACTORY), sizeof(FACTORY) - 1);
  }
  Dep::sha256Finish(&c, out);
  return true;
}

RunState runningState() { return readOta().state == ST_PENDING ? RS_PENDING : RS_VALID; }

const char* runningVersion() {
  static bool read = false;
  static char v[48];
  if (!read) {
    read = true;
    v[0] = 0;
    FILE* f = fopen((base() + ".version").c_str(), "r");
    if (f) {
      if (fgets(v, sizeof(v), f)) v[strcspn(v, "\r\n")] = 0;
      fclose(f);
    }
  }
  return v[0] ? v : mecon::versionFull();
}

bool markValid() {
  OtaData o = readOta();
  o.state = ST_VALID;
  return writeOta(o);
}

}  // namespace Upd

#elif defined(ESP_PLATFORM)
#include <esp_image_format.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>

// The Arduino core marks a freshly installed image valid at once unless this says otherwise (esp32-hal-misc.c). The
// update service marks it valid itself, once its start-up checks pass (UPDATES.md section 6, stage 1).
extern "C" bool verifyRollbackLater() { return true; }

namespace Upd {

namespace {

const uint32_t SECTOR = 4096;
esp_ota_handle_t g_h = 0;
const esp_partition_t* g_part = nullptr;
uint32_t g_written = 0, g_erase_at = 0, g_erase_end = 0;
// A resumed write (slotResume) has no esp_ota handle: it writes the partition itself. g_size is the image's; g_next_erase
// is the start of the next sector no write has yet reached (every sector before it is erased or holds image bytes).
#ifdef UPD_LORA
bool g_resumed = false;
uint32_t g_size = 0, g_next_erase = 0;
#endif

}  // namespace

void slotBoot() {}   // the bootloader did it

uint32_t slotCapacity() {
  const esp_partition_t* p = esp_ota_get_next_update_partition(nullptr);
  return p ? p->size : 0;
}

bool slotOpen(uint32_t size) {
  if (g_h) { esp_ota_abort(g_h); g_h = 0; }
#ifdef UPD_LORA
  g_resumed = false;
#endif
  g_part = esp_ota_get_next_update_partition(nullptr);
  if (!g_part || size == 0 || size > g_part->size) return false;
  g_written = 0;
  g_erase_at = g_erase_end = 0;
  // Sequential writes: each sector is erased when the write reaches it, so opening never erases the whole slot at once.
  if (esp_ota_begin(g_part, OTA_WITH_SEQUENTIAL_WRITES, &g_h) != ESP_OK) { g_h = 0; return false; }
  return true;
}

#ifdef UPD_LORA
// A cut write goes on (UpdSlot.h), on the partition itself: esp_ota_begin would erase what is already there. The first
// sector a write reaches is the first one that starts at or after `offset`, so the one holding `offset` is never erased.
bool slotResume(uint32_t size, uint32_t offset) {
  if (g_h) { esp_ota_abort(g_h); g_h = 0; }
  g_resumed = false;
  g_part = esp_ota_get_next_update_partition(nullptr);
  if (!g_part || size == 0 || size > g_part->size || offset > size) return false;
  g_written = offset;
  g_size = size;
  g_erase_at = g_erase_end = 0;
  g_next_erase = slotFirstErase(offset, SECTOR);
  g_resumed = true;
  return true;
}

#else
bool slotResume(uint32_t, uint32_t) { return false; }
#endif

bool slotWrite(uint32_t offset, const uint8_t* p, size_t n) {
#ifdef UPD_LORA
  if (g_resumed) {
    if (!g_part || offset != g_written || n > g_size - g_written) return false;
    while (g_next_erase < offset + n) {   // a sector this write reaches for the first time
      if (g_next_erase >= g_part->size || esp_partition_erase_range(g_part, g_next_erase, SECTOR) != ESP_OK) return false;
      g_next_erase += SECTOR;
    }
    if (esp_partition_write(g_part, offset, p, n) != ESP_OK) return false;
    g_written += (uint32_t)n;
    return true;
  }
#endif
  if (!g_h || offset != g_written) return false;
  if (esp_ota_write(g_h, p, n) != ESP_OK) return false;
  g_written += (uint32_t)n;
  return true;
}

bool slotRead(uint32_t offset, uint8_t* p, size_t n) {
  return g_part && esp_partition_read(g_part, offset, p, n) == ESP_OK;
}

bool slotFinish() {
#ifdef UPD_LORA
  if (g_resumed) {   // no esp_ota handle to end: the image's own format and checksum are checked as esp_ota_end does
    g_resumed = false;
    if (!g_part || g_written != g_size) return false;
    const esp_partition_pos_t pos = {g_part->address, g_part->size};
    esp_image_metadata_t md;
    return esp_image_verify(ESP_IMAGE_VERIFY, &pos, &md) == ESP_OK;
  }
#endif
  if (!g_h) return false;
  const esp_err_t e = esp_ota_end(g_h);   // checks the image's own format and checksum
  g_h = 0;
  return e == ESP_OK;
}

uint32_t slotKept() { return g_written; }

void slotAbandon() {
  if (g_h) { esp_ota_abort(g_h); g_h = 0; }
#ifdef UPD_LORA
  g_resumed = false;
#endif
  if (!g_part) return;
  esp_partition_erase_range(g_part, 0, SECTOR);   // the image header: the slot holds nothing bootable from here on
  g_erase_at = SECTOR;
  g_erase_end = (g_written + SECTOR - 1) / SECTOR * SECTOR;
  if (g_erase_end > g_part->size) g_erase_end = g_part->size;
}

bool slotEraseStep() {
  if (!g_part || g_erase_at >= g_erase_end) return false;
  esp_partition_erase_range(g_part, g_erase_at, SECTOR);
  g_erase_at += SECTOR;
  return g_erase_at < g_erase_end;
}

bool slotActivate() { return g_part && esp_ota_set_boot_partition(g_part) == ESP_OK; }

uint32_t slotRunning() {
  const esp_partition_t* p = esp_ota_get_running_partition();
  return p ? p->address : 0;
}

uint32_t slotBooting() {
  const esp_partition_t* p = esp_ota_get_boot_partition();
  return p ? p->address : 0;
}

uint32_t slotWritten() {
  const esp_partition_t* p = esp_ota_get_next_update_partition(nullptr);
  return p ? p->address : 0;
}

bool slotSetBoot(uint32_t id) {
  if (!id) return false;
  esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  const esp_partition_t* found = nullptr;
  for (; it && !found; it = esp_partition_next(it)) {
    const esp_partition_t* p = esp_partition_get(it);
    if (p->address == id) found = p;
  }
  if (it) esp_partition_iterator_release(it);
  return found && esp_ota_set_boot_partition(found) == ESP_OK;
}

bool runningHash(uint8_t out[32]) {
  const esp_partition_t* run = esp_ota_get_running_partition();
  if (!run) return false;
  const esp_partition_pos_t pos = {run->address, run->size};
  esp_image_metadata_t md;
  if (esp_image_get_metadata(&pos, &md) != ESP_OK || md.image_len == 0 || md.image_len > run->size) return false;
  Dep::Sha256Ctx c;
  Dep::sha256Init(&c);
  static uint8_t buf[1024];
  for (uint32_t at = 0; at < md.image_len; at += sizeof(buf)) {
    const uint32_t n = md.image_len - at < sizeof(buf) ? md.image_len - at : sizeof(buf);
    if (esp_partition_read(run, at, buf, n) != ESP_OK) return false;
    Dep::sha256Update(&c, buf, n);
  }
  Dep::sha256Finish(&c, out);
  return true;
}

RunState runningState() {
  esp_ota_img_states_t st;
  const esp_partition_t* run = esp_ota_get_running_partition();
  if (!run || esp_ota_get_state_partition(run, &st) != ESP_OK) return RS_UNKNOWN;
  return st == ESP_OTA_IMG_PENDING_VERIFY ? RS_PENDING : RS_VALID;
}

bool markValid() { return esp_ota_mark_app_valid_cancel_rollback() == ESP_OK; }

bool slotIsDfuBoard() { return false; }
void slotEnterDfu() {}
bool slotIsStageBoard() { return false; }

const char* runningVersion() { return mecon::versionFull(); }

}  // namespace Upd

#else
// No slot here, or (the Wio Tracker L1 Repeater and Room server, UPD_STAGE_QSPI) a stage that is never activated. The nRF52
// installs through its bootloader (kind bootloader-dfu), which slotEnterDfu() resets into.
#if defined(NRF52_PLATFORM)
#include <Arduino.h>
#endif

namespace Upd {
void slotBoot() {}
#if defined(NRF52_PLATFORM) && defined(UPD_STAGE_QSPI)
}  // namespace Upd
#include "UpdQspi.h"
#include "UpdStage.h"
namespace Upd {
namespace {
const uint32_t STAGE_PAGES = 256;   // the first MB of the chip; the loader's backup takes the second (LORA_UPDATES.md section 12)
QspiRegion g_qspi;
alignas(4) uint8_t g_page[QspiRegion::PAGE];
StageWriter g_stage(g_qspi, 0, STAGE_PAGES, g_page);
}  // namespace
uint32_t slotCapacity() { return g_stage.capacity(); }
bool slotOpen(uint32_t size) { return g_stage.open(size); }
bool slotResume(uint32_t size, uint32_t offset) { return g_stage.resume(size, offset); }
bool slotWrite(uint32_t offset, const uint8_t* p, size_t n) { return g_stage.write(offset, p, n); }
bool slotRead(uint32_t offset, uint8_t* p, size_t n) { return g_stage.read(offset, p, n); }
bool slotFinish() {
  const bool ok = g_stage.finish();   // the ragged last page; the service has already hashed the stage
  g_qspi.end();
  return ok;
}
uint32_t slotKept() { return g_stage.programmed(); }
void slotAbandon() { g_stage.abandon(); }
bool slotEraseStep() {
  const bool more = g_stage.eraseStep();
  if (!more) g_qspi.end();
  return more;
}
bool slotIsStageBoard() { return true; }
#else
uint32_t slotCapacity() { return 0; }
bool slotOpen(uint32_t) { return false; }
bool slotResume(uint32_t, uint32_t) { return false; }
bool slotWrite(uint32_t, const uint8_t*, size_t) { return false; }
bool slotRead(uint32_t, uint8_t*, size_t) { return false; }
bool slotFinish() { return false; }
uint32_t slotKept() { return 0; }
void slotAbandon() {}
bool slotEraseStep() { return false; }
bool slotIsStageBoard() { return false; }   // no stage on this build
#endif
bool slotActivate() { return false; }
uint32_t slotRunning() { return 0; }
uint32_t slotBooting() { return 0; }
uint32_t slotWritten() { return 0; }
bool slotSetBoot(uint32_t) { return false; }
bool runningHash(uint8_t*) { return false; }
RunState runningState() { return RS_UNKNOWN; }
bool markValid() { return false; }
const char* runningVersion() { return mecon::versionFull(); }
#if defined(NRF52_PLATFORM)
bool slotIsDfuBoard() { return true; }
void slotEnterDfu() { enterSerialDfu(); }   // GPREGRET 0x4e, SoftDevice off, reset: the bootloader's USB serial DFU
#else
bool slotIsDfuBoard() { return false; }
void slotEnterDfu() {}
#endif
}  // namespace Upd

#endif
