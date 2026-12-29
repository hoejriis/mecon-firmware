#include "UpdSlot.h"
#include "UpdFeatures.h"
#include <string.h>
#include "helpers/MeconVersion.h"
#include "helpers/deployment/DepHmac.h"

#if defined(SIM_FREE_HEAP)   // the simulated board: sim_base sets it, no firmware build does
#include "sim_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <unistd.h>
#include "UpdLoaderBoard.h"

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

// A loader board ("<dir>.loader-board", UpdLoaderBoard.h): flash as files beside the data directory. A byte past a file's
// end reads erased. The stage is the written slot's file (.ota1, as on a stage board); the backup, main, the record page and
// the floor page have their own. Main and the windows are the Wio Tracker L1's sizes (src/loader/nrf52/LdrLayout.h).
class FileRegion : public Ldr::Region {
public:
  FileRegion(std::string path, size_t size) : _path(path), _size(size) {}
  size_t size() const override { return _size; }
  size_t pageSize() const override { return 4096; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > _size || n > _size - off) return false;
    memset(buf, 0xFF, n);
    FILE* f = fopen(_path.c_str(), "rb");
    if (!f) return true;
    if (fseek(f, (long)off, SEEK_SET) == 0) { size_t got = fread(buf, 1, n, f); (void)got; }
    fclose(f);
    return true;
  }
  bool erasePage(uint32_t page) override {
    uint8_t ff[4096];
    memset(ff, 0xFF, sizeof(ff));
    return put(page, ff);
  }
  bool programPage(uint32_t page, const void* buf) override { return put(page, buf); }

protected:
  bool put(uint32_t page, const void* buf) {
    if ((size_t)(page + 1) * 4096 > _size) return false;
    FILE* f = fopen(_path.c_str(), "r+b");
    if (!f) f = fopen(_path.c_str(), "w+b");
    if (!f) return false;
    // a gap before the page reads erased, as flash would
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long end = ftell(f);
    while (end < (long)page * 4096) { fputc(0xFF, f); end++; }
    const bool ok = fseek(f, (long)page * 4096, SEEK_SET) == 0 && fwrite(buf, 1, 4096, f) == 4096;
    return fclose(f) == 0 && ok;
  }
  std::string _path;
  size_t _size;
};

// One 4 KB page: a write only clears bits, as programming flash does.
class FilePage : public Dep::FlashPage {
public:
  explicit FilePage(std::string path) : _r(path, 4096) {}
  size_t size() const override { return 4096; }
  bool read(uint32_t off, void* buf, size_t n) override { return _r.read(off, buf, n); }
  bool write(uint32_t off, const void* buf, size_t n) override {
    uint8_t page[4096];
    if (off > 4096 || n > 4096 - off || !_r.read(0, page, sizeof(page))) return false;
    const uint8_t* b = static_cast<const uint8_t*>(buf);
    for (size_t i = 0; i < n; i++) page[off + i] &= b[i];
    return _r.programPage(0, page);
  }
  bool erase() override { return _r.erasePage(0); }

private:
  FileRegion _r;
};

struct SimLoader {
  FileRegion stage, backup, main;
  FilePage record, floor;
  LoaderBoard board;
  SimLoader()
      : stage(base() + ".ota1", 256 * 4096), backup(base() + ".ldr-backup", 256 * 4096),
        main(base() + ".ldr-main", 0xEA000 - 0x2C000), record(base() + ".ldr-record"), floor(base() + ".floorpage"),
        board(record, stage, backup, main, floor, Ldr::pageBuf(), Ldr::PAGE_MAX) {}
};

SimLoader* loader() {
  static bool known = false;
  static SimLoader* l = nullptr;
  if (!known) {
    known = true;
    FILE* f = fopen((base() + ".loader-board").c_str(), "r");   // read once a boot
    if (f) {
      fclose(f);
      l = new SimLoader();
    }
  }
  return l;
}

}  // namespace

bool slotIsLoaderBoard() { return loader() != nullptr; }

void slotSettle() {
  if (SimLoader* l = loader()) l->board.settle();
}

bool slotLoaderFloorRead(uint32_t* out) {
  SimLoader* l = loader();
  return l && floorPageRead(l->floor, out);
}

bool slotLoaderFloorRaise(uint32_t v) {
  SimLoader* l = loader();
  return l && l->board.raiseFloor(v);
}

// As the ESP32 bootloader with app rollback: a new entry boots on trial; a reset while on trial returns to the other slot.
// A loader board runs the apply loader instead (UpdLoader.h): a halt resets into it again (the halt log bounds that), and
// DFU leaves the node to the test, as a DFU board's reset into its bootloader does (exit 76).
void slotBoot() {
  if (SimLoader* l = loader()) {
    for (int k = 0; k < 8; k++) {
      const Ldr::Outcome o = Ldr::boot(l->record, l->stage, l->backup, l->main);
      if (o.action == Ldr::BOOT_MAIN) break;
      if (o.action == Ldr::DFU) { fflush(nullptr); exit(76); }
    }
    l->board.refresh();
    return;
  }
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
  if (SimLoader* l = loader()) {
    if (size > l->stage.size() || !l->board.open()) return false;   // a record that is over is ended first
  }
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
  if (SimLoader* l = loader()) return l->board.imageDescribed(l->stage, g_size);   // main for the loader layout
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
  if (SimLoader* l = loader()) return l->board.activate(g_size);
  OtaData o = readOta();
  o.boot = 1 - o.run;
  o.state = ST_NEW;
  return writeOta(o);
}

uint32_t slotRunning() { return loader() ? loader()->board.running() : (uint32_t)readOta().run + 1; }
uint32_t slotBooting() { return loader() ? loader()->board.booting() : (uint32_t)readOta().boot + 1; }
uint32_t slotWritten() { return loader() ? loader()->board.written() : (uint32_t)inactive() + 1; }

// As esp_ota_set_boot_partition with app rollback (ESP-IDF 4.4, esp_rewrite_ota_data): a new otadata entry in state NEW,
// so the named image boots on trial, even one that ran before.
bool slotSetBoot(uint32_t id) {
  if (SimLoader* l = loader()) return l->board.setBoot(id);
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
  static const bool known = marker(".stage-board") || marker(".loader-board");
  return known;
}

void slotEnterDfu() {
  fflush(nullptr);
  exit(76);   // the test plays the bootloader: it installs the image (declares its version) and starts the node again
}

bool applicationHash(uint8_t out[32]) {
  if (SimLoader* l = loader()) {
    if (l->board.runningHash(out)) return true;   // main's self-described image
  }
  Dep::Sha256Ctx c;
  Dep::sha256Init(&c);
  size_t total = 0;
  const std::string slot = loader() ? std::string() : slotPath(readOta().run);   // a loader board's main is not described yet
  const char* files[] = {slot.c_str(), "/proc/self/exe"};   // no slot file: the node's own program is the image it runs
  for (size_t i = 0; i < 2 && !total; i++) {
    FILE* f = *files[i] ? fopen(files[i], "rb") : nullptr;
    if (!f) continue;
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) { Dep::sha256Update(&c, buf, n); total += n; }
    fclose(f);
  }
  Dep::sha256Finish(&c, out);
  return total > 0;
}

bool runningHash(uint8_t out[32]) {
  if (slotIsDfuBoard()) return false;   // as the nRF52: what the manifest names is the package, not the image it holds
  return applicationHash(out);
}

RunState runningState() {
  if (SimLoader* l = loader()) return l->board.pending() ? RS_PENDING : RS_VALID;
  return readOta().state == ST_PENDING ? RS_PENDING : RS_VALID;
}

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
  if (SimLoader* l = loader()) return l->board.confirm();   // the confirm: the loader's trial ends only here
  OtaData o = readOta();
  o.state = ST_VALID;
  return writeOta(o);
}

}  // namespace Upd

#elif defined(ESP_PLATFORM)
#include <esp_image_format.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>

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
  // mbedtls uses the chip's SHA engine: the whole image (about 1.8 MB) hashes in a fraction of the 2.4 s the software
  // SHA-256 took at every boot. Same digest, so the release index's sha256 still matches.
  mbedtls_sha256_context c;
  mbedtls_sha256_init(&c);
  bool ok = mbedtls_sha256_starts(&c, 0) == 0;
  static uint8_t buf[1024];
  for (uint32_t at = 0; ok && at < md.image_len; at += sizeof(buf)) {
    const uint32_t n = md.image_len - at < sizeof(buf) ? md.image_len - at : sizeof(buf);
    ok = esp_partition_read(run, at, buf, n) == ESP_OK && mbedtls_sha256_update(&c, buf, n) == 0;
  }
  ok = ok && mbedtls_sha256_finish(&c, out) == 0;
  mbedtls_sha256_free(&c);
  return ok;
}

bool applicationHash(uint8_t*) { return false; }   // runningHash() is the application's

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
#include "UpdLoaderBoard.h"
extern "C" const uint32_t mecon_img_desc[2];   // src/helpers/MeconImageDesc.cpp, at image start + 0x200
#endif

namespace Upd {
#if defined(NRF52_PLATFORM) && !defined(UPD_LOADER)
namespace {
// The application as it lies in the mapped flash, from its first byte. Read only.
class AppRegion : public Ldr::Region {
public:
  static const uint8_t* base() {
    uint32_t a = reinterpret_cast<uint32_t>(mecon_img_desc);
    __asm__("" : "+r"(a));   // a plain address from here on: the compiler must not hold the reads to the descriptor's 8 bytes
    return reinterpret_cast<const uint8_t*>(a - Ldr::IMG_DESC_OFF);
  }
  size_t size() const override {
    return NRF_FICR->CODEPAGESIZE * NRF_FICR->CODESIZE - reinterpret_cast<uint32_t>(base());
  }
  size_t pageSize() const override { return 4096; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > size() || n > size() - off) return false;
    memcpy(buf, base() + off, n);
    return true;
  }
  bool erasePage(uint32_t) override { return false; }
  bool programPage(uint32_t, const void*) override { return false; }
};
}  // namespace
bool applicationHash(uint8_t out[32]) {
  AppRegion app;
  uint32_t total = 0;
  if (!describedLength(app, &total) || total > app.size()) return false;
  Dep::Sha256Ctx c;
  Dep::sha256Init(&c);
  Dep::sha256Update(&c, AppRegion::base(), total);
  Dep::sha256Finish(&c, out);
  return true;
}
#else
bool applicationHash(uint8_t*) { return false; }
#endif
#if !(defined(NRF52_PLATFORM) && defined(UPD_STAGE_QSPI) && defined(UPD_LOADER))
void slotBoot() {}
#endif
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
uint32_t g_stage_size = 0;   // the image being written: what a loader board arms
}  // namespace
uint32_t slotCapacity() { return g_stage.capacity(); }
#ifdef UPD_LOADER
}  // namespace Upd
#include <flash/flash_nrf5x.h>
#include "UpdLoaderBoard.h"
#include "helpers/NrfFlashWords.h"
#include "loader/nrf52/LdrFlash.h"
#include "loader/nrf52/LdrLayout.h"
namespace Upd {
namespace {
// Main, read only: the loader writes it, the running image never does.
class MainRegion : public Ldr::Region {
public:
  size_t size() const override { return LdrNrf::MAIN_SIZE; }
  size_t pageSize() const override { return 4096; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > size() || n > size() - off) return false;
    return flash_nrf5x_read(buf, LdrNrf::MAIN_BASE + off, n) == (int)n;
  }
  bool erasePage(uint32_t) override { return false; }
  bool programPage(uint32_t, const void*) override { return false; }
};
// The record and the floor page, written word by word (src/helpers/NrfFlashWords.h), as the loader writes them
// (LdrFlash.h): a write only clears bits, which their power-cut handling rests on.
NrfFlash::WordPage g_record(LdrNrf::RECORD_PAGE);
NrfFlash::WordPage g_floor_page((uint32_t)MECON_FLOOR_PAGE);
Ldr::Window g_stage_w(g_qspi, LdrNrf::STAGE_FIRST, LdrNrf::WINDOW_PAGES);
Ldr::Window g_backup_w(g_qspi, LdrNrf::BACKUP_FIRST, LdrNrf::WINDOW_PAGES);
MainRegion g_main;
LoaderBoard g_board(g_record, g_stage_w, g_backup_w, g_main, g_floor_page, g_page, sizeof(g_page));
}  // namespace
bool slotIsLoaderBoard() { return true; }
void slotSettle() {
  g_board.settle();
  g_qspi.end();
}
bool slotLoaderFloorRead(uint32_t* out) { return floorPageRead(g_floor_page, out); }
bool slotLoaderFloorRaise(uint32_t v) {
  const bool ok = g_board.raiseFloor(v);
  g_qspi.end();
  return ok;
}
void slotBoot() { g_board.refresh(); }
bool slotOpen(uint32_t size) {
  if (!g_board.open()) { g_qspi.end(); return false; }   // a record that is over is ended first; never over a trial
  g_stage_size = size;
  return g_stage.open(size);
}
bool slotActivate() {
  const bool ok = g_board.activate(g_stage_size);
  g_qspi.end();
  return ok;
}
uint32_t slotRunning() { return g_board.running(); }
uint32_t slotBooting() { return g_board.booting(); }
uint32_t slotWritten() { return g_board.written(); }
bool slotSetBoot(uint32_t id) {
  const bool ok = g_board.setBoot(id);
  g_qspi.end();
  return ok;
}
bool runningHash(uint8_t out[32]) { return g_board.runningHash(out); }
RunState runningState() { return g_board.pending() ? RS_PENDING : RS_VALID; }
bool markValid() { return g_board.confirm(); }   // the confirm (UpdSlot.h): the loader's trial ends only here
#else
bool slotOpen(uint32_t size) {
  g_stage_size = size;
  return g_stage.open(size);
}
#endif
bool slotResume(uint32_t size, uint32_t offset) {
  g_stage_size = size;
  return g_stage.resume(size, offset);
}
bool slotWrite(uint32_t offset, const uint8_t* p, size_t n) { return g_stage.write(offset, p, n); }
bool slotRead(uint32_t offset, uint8_t* p, size_t n) { return g_stage.read(offset, p, n); }
bool slotFinish() {
  bool ok = g_stage.finish();   // the ragged last page; the service has already hashed the stage
#ifdef UPD_LOADER
  ok = ok && g_board.imageDescribed(g_stage_w, g_stage_size);   // main for the loader layout, trailer and all
#endif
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
#if !(defined(NRF52_PLATFORM) && defined(UPD_STAGE_QSPI) && defined(UPD_LOADER))
bool slotActivate() { return false; }
uint32_t slotRunning() { return 0; }
uint32_t slotBooting() { return 0; }
uint32_t slotWritten() { return 0; }
bool slotSetBoot(uint32_t) { return false; }
bool runningHash(uint8_t*) { return false; }
RunState runningState() { return RS_UNKNOWN; }
bool markValid() { return false; }
#endif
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

#if !defined(SIM_FREE_HEAP) && !(defined(NRF52_PLATFORM) && defined(UPD_LOADER))
// Not a loader board (UpdSlot.h).
namespace Upd {
bool slotIsLoaderBoard() { return false; }
void slotSettle() {}
bool slotLoaderFloorRead(uint32_t*) { return false; }
bool slotLoaderFloorRaise(uint32_t) { return false; }
}  // namespace Upd
#endif
