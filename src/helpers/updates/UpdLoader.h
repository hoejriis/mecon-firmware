#pragma once
// The logic of the nRF52 apply loader (docs/contract/LORA_UPDATES.md section 12): a small permanent program at the base
// of the application region that copies a staged image into the main region, keeps a backup of the running image, boots
// the new image on trial and copies the backup back when it is never confirmed. Header-only and platform-free: the
// native tests drive it through simulated regions and a simulated record page. The program around it is src/loader/nrf52.
//
// Three regions, each a whole number of equal erase pages:
//   - the stage: the new image, written and verified by the running image before it arms (external flash);
//   - the backup: the running image's pages, copied here before main is written (external flash);
//   - main: the application the loader starts (internal flash, above the loader).
//
// The record is one 4 KB flash page (a Dep::FlashPage), written only by appending: nothing is overwritten between two
// erases. Layout, in bytes:
//      0  header, 48 bytes, written by the running image when it arms:
//         {magic "LDR1", image length, page size, sha256 of the staged image (32), crc32 of the 44 bytes before};
//         bytes 48-63 stay erased
//     64  marks: 8 marks of 4 tries, one word each (refused, programmed, verified, confirmed, deadline, reverting,
//         reverted, cleared). Try a of mark m holds its own constant, which names m and a.
//    192  the backup digest, 3 tries of 40 bytes: {sha256 of main's pages as backed up (32), magic "BKUP", crc32 of the
//         36 before}, written once the backup is complete and read back equal to main; bytes 312-319 stay erased
//    320  boot words, 16 slots: a log, one entry written by the loader before each trial boot (3 at most)
//    384  three page-progress logs (backup, program, revert) of TABLE_SLOTS words each: entry k says page k of that copy
//         is complete, with a constant that names its table and k
//   4032  the halt log, 16 slots: one entry written by the loader each time a step cannot go on (3 at most)
//
// A torn word. A power cut during a word's write can leave it holding any value, on the nRF52 too: the old (erased), the
// new, or something else, including another field's valid constant. Every field is laid out so that such a word reads
// as "that step not done", and the step is redone into the next free slot (programming only clears bits, so a torn word
// cannot be written again to its value; one that reads erased is written again where it is):
//   - a slot has one valid value, fixed by where it is: a mark's try by its mark and try, a log entry by its table and
//     the count of entries before it in that log. A word that is neither erased nor that value is torn, and is skipped.
//     A torn word that happens to equal its own value is the write completed, and the step it records was done before
//     the write began. A torn word that equals another slot's value (the next page's entry, another table's, another
//     mark's) is still only torn where it lies, so it never reads as more progress or another decision;
//   - a log is entries and torn words, then erased slots; a mark is torn tries, then at most one set try, then erased;
//   - a digest try that does not check (magic and crc) is torn: its words are written in order, so one that checks
//     holds the digest whole;
//   - a torn header reads CORRUPT: the arm wrote nothing else, and main is untouched.
// Every step is idempotent until it is recorded: a page copy reads its source again, a comparison or a hash is made
// again, and a boot word torn before main started counts no boot (a power cut came before main ran).
//
// The state is derived from which fields are set, never stored on its own, and the page is read fail-closed:
//   - every byte erased: nothing is armed (NONE);
//   - a header that does not check, data where nothing is written, a slot written after an erased one, more entries
//     than the image or the trial allows, or a field (set or torn) whose step comes after one not yet done: CORRUPT. A
//     torn arm, another firmware's data and a half-erased page all read so. CORRUPT never starts a copy: the loader
//     leaves every region alone and starts main.
// When every slot of a field is torn the step cannot be recorded: before main is written the apply is refused, after it
// the backup is copied back; a mark that cannot be set otherwise (refused, reverting, reverted) halts the loader.
//
// Ending an apply (clear). The running image ends it after a confirm, a revert, a refusal, a halt or over a corrupt
// record, in this order: (1) the cleared mark; (2) the stage's and the backup's first pages erased, so neither checks
// against the record any more; (3) the record page erased. A power cut during that erase can leave any word of the page
// holding anything, including the value it held before. A record whose header checks and whose cleared tries hold any
// word at all reads CLEARING: the loader copies nothing. An erase torn so that the cleared mark is gone but an earlier
// step's words remain cannot copy either: every step that writes main first checks its source against the record (the
// stage's sha256 before programming, the backup's digest before a revert), and step (2) made both fail; a revert that
// finds main already equal to the backup digest is recorded done without a copy. The stage may be written again only
// once the record reads erased (stageFree()).
//
// HALT. A step that cannot go on (a write the flash refuses, an unreadable or changed source, the layout changed under
// an apply, a mark whose tries are all torn) appends an entry to the halt log and stops; the next reset tries again.
// After HALT_TRIES entries (or every halt slot torn) the record reads HALTED, which is terminal: the loader copies
// nothing more and starts main if main is a whole image the record names (untouched, the new image, or the old one as
// backed up), else it stays in the bootloader's USB DFU, unless main is a USB install (below). A halt entry the flash
// refuses ends the retries at once.
//
// A USB install over an apply. The bootloader keeps the record page across a serial DFU and a UF2 (it lies in the pages
// the bootloader reserves for the application's data), so a board halted with a main that is not whole, and recovered
// over USB, still finds the halted record. Where the loader would halt or stay in DFU, it first asks whether main is a
// whole self-described image (selfDescribed(): a descriptor at IMG_DESC_OFF names the image's length, and a trailer at
// that length holds the SHA-256 of the bytes before it) that is neither image the record names. Such a main can only
// have come by USB: every image the loader writes is the stage or the backup, and a mix of the two does not hash to its
// own trailer. The loader then ends the apply in the clear's order and starts main. A USB image equal to one the record
// names takes the halted path as before (it starts, and the running image ends the apply with a hold). The bootloader's
// settings page was not used: a UF2 install records no CRC or size there, and its CRC-16 is too weak to tell a whole
// image from a mix.
//
// The floor. It rises on this path only after a confirm, never on trial (mayFloorRise()). An apply that ends any other
// way leaves an image running that was never confirmed here, and the erased record would then read like a USB install;
// so the running image, before it writes the record to end it, writes a hold naming itself into the floor page
// (Upd::floorPageHold(), UpdFloorPage.h). The hold outlasts every reset, and only a confirm on the loader path or a USB
// install (a running image the hold does not name) ends it.
//
// Every page copy is: read the source page into RAM, erase the target page, program it whole in one call, then write
// the progress entry. The ragged last page of the new image is padded with 0xFF (the erased value) after the image's
// length. The backup and the revert copy the pages the new image covers, whole, so a revert leaves main byte-identical
// to what it was, including what lay after the old image's end.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "helpers/deployment/DepHmac.h"
#include "helpers/deployment/DepMarkerPage.h"
#include "helpers/updates/UpdFloorPage.h"

namespace Ldr {

// The larger steps are kept out of line: inlined into every caller they cost a running image tens of KB.
#define LDR_NOINLINE __attribute__((noinline))

// One copy area of flash in whole erase pages. read() any range inside; erasePage() sets a page to 0xFF; programPage()
// writes one whole erased page from a buffer of pageSize() bytes, in a single call.
class Region {
public:
  virtual ~Region() {}
  virtual size_t size() const = 0;
  virtual size_t pageSize() const = 0;
  virtual bool read(uint32_t off, void* buf, size_t n) = 0;
  virtual bool erasePage(uint32_t page) = 0;
  virtual bool programPage(uint32_t page, const void* buf) = 0;
};

// A window of a region: `pages` whole pages from page `first`. The stage is the QSPI chip's first MB and the backup its
// second (LdrLayout.h), each a window of the one chip.
class Window : public Region {
public:
  Window(Region& g, uint32_t first, uint32_t pages) : _g(g), _first(first), _pages(pages) {}
  size_t size() const override { return (size_t)_pages * _g.pageSize(); }
  size_t pageSize() const override { return _g.pageSize(); }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off > size() || n > size() - off) return false;
    return _g.read(_first * (uint32_t)_g.pageSize() + off, buf, n);
  }
  bool erasePage(uint32_t page) override { return page < _pages && _g.erasePage(_first + page); }
  bool programPage(uint32_t page, const void* buf) override { return page < _pages && _g.programPage(_first + page, buf); }

private:
  Region& _g;
  uint32_t _first, _pages;
};

const size_t REC_SIZE = 4096;
const size_t PAGE_MIN = 256;
const size_t PAGE_MAX = 4096;     // the loader's RAM page buffer
const uint32_t MAX_PAGES = 256;   // the largest image, in pages: 1 MB at 4 KB pages, the nRF52840's whole flash
const uint32_t TRIAL_BOOTS = 3;   // unconfirmed boots of a new image before the loader reverts it (the ESP32 rule)

const uint32_t REC_MAGIC = 0x3152444Cu;      // "LDR1"
// The self-described image (a USB install over an apply): main holds at IMG_DESC_OFF {IMG_MAGIC, length}, and at that
// length a trailer {sha256 of the length bytes before it (32), IMG_END_MAGIC, length, crc32 of the 40 bytes before}.
const uint32_t IMG_DESC_OFF = 0x200;         // after the framework's 512-byte vector table: 16 core vectors, 48 IRQs, 64 reserved
const uint32_t IMG_MAGIC = 0x474D494Du;      // "MIMG"
const uint32_t IMG_END_MAGIC = 0x444E454Du;  // "MEND"
const uint32_t IMG_TRAILER_LEN = 48;
const uint32_t DIGEST_MAGIC = 0x50554B42u;   // "BKUP"
const uint32_t ERASED = 0xFFFFFFFFu;

enum Mark { M_REFUSED = 0, M_PROGRAMMED, M_VERIFIED, M_CONFIRMED, M_DEADLINE, M_REVERTING, M_REVERTED, M_CLEARED, M_COUNT };
enum Table { T_BACKUP = 0, T_PROGRAM, T_REVERT, T_COUNT };

const uint32_t OFF_HEADER = 0, HEADER_LEN = 48, HEADER_AREA = 64;
const uint32_t OFF_MARKS = 64, MARK_SLOTS = 8, MARK_TRIES = 4;
const uint32_t OFF_DIGEST = 192, DIGEST_LEN = 40, DIGEST_TRIES = 3, DIGEST_AREA = 128;
const uint32_t OFF_BOOTS = 320, BOOT_SLOTS = 16;
const uint32_t OFF_TABLES = 384, TABLE_SLOTS = 304;
const uint32_t OFF_END = OFF_TABLES + T_COUNT * TABLE_SLOTS * 4;
const uint32_t OFF_HALTS = OFF_END, HALT_SLOTS = 16;
const uint32_t HALT_TRIES = 3;   // halts counted across resets before the record reads HALTED
static_assert(MARK_SLOTS == M_COUNT, "every mark slot named");
static_assert(OFF_MARKS + MARK_SLOTS * MARK_TRIES * 4 == OFF_DIGEST, "marks");
static_assert(DIGEST_TRIES * DIGEST_LEN <= DIGEST_AREA && OFF_DIGEST + DIGEST_AREA == OFF_BOOTS, "digest");
static_assert(OFF_BOOTS + BOOT_SLOTS * 4 == OFF_TABLES, "boots");
static_assert(OFF_END <= REC_SIZE && TABLE_SLOTS > MAX_PAGES, "tables");
static_assert(OFF_HALTS + HALT_SLOTS * 4 == REC_SIZE, "halts");

inline uint32_t markWord(uint32_t m, uint32_t a) { return 0x4B4D0000u | (m << 8) | a; }   // "MK", mark, try
inline uint32_t bootWord(uint32_t k) { return 0x544F4200u | k; }                          // "\0BOT" + entry
inline uint32_t progressWord(uint32_t t, uint32_t k) { return 0x50000000u | (t << 16) | k; }
inline uint32_t haltWord(uint32_t k) { return 0x544C4800u | k; }                          // "\0HLT" + entry
inline uint32_t markOff(uint32_t m, uint32_t a) { return OFF_MARKS + (m * MARK_TRIES + a) * 4; }
inline uint32_t digestOff(uint32_t a) { return OFF_DIGEST + a * DIGEST_LEN; }
inline uint32_t bootOff(uint32_t j) { return OFF_BOOTS + j * 4; }
inline uint32_t tableOff(uint32_t t, uint32_t j) { return OFF_TABLES + (t * TABLE_SLOTS + j) * 4; }
inline uint32_t haltOff(uint32_t j) { return OFF_HALTS + j * 4; }

enum State {
  NONE,          // nothing armed
  CORRUPT,       // cannot be read: never copies
  REFUSED,       // the stage or the backup did not check; main untouched
  ARMED,         // the stage is to be re-hashed against the record
  BACKING_UP,    // main to backup, page by page
  PROGRAMMING,   // stage to main, page by page
  VERIFYING,     // main's sha256 against the record
  TRIAL,         // the new image runs, counting boots, until it confirms
  CONFIRMED,     // the new image confirmed; it clears the record
  REVERTING,     // backup to main, page by page
  REVERTED,      // main is the old image again
  CLEARING,      // the running image is ending the apply (cleared mark set, the erase not finished): never copies
  HALTED         // a step failed HALT_TRIES times: never copies; main starts if whole, else the bootloader's DFU
};

struct Record {
  State state;
  uint32_t length;      // image bytes
  uint32_t page_size;   // the regions' erase page
  uint32_t pages;       // pages the image covers
  uint8_t sha[32];      // of the staged image's length bytes
  bool digest_set;
  uint8_t digest[32];   // of main's first `pages` pages, as backed up
  uint32_t done[T_COUNT];
  uint32_t boots;
  uint32_t halts;
  bool mark[M_COUNT];
  // Where each field's next write goes (a try or a slot; -1 when none is left), what holds any word at all (set or
  // torn), and the torn words seen.
  int32_t next_mark[M_COUNT];
  int32_t next_digest;
  int32_t next_boot;
  int32_t next_halt;
  int32_t next_table[T_COUNT];
  bool touched_mark[M_COUNT];
  bool touched_digest, touched_boots, touched_halts;
  bool touched_table[T_COUNT];
  uint32_t torn;
};

inline bool recWord(Dep::FlashPage& p, uint32_t off, uint32_t* w) { return p.read(off, w, 4); }

inline State corrupt(Record* r) { r->state = CORRUPT; return CORRUPT; }

// A log: slots written in order, entry k holding base + k. Entries and torn words, then erased slots. A word that is
// neither erased nor the next entry's value is torn: skipped, its step not done. False for what no sequence writes: a
// word after an erased slot, or a word after the most entries the log can hold.
struct Log {
  uint32_t done, torn;
  int32_t next;
  bool touched;
};
inline bool scanLog(Dep::FlashPage& p, uint32_t off, uint32_t slots, uint32_t base, uint32_t most, Log* l) {
  l->done = 0;
  l->torn = 0;
  l->next = -1;
  l->touched = false;
  for (uint32_t j = 0; j < slots; j++) {
    uint32_t w;
    if (!recWord(p, off + j * 4, &w)) return false;
    if (w == ERASED) {
      if (l->next < 0) l->next = (int32_t)j;
      continue;
    }
    if (l->next >= 0 || l->done >= most) return false;
    l->touched = true;
    if (w == base + l->done) l->done++;
    else l->torn++;
  }
  return true;
}

// The record as stored, fail closed.
LDR_NOINLINE inline State recordRead(Dep::FlashPage& p, Record* r) {
  memset(r, 0, sizeof(*r));
  r->state = CORRUPT;
  r->next_mark[M_CLEARED] = -1;
  if (p.size() < REC_SIZE) return corrupt(r);
  uint32_t w;
  bool erased = true;
  for (uint32_t off = 0; off < REC_SIZE; off += 4) {
    if (!recWord(p, off, &w)) return corrupt(r);
    if (w != ERASED) { erased = false; break; }
  }
  if (erased) { r->state = NONE; return NONE; }

  uint8_t h[HEADER_AREA];
  if (!p.read(OFF_HEADER, h, sizeof(h))) return corrupt(r);
  uint32_t hw[3], crc;
  memcpy(hw, h, 12);
  memcpy(&crc, h + 44, 4);
  const uint32_t ps = hw[2];
  if (hw[0] != REC_MAGIC || crc != Dep::markerCrc32(h, 44)) return corrupt(r);   // torn, or not a record
  if (hw[1] == 0 || ps < PAGE_MIN || ps > PAGE_MAX || (ps & (ps - 1))) return corrupt(r);
  for (uint32_t i = HEADER_LEN; i < HEADER_AREA; i++)
    if (h[i] != 0xFF) return corrupt(r);
  r->length = hw[1];
  r->page_size = ps;
  r->pages = (r->length + ps - 1) / ps;
  if (r->pages > MAX_PAGES) return corrupt(r);
  memcpy(r->sha, h + 12, 32);

  // The cleared mark: any word in its tries, set, torn or left by a torn erase, means the apply is being ended. Nothing
  // else of the page is trusted then: a torn erase may have left any mix of the earlier fields.
  for (uint32_t a = 0; a < MARK_TRIES; a++) {
    if (!recWord(p, markOff(M_CLEARED, a), &w)) return corrupt(r);
    if (w != ERASED) r->touched_mark[M_CLEARED] = true;
    else if (r->next_mark[M_CLEARED] < 0) r->next_mark[M_CLEARED] = (int32_t)a;
  }
  if (r->touched_mark[M_CLEARED]) {
    r->mark[M_CLEARED] = true;
    r->state = CLEARING;
    return CLEARING;
  }

  for (uint32_t m = 0; m < M_CLEARED; m++) {   // each mark: torn tries, at most one set, then erased
    bool set = false, touched = false;
    int32_t next = -1;
    for (uint32_t a = 0; a < MARK_TRIES; a++) {
      if (!recWord(p, markOff(m, a), &w)) return corrupt(r);
      if (w == ERASED) {
        if (next < 0) next = (int32_t)a;
        continue;
      }
      if (next >= 0 || set) return corrupt(r);
      touched = true;
      if (w == markWord(m, a)) set = true;
      else r->torn++;   // a write a power cut stopped: not set; the next try is written
    }
    r->mark[m] = set;
    r->touched_mark[m] = touched;
    r->next_mark[m] = set ? -1 : next;
  }

  r->next_digest = -1;
  for (uint32_t a = 0; a < DIGEST_TRIES; a++) {   // torn tries, at most one that checks, then erased
    uint8_t d[DIGEST_LEN];
    if (!p.read(digestOff(a), d, sizeof(d))) return corrupt(r);
    bool d_erased = true;
    for (uint32_t i = 0; i < DIGEST_LEN; i++)
      if (d[i] != 0xFF) d_erased = false;
    if (d_erased) {
      if (r->next_digest < 0) r->next_digest = (int32_t)a;
      continue;
    }
    if (r->next_digest >= 0 || r->digest_set) return corrupt(r);
    r->touched_digest = true;
    uint32_t dm, dc;
    memcpy(&dm, d + 32, 4);
    memcpy(&dc, d + 36, 4);
    if (dm == DIGEST_MAGIC && dc == Dep::markerCrc32(d, 36)) {
      r->digest_set = true;
      memcpy(r->digest, d, 32);
    } else {
      r->torn++;   // the comparison is made again and the digest written into the next try
    }
  }
  if (r->digest_set) r->next_digest = -1;
  for (uint32_t i = OFF_DIGEST + DIGEST_TRIES * DIGEST_LEN; i < OFF_DIGEST + DIGEST_AREA; i += 4) {
    if (!recWord(p, i, &w) || w != ERASED) return corrupt(r);
  }

  Log l;
  if (!scanLog(p, OFF_BOOTS, BOOT_SLOTS, bootWord(0), TRIAL_BOOTS, &l)) return corrupt(r);
  r->boots = l.done;
  r->next_boot = l.next;
  r->touched_boots = l.touched;
  r->torn += l.torn;
  for (uint32_t t = 0; t < T_COUNT; t++) {
    if (!scanLog(p, tableOff(t, 0), TABLE_SLOTS, progressWord(t, 0), r->pages, &l)) return corrupt(r);
    r->done[t] = l.done;
    r->next_table[t] = l.next;
    r->touched_table[t] = l.touched;
    r->torn += l.torn;
  }
  if (!scanLog(p, OFF_HALTS, HALT_SLOTS, haltWord(0), HALT_TRIES, &l)) return corrupt(r);
  r->halts = l.done;
  r->next_halt = l.next;
  r->touched_halts = l.touched;
  r->torn += l.torn;

  // Only what a sequence of steps writes: a field holds a word (set or torn) only once the step before it is done.
  const bool* mk = r->mark;
  const bool* tm = r->touched_mark;
  const uint32_t n = r->pages;
  if (r->touched_digest && r->done[T_BACKUP] != n) return corrupt(r);
  if ((r->touched_table[T_PROGRAM] || tm[M_REVERTING]) && !r->digest_set) return corrupt(r);
  if (tm[M_PROGRAMMED] && r->done[T_PROGRAM] != n) return corrupt(r);
  if (tm[M_VERIFIED] && !mk[M_PROGRAMMED]) return corrupt(r);
  if ((r->touched_boots || tm[M_DEADLINE] || tm[M_CONFIRMED]) && !mk[M_VERIFIED]) return corrupt(r);
  if (r->touched_table[T_REVERT] && !mk[M_REVERTING]) return corrupt(r);
  // reverted needs reverting; a revert that found main already equal to the backup digest copied fewer pages
  if (tm[M_REVERTED] && !mk[M_REVERTING]) return corrupt(r);
  if (mk[M_REFUSED] && r->digest_set) return corrupt(r);
  if (mk[M_CONFIRMED] && (mk[M_DEADLINE] || mk[M_REVERTING])) return corrupt(r);

  if (r->halts >= HALT_TRIES || (r->touched_halts && r->next_halt < 0)) r->state = HALTED;
  else if (mk[M_REFUSED]) r->state = REFUSED;
  else if (!r->digest_set) r->state = r->done[T_BACKUP] == 0 ? ARMED : BACKING_UP;
  else if (mk[M_REVERTING]) r->state = mk[M_REVERTED] ? REVERTED : REVERTING;
  else if (mk[M_CONFIRMED]) r->state = CONFIRMED;
  else if (mk[M_VERIFIED]) r->state = TRIAL;
  else if (mk[M_PROGRAMMED]) r->state = VERIFYING;
  else r->state = PROGRAMMING;
  return r->state;
}

LDR_NOINLINE inline State recordState(Dep::FlashPage& p) {
  Record r;
  return recordRead(p, &r);
}

// One word into an erased slot, read back.
inline bool putWord(Dep::FlashPage& p, uint32_t off, uint32_t v) {
  if (!p.write(off, &v, 4)) return false;
  uint32_t back;
  return recWord(p, off, &back) && back == v;
}
// A mark into its next free try; false when every try is torn.
LDR_NOINLINE inline bool putMark(Dep::FlashPage& p, const Record& r, Mark m) {
  const int32_t a = r.next_mark[m];
  return a >= 0 && putWord(p, markOff(m, (uint32_t)a), markWord(m, (uint32_t)a));
}

// --- The running (main) image's side ---

// Arms an apply of a verified stage: only over an erased record.
LDR_NOINLINE inline bool arm(Dep::FlashPage& p, uint32_t length, uint32_t page_size, const uint8_t sha[32]) {
  if (recordState(p) != NONE) return false;
  uint8_t h[HEADER_LEN];
  const uint32_t w[3] = {REC_MAGIC, length, page_size};
  memcpy(h, w, 12);
  memcpy(h + 12, sha, 32);
  const uint32_t crc = Dep::markerCrc32(h, 44);
  memcpy(h + 44, &crc, 4);
  if (!p.write(OFF_HEADER, h, sizeof(h))) return false;
  return recordState(p) == ARMED;
}

// The new image on trial confirms itself. A trial whose deadline was signalled can no longer confirm.
LDR_NOINLINE inline bool confirm(Dep::FlashPage& p) {
  Record r;
  const State s = recordRead(p, &r);
  if (s == CONFIRMED) return true;
  if (s != TRIAL || r.mark[M_DEADLINE]) return false;
  return putMark(p, r, M_CONFIRMED) && recordState(p) == CONFIRMED;
}

// The confirm as the running image makes it, with the floor page: once the record says confirmed, any hold on the floor
// ends (Upd::floorPageRelease()), so the floor may rise in this boot. Called again over a confirmed record (a power cut
// came between the mark and the release), it writes the release.
LDR_NOINLINE inline bool confirm(Dep::FlashPage& p, Dep::FlashPage& floor) {
  if (!confirm(p)) return false;
  return Upd::floorPageRelease(floor);
}

// The trial's deadline passed unconfirmed: the loader reverts at the next boot.
LDR_NOINLINE inline bool signalDeadline(Dep::FlashPage& p) {
  Record r;
  const State s = recordRead(p, &r);
  if (s != TRIAL) return false;
  return r.mark[M_DEADLINE] || putMark(p, r, M_DEADLINE);
}

// May the running image write the stage area (a new transfer): only once the record reads erased. Any other record,
// one whose clear has begun but whose erase has not finished included, may still name the stage.
inline bool stageFree(Dep::FlashPage& p) { return recordState(p) == NONE; }

// May the security floor rise to the running image's version now: only once the image is confirmed, or when nothing is
// armed (the running image came by USB, or its apply was confirmed and cleared). Never on trial, never over a record it
// cannot read. This only answers; the floor page is the caller's.
LDR_NOINLINE inline bool mayFloorRise(Dep::FlashPage& p) {
  const State s = recordState(p);
  return s == CONFIRMED || s == NONE;
}

// What the running image keeps in RAM for one boot. clear() over any record but a confirmed one holds the floor until
// the next reset: the image running then was never confirmed on the loader path (halted, reverted, refused, corrupt, or
// being cleared, which cannot say whether a confirm came first), and the erased record it leaves would otherwise read
// as a USB install. A record being cleared after a confirm had its floor raised before the cleared mark was written.
// The clear with the floor page (below) also writes a hold there that outlasts the reset.
struct Boot {
  bool floor_held = false;
};

// The floor question the running image asks: the record's answer, unless this boot cleared an unconfirmed apply.
LDR_NOINLINE inline bool mayFloorRise(Dep::FlashPage& p, const Boot& boot) { return !boot.floor_held && mayFloorRise(p); }

// The same question with the floor page: also no while the page holds the floor for the running image, or cannot be
// read, or a hold is on and the image cannot name itself. An image the hold does not name came by USB: yes.
LDR_NOINLINE inline bool mayFloorRise(Dep::FlashPage& p, const Boot& boot, Dep::FlashPage& floor, Upd::SelfImage& self) {
  if (!mayFloorRise(p, boot)) return false;
  bool held = true;
  return Upd::floorPageHeldFor(floor, self, &held) && !held;
}

// What the running image calls at boot and after a confirm: raises the floor to its compiled security version when it
// may. True once the floor is at least `version`; false when it is below and may not rise now, or the raise failed. A
// USB-installed image's raise ends a hold that names another image (Upd::floorPageRaiseAs()).
LDR_NOINLINE inline bool raiseFloor(Dep::FlashPage& p, const Boot& boot, Dep::FlashPage& floor, Upd::SelfImage& self,
                       uint32_t version) {
  if (mayFloorRise(p, boot, floor, self)) return Upd::floorPageRaiseAs(floor, version, self);
  uint32_t now;
  return Upd::floorPageRead(floor, &now) && now >= version;   // held, but nothing to raise
}

// --- The loader's side ---

enum Action {
  BOOT_MAIN,   // start main
  HALT,        // a step cannot go on: counted in the halt log; main is not started, and the next reset tries again
  DFU          // HALTED and main is not a whole image: stay in the bootloader's USB DFU, start nothing
};
struct Outcome {
  Action action;
  State state;     // the record's state when the loader stopped
};

// sha256 of a region's first n bytes.
LDR_NOINLINE inline bool regionSha(Region& g, uint32_t n, uint8_t out[32], uint8_t* buf, size_t bufsize) {
  Dep::Sha256Ctx c;
  Dep::sha256Init(&c);
  for (uint32_t off = 0; off < n;) {
    const uint32_t k = (n - off) < bufsize ? (n - off) : (uint32_t)bufsize;
    if (!g.read(off, buf, k)) return false;
    Dep::sha256Update(&c, buf, k);
    off += k;
  }
  Dep::sha256Finish(&c, out);
  return true;
}

inline bool shaEquals(Region& g, uint32_t n, const uint8_t want[32], uint8_t* buf, size_t bufsize) {
  uint8_t got[32];
  return regionSha(g, n, got, buf, bufsize) && Dep::constTimeEqual(got, want, 32);
}

// Main holds a whole image the record names, so it may start in a halted apply: untouched (main is first written only
// once the backup digest is recorded), the new image, or the old one as backed up.
inline bool mainWhole(const Record& r, Region& main, uint8_t* buf) {
  if (!r.digest_set) return true;
  return shaEquals(main, r.length, r.sha, buf, PAGE_MAX) ||
         shaEquals(main, r.pages * r.page_size, r.digest, buf, PAGE_MAX);
}

// The cheap half of a self-described image, read without hashing: the descriptor names a length inside the region, and
// the trailer at that length checks (magic, the same length, crc32). `t` gets the trailer.
LDR_NOINLINE inline bool describedTrailer(Region& g, uint32_t* len, uint8_t t[IMG_TRAILER_LEN]) {
  uint32_t d[2];
  if (!g.read(IMG_DESC_OFF, d, sizeof(d)) || d[0] != IMG_MAGIC) return false;
  *len = d[1];
  if (*len < IMG_DESC_OFF + sizeof(d) || (*len & 3) || *len > g.size() || g.size() - *len < IMG_TRAILER_LEN)
    return false;
  if (!g.read(*len, t, IMG_TRAILER_LEN)) return false;
  uint32_t tm, tl, tc;
  memcpy(&tm, t + 32, 4);
  memcpy(&tl, t + 36, 4);
  memcpy(&tc, t + 40, 4);
  return tm == IMG_END_MAGIC && tl == *len && tc == Dep::markerCrc32(t, 40);
}

// The region holds a whole self-described image: the trailer checks and the length bytes before it hash to the
// trailer's SHA-256. Erased, garbage, a length past the region's end, a torn trailer or any byte changed: no.
inline bool selfDescribed(Region& g, uint8_t* buf) {
  uint32_t len;
  uint8_t t[IMG_TRAILER_LEN];
  return describedTrailer(g, &len, t) && shaEquals(g, len, t, buf, PAGE_MAX);
}

// A USB install over the apply the record names: main is a whole self-described image and neither image the record
// names. Before the backup digest is recorded main is untouched, whatever it holds, so never then. `not_from`: a revert
// part way, whose restored pages may already hold the old image whole: main's image equal to the one at the start of
// the revert's source is the revert's own work, not a USB install.
LDR_NOINLINE inline bool usbInstalled(const Record& r, Region& main, uint8_t* buf, Region* not_from = nullptr) {
  uint32_t len;
  uint8_t t[IMG_TRAILER_LEN];
  if (!describedTrailer(main, &len, t) || mainWhole(r, main, buf) || !shaEquals(main, len, t, buf, PAGE_MAX))
    return false;
  if (not_from) {
    uint32_t blen;
    uint8_t u[IMG_TRAILER_LEN];
    if (describedTrailer(*not_from, &blen, u) && blen == len && memcmp(u, t, IMG_TRAILER_LEN) == 0 &&
        shaEquals(*not_from, len, t, buf, PAGE_MAX))
      return false;
  }
  return true;
}

// A step that cannot go on: one entry in the halt log, then stop; the next reset tries again. When the entry cannot be
// written the retries end now, as HALTED would end them.
LDR_NOINLINE inline Outcome halt(Dep::FlashPage& rec, const Record& r, State s, Region& main, uint8_t* buf) {
  if (r.next_halt >= 0 && putWord(rec, haltOff((uint32_t)r.next_halt), haltWord(r.halts))) return {HALT, s};
  return {mainWhole(r, main, buf) ? BOOT_MAIN : DFU, HALTED};
}

// Ends an apply, from the running image: after a confirm (and the floor raised), a revert, a refusal, a halt, or over
// a corrupt record; never during a trial, which ends by confirm or revert. The cleared mark first: from then on the
// loader copies nothing. Then the stage's and the backup's first pages are erased, so that an earlier step left by a
// torn erase of the record finds neither source checking. Then the record page is erased. True once it reads erased.
// Over any record but a confirmed one it holds the floor for this boot (Boot).
// The clear's three steps over the record as read (r, in state s); the running image's clear() below, and the loader's
// over a USB install.
LDR_NOINLINE inline bool clearSteps(Dep::FlashPage& p, const Record& r, State s, Region& stage, Region& backup) {
  const int32_t a = r.next_mark[M_CLEARED];   // -1 when already set, or when the header does not check
  if (s != CLEARING && a >= 0 && !putWord(p, markOff(M_CLEARED, (uint32_t)a), markWord(M_CLEARED, (uint32_t)a)))
    return false;
  if (!stage.erasePage(0) || !backup.erasePage(0)) return false;
  return p.erase() && recordState(p) == NONE;
}

LDR_NOINLINE inline bool clear(Dep::FlashPage& p, Region& stage, Region& backup, Boot& boot) {
  Record r;
  const State s = recordRead(p, &r);
  if (s == NONE) return true;
  if (s == TRIAL) return false;
  if (s != CONFIRMED) boot.floor_held = true;   // before anything is written: the hold does not depend on the clear
  return clearSteps(p, r, s, stage, backup);
}

// The clear as the running image makes it, with the floor page. Before the record is written at all: over a confirmed
// record any hold ends (a power cut came between the confirm and its release); over any other the floor page gets a hold
// naming the running image, which holds the floor across resets until a confirm on the loader path or a USB install.
// Until the hold reads back the record is left as it is, and the record itself holds the floor: a power cut while the
// hold is written, or a hold that cannot be written (the page unreadable, the image unable to name itself), never leaves
// an erased record without a hold. The one-boot hold (Boot) is kept as well.
LDR_NOINLINE inline bool clear(Dep::FlashPage& p, Region& stage, Region& backup, Boot& boot, Dep::FlashPage& floor,
                  Upd::SelfImage& self) {
  const State s = recordState(p);
  if (s == NONE) return true;
  if (s == TRIAL) return false;
  if (s == CONFIRMED) {
    if (!Upd::floorPageRelease(floor)) return false;
  } else {
    boot.floor_held = true;
    if (!Upd::floorPageHold(floor, self)) return false;
  }
  return clear(p, stage, backup, boot);
}

// The regions hold the record's image: equal pages, room for every page.
inline bool fits(const Record& r, Region& stage, Region& backup, Region& main) {
  const size_t ps = r.page_size;
  if (stage.pageSize() != ps || backup.pageSize() != ps || main.pageSize() != ps) return false;
  const size_t need = (size_t)r.pages * ps;
  return need <= stage.size() && need <= backup.size() && need <= main.size();
}

// Copies one page: the source is read before the target is erased, so an unreadable source leaves the target alone.
// The progress entry (`word` at `word_off`) follows the copy. pad_from: bytes from here on in the page are set to 0xFF
// (the ragged end).
LDR_NOINLINE inline bool copyPage(Region& from, Region& to, uint32_t page, uint32_t ps, uint32_t pad_from, uint8_t* buf,
                     Dep::FlashPage& rec, uint32_t word_off, uint32_t word, bool* source_unreadable) {
  *source_unreadable = false;
  if (!from.read(page * ps, buf, ps)) { *source_unreadable = true; return false; }
  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);
  if (!to.erasePage(page)) return false;
  if (!to.programPage(page, buf)) return false;
  return putWord(rec, word_off, word);
}

// The next page of table t: its index, and where and what its entry is. False when every slot left is torn.
inline bool nextPage(const Record& r, uint32_t t, uint32_t* page, uint32_t* off, uint32_t* word) {
  if (r.next_table[t] < 0) return false;
  *page = r.done[t];
  *off = tableOff(t, (uint32_t)r.next_table[t]);
  *word = progressWord(t, r.done[t]);
  return true;
}

// The loader ends an apply over a USB install: the clear's steps, then main starts (it is whole).
inline Outcome usbEnd(Dep::FlashPage& rec, const Record& r, State s, Region& stage, Region& backup) {
  clearSteps(rec, r, s, stage, backup);
  return {BOOT_MAIN, recordState(rec)};
}

// The loader's RAM page buffer.
inline uint8_t* pageBuf() {
  static uint8_t buf[PAGE_MAX];
  return buf;
}

// The apply's steps from the record (boot(), below, adds the USB install check).
LDR_NOINLINE inline Outcome applySteps(Dep::FlashPage& rec, Region& stage, Region& backup, Region& main) {
  uint8_t* const buf = pageBuf();
  // Checked once per reset, before the first write this reset makes to main: the source still holds what the record
  // names. A torn erase of the record can leave an earlier step's fields over a stage or backup that has since changed.
  bool stage_checked = false, backup_checked = false, main_checked = false;
  bool usb_checked = false;   // once per reset, before the first write this reset makes to main: no USB install there
  const uint32_t limit = REC_SIZE / 4 + 8;   // every step writes at least one word of the page: never reached
  for (uint32_t step = 0; step < limit; step++) {
    Record r;
    const State s = recordRead(rec, &r);
    switch (s) {
      case NONE:
      case CORRUPT:
      case REFUSED:
      case CONFIRMED:
      case REVERTED:
      case CLEARING:
        return {BOOT_MAIN, s};
      case HALTED:
        return {mainWhole(r, main, buf) ? BOOT_MAIN : DFU, HALTED};
      default:
        break;
    }
    const uint32_t ps = r.page_size;
    if (!fits(r, stage, backup, main)) {
      if (s == ARMED) {
        if (!putMark(rec, r, M_REFUSED)) return halt(rec, r, s, main, buf);
        continue;
      }
      return halt(rec, r, s, main, buf);   // the layout changed under an apply already started: touch nothing
    }
    bool unreadable = false;
    uint32_t pg, off, word;
    switch (s) {
      case ARMED:   // the stage must still be the image that was armed
      case BACKING_UP:
        if (s == ARMED && !shaEquals(stage, r.length, r.sha, buf, ps)) {
          if (!putMark(rec, r, M_REFUSED)) return halt(rec, r, s, main, buf);
          continue;
        }
        if (s == ARMED) stage_checked = true;
        if (r.done[T_BACKUP] < r.pages) {
          if (!nextPage(r, T_BACKUP, &pg, &off, &word)) {   // every slot torn: main is untouched, so refuse
            if (!putMark(rec, r, M_REFUSED)) return halt(rec, r, s, main, buf);
            continue;
          }
          if (!copyPage(main, backup, pg, ps, ps, buf, rec, off, word, &unreadable)) return halt(rec, r, s, main, buf);
          continue;
        }
        {   // the backup must read back equal to main before main is written
          uint8_t dig[32];
          const uint32_t n = r.pages * ps;
          if (!regionSha(main, n, dig, buf, ps)) return halt(rec, r, s, main, buf);
          if (!shaEquals(backup, n, dig, buf, ps) || r.next_digest < 0) {
            if (!putMark(rec, r, M_REFUSED)) return halt(rec, r, s, main, buf);
            continue;
          }
          uint8_t d[DIGEST_LEN];
          memcpy(d, dig, 32);
          const uint32_t dm = DIGEST_MAGIC;
          memcpy(d + 32, &dm, 4);
          const uint32_t dc = Dep::markerCrc32(d, 36);
          memcpy(d + 36, &dc, 4);
          if (!rec.write(digestOff((uint32_t)r.next_digest), d, sizeof(d))) return halt(rec, r, s, main, buf);
        }
        continue;
      case PROGRAMMING:
        if (r.done[T_PROGRAM] < r.pages) {
          if (!usb_checked) {   // a USB install over the apply is never written over
            usb_checked = true;
            if (usbInstalled(r, main, buf)) return usbEnd(rec, r, s, stage, backup);
          }
          if (!stage_checked) {   // the stage must still be the armed image before more of main is written
            stage_checked = true;
            if (!shaEquals(stage, r.length, r.sha, buf, ps)) {
              if (!putMark(rec, r, M_REVERTING)) return halt(rec, r, s, main, buf);
              continue;
            }
          }
          if (!nextPage(r, T_PROGRAM, &pg, &off, &word)) {   // every slot torn: the backup is whole, so revert
            if (!putMark(rec, r, M_REVERTING)) return halt(rec, r, s, main, buf);
            continue;
          }
          const uint32_t pad = r.length - pg * ps;   // > 0; at least ps except on the last page
          if (!copyPage(stage, main, pg, ps, pad, buf, rec, off, word, &unreadable)) {
            if (unreadable && putMark(rec, r, M_REVERTING)) continue;   // main is not yet written past this page
            return halt(rec, r, s, main, buf);
          }
          continue;
        }
        if (!putMark(rec, r, r.next_mark[M_PROGRAMMED] >= 0 ? M_PROGRAMMED : M_REVERTING))
          return halt(rec, r, s, main, buf);
        continue;
      case VERIFYING: {
        const bool ok = r.next_mark[M_VERIFIED] >= 0 && shaEquals(main, r.length, r.sha, buf, ps);
        if (!putMark(rec, r, ok ? M_VERIFIED : M_REVERTING)) return halt(rec, r, s, main, buf);
        main_checked = ok;
        continue;
      }
      case TRIAL:
        // every boot slot torn: the boots cannot be counted, so the trial ends rather than run on uncounted
        if (r.mark[M_DEADLINE] || r.boots >= TRIAL_BOOTS || r.next_boot < 0) {
          if (!putMark(rec, r, M_REVERTING)) return halt(rec, r, s, main, buf);
          continue;
        }
        if (!main_checked && !shaEquals(main, r.length, r.sha, buf, ps)) {   // only the armed image runs on trial
          if (!putMark(rec, r, M_REVERTING)) return halt(rec, r, s, main, buf);
          continue;
        }
        if (!putWord(rec, bootOff((uint32_t)r.next_boot), bootWord(r.boots))) return halt(rec, r, s, main, buf);
        return {BOOT_MAIN, TRIAL};
      case REVERTING:
        if (!backup_checked) {
          backup_checked = true;
          if (shaEquals(main, r.pages * ps, r.digest, buf, ps)) {   // main already holds the old pages: nothing to copy
            if (!putMark(rec, r, M_REVERTED)) return halt(rec, r, s, main, buf);
            continue;
          }
          // the revert's source must hold the old pages before any page of main is erased
          if (!shaEquals(backup, r.pages * ps, r.digest, buf, ps)) return halt(rec, r, s, main, buf);
        }
        if (!usb_checked) {   // a USB install over the apply is never written over, nor taken for the revert's own work
          usb_checked = true;
          if (usbInstalled(r, main, buf, &backup)) return usbEnd(rec, r, s, stage, backup);
        }
        if (r.done[T_REVERT] < r.pages) {
          if (!nextPage(r, T_REVERT, &pg, &off, &word)) return halt(rec, r, s, main, buf);
          if (!copyPage(backup, main, pg, ps, ps, buf, rec, off, word, &unreadable)) return halt(rec, r, s, main, buf);
          continue;
        }
        if (!shaEquals(main, r.pages * ps, r.digest, buf, ps)) return halt(rec, r, s, main, buf);
        if (!putMark(rec, r, M_REVERTED)) return halt(rec, r, s, main, buf);
        continue;
      default:
        return halt(rec, r, s, main, buf);
    }
  }
  return {HALT, CORRUPT};
}

// Runs at every reset, before main. Returns once main may start (or must not); every step is recorded first, so a power
// cut anywhere resumes from the record at the next reset. Where the steps end without starting main (a halt, or DFU),
// and before the steps first write main in a reset (programming, reverting), a USB install over the apply ends it
// instead: the record is cleared in the clear's order (cleared mark, the stage's and the backup's first pages, the
// record page) and main starts. A cut in that clear leaves the record as it was (the next reset clears again), being
// cleared (main starts), or, from a torn erase, any earlier step over spoiled sources; none of them writes main. A clear
// the flash refuses still starts main, which is whole; the running image then ends the record like any other.
inline Outcome boot(Dep::FlashPage& rec, Region& stage, Region& backup, Region& main) {
  const Outcome o = applySteps(rec, stage, backup, main);
  if (o.action == BOOT_MAIN) return o;
  Record r;   // nothing armed, corrupt or being cleared: no digest, so never a USB install (and never reached here)
  const State s = recordRead(rec, &r);
  if (!usbInstalled(r, main, pageBuf())) return o;
  return usbEnd(rec, r, s, stage, backup);
}

}  // namespace Ldr
