#pragma once
// The logic of the nRF52 apply loader (docs/contract/LORA_UPDATES.md section 12): a small permanent program at the base
// of the application region that copies a staged image into the main region, keeps a backup of the running image, boots
// the new image on trial and copies the backup back when it is never confirmed. Header-only and platform-free: the
// native tests drive it through simulated regions and a simulated record page. Not yet in any build.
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
//         reverted; the eighth unused). Try a of mark m holds its own constant, which names m and a.
//    192  the backup digest, 3 tries of 40 bytes: {sha256 of main's pages as backed up (32), magic "BKUP", crc32 of the
//         36 before}, written once the backup is complete and read back equal to main; bytes 312-319 stay erased
//    320  boot words, 16 slots: a log, one entry written by the loader before each trial boot (3 at most)
//    384  three page-progress logs (backup, program, revert) of TABLE_SLOTS words each: entry k says page k of that copy
//         is complete, with a constant that names its table and k
//   4032  erased to the end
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
// Every page copy is: read the source page into RAM, erase the target page, program it whole in one call, then write
// the progress entry. The ragged last page of the new image is padded with 0xFF (the erased value) after the image's
// length. The backup and the revert copy the pages the new image covers, whole, so a revert leaves main byte-identical
// to what it was, including what lay after the old image's end.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "helpers/deployment/DepHmac.h"
#include "helpers/deployment/DepMarkerPage.h"

namespace Ldr {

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

const size_t REC_SIZE = 4096;
const size_t PAGE_MIN = 256;
const size_t PAGE_MAX = 4096;     // the loader's RAM page buffer
const uint32_t MAX_PAGES = 256;   // the largest image, in pages: 1 MB at 4 KB pages, the nRF52840's whole flash
const uint32_t TRIAL_BOOTS = 3;   // unconfirmed boots of a new image before the loader reverts it (the ESP32 rule)

const uint32_t REC_MAGIC = 0x3152444Cu;      // "LDR1"
const uint32_t DIGEST_MAGIC = 0x50554B42u;   // "BKUP"
const uint32_t ERASED = 0xFFFFFFFFu;

enum Mark { M_REFUSED = 0, M_PROGRAMMED, M_VERIFIED, M_CONFIRMED, M_DEADLINE, M_REVERTING, M_REVERTED, M_COUNT };
enum Table { T_BACKUP = 0, T_PROGRAM, T_REVERT, T_COUNT };

const uint32_t OFF_HEADER = 0, HEADER_LEN = 48, HEADER_AREA = 64;
const uint32_t OFF_MARKS = 64, MARK_SLOTS = 8, MARK_TRIES = 4;
const uint32_t OFF_DIGEST = 192, DIGEST_LEN = 40, DIGEST_TRIES = 3, DIGEST_AREA = 128;
const uint32_t OFF_BOOTS = 320, BOOT_SLOTS = 16;
const uint32_t OFF_TABLES = 384, TABLE_SLOTS = 304;
const uint32_t OFF_END = OFF_TABLES + T_COUNT * TABLE_SLOTS * 4;
static_assert(OFF_MARKS + MARK_SLOTS * MARK_TRIES * 4 == OFF_DIGEST, "marks");
static_assert(DIGEST_TRIES * DIGEST_LEN <= DIGEST_AREA && OFF_DIGEST + DIGEST_AREA == OFF_BOOTS, "digest");
static_assert(OFF_BOOTS + BOOT_SLOTS * 4 == OFF_TABLES, "boots");
static_assert(OFF_END <= REC_SIZE && TABLE_SLOTS > MAX_PAGES, "tables");

inline uint32_t markWord(uint32_t m, uint32_t a) { return 0x4B4D0000u | (m << 8) | a; }   // "MK", mark, try
inline uint32_t bootWord(uint32_t k) { return 0x544F4200u | k; }                          // "\0BOT" + entry
inline uint32_t progressWord(uint32_t t, uint32_t k) { return 0x50000000u | (t << 16) | k; }
inline uint32_t markOff(uint32_t m, uint32_t a) { return OFF_MARKS + (m * MARK_TRIES + a) * 4; }
inline uint32_t digestOff(uint32_t a) { return OFF_DIGEST + a * DIGEST_LEN; }
inline uint32_t bootOff(uint32_t j) { return OFF_BOOTS + j * 4; }
inline uint32_t tableOff(uint32_t t, uint32_t j) { return OFF_TABLES + (t * TABLE_SLOTS + j) * 4; }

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
  REVERTED       // main is the old image again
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
  bool mark[M_COUNT];
  // Where each field's next write goes (a try or a slot; -1 when none is left), what holds any word at all (set or
  // torn), and the torn words seen.
  int32_t next_mark[M_COUNT];
  int32_t next_digest;
  int32_t next_boot;
  int32_t next_table[T_COUNT];
  bool touched_mark[M_COUNT];
  bool touched_digest, touched_boots;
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
inline State recordRead(Dep::FlashPage& p, Record* r) {
  memset(r, 0, sizeof(*r));
  r->state = CORRUPT;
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

  for (uint32_t m = 0; m < MARK_SLOTS; m++) {   // each mark: torn tries, at most one set, then erased
    bool set = false, touched = false;
    int32_t next = -1;
    for (uint32_t a = 0; a < MARK_TRIES; a++) {
      if (!recWord(p, markOff(m, a), &w)) return corrupt(r);
      if (w == ERASED) {
        if (next < 0) next = (int32_t)a;
        continue;
      }
      if (next >= 0 || set || m >= M_COUNT) return corrupt(r);
      touched = true;
      if (w == markWord(m, a)) set = true;
      else r->torn++;   // a write a power cut stopped: not set; the next try is written
    }
    if (m < M_COUNT) {
      r->mark[m] = set;
      r->touched_mark[m] = touched;
      r->next_mark[m] = set ? -1 : next;
    }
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
  for (uint32_t i = OFF_END; i < REC_SIZE; i += 4) {
    if (!recWord(p, i, &w) || w != ERASED) return corrupt(r);
  }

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
  if (tm[M_REVERTED] && (!mk[M_REVERTING] || r->done[T_REVERT] != n)) return corrupt(r);
  if (mk[M_REFUSED] && r->digest_set) return corrupt(r);
  if (mk[M_CONFIRMED] && (mk[M_DEADLINE] || mk[M_REVERTING])) return corrupt(r);

  if (mk[M_REFUSED]) r->state = REFUSED;
  else if (!r->digest_set) r->state = r->done[T_BACKUP] == 0 ? ARMED : BACKING_UP;
  else if (mk[M_REVERTING]) r->state = mk[M_REVERTED] ? REVERTED : REVERTING;
  else if (mk[M_CONFIRMED]) r->state = CONFIRMED;
  else if (mk[M_VERIFIED]) r->state = TRIAL;
  else if (mk[M_PROGRAMMED]) r->state = VERIFYING;
  else r->state = PROGRAMMING;
  return r->state;
}

inline State recordState(Dep::FlashPage& p) {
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
inline bool putMark(Dep::FlashPage& p, const Record& r, Mark m) {
  const int32_t a = r.next_mark[m];
  return a >= 0 && putWord(p, markOff(m, (uint32_t)a), markWord(m, (uint32_t)a));
}

// --- The running (main) image's side ---

// Arms an apply of a verified stage: only over an erased record.
inline bool arm(Dep::FlashPage& p, uint32_t length, uint32_t page_size, const uint8_t sha[32]) {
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
inline bool confirm(Dep::FlashPage& p) {
  Record r;
  const State s = recordRead(p, &r);
  if (s == CONFIRMED) return true;
  if (s != TRIAL || r.mark[M_DEADLINE]) return false;
  return putMark(p, r, M_CONFIRMED) && recordState(p) == CONFIRMED;
}

// The trial's deadline passed unconfirmed: the loader reverts at the next boot.
inline bool signalDeadline(Dep::FlashPage& p) {
  Record r;
  const State s = recordRead(p, &r);
  if (s != TRIAL) return false;
  return r.mark[M_DEADLINE] || putMark(p, r, M_DEADLINE);
}

// Ends an apply: after a confirm (and the floor raised), a revert, a refusal, or over a corrupt record.
inline bool clear(Dep::FlashPage& p) { return p.erase() && recordState(p) == NONE; }

// May the security floor rise to the running image's version now: only once the image is confirmed, or when nothing is
// armed (the running image came by USB, or its apply was confirmed and cleared). Never on trial, never over a record it
// cannot read. This only answers; the floor page is the caller's.
inline bool mayFloorRise(Dep::FlashPage& p) {
  const State s = recordState(p);
  return s == CONFIRMED || s == NONE;
}

// --- The loader's side ---

enum Action { BOOT_MAIN, HALT };
struct Outcome {
  Action action;   // HALT: main is not to be started (a copy cannot go on); the next reset tries again
  State state;     // the record's state when the loader stopped
};

// sha256 of a region's first n bytes.
inline bool regionSha(Region& g, uint32_t n, uint8_t out[32], uint8_t* buf, size_t bufsize) {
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
inline bool copyPage(Region& from, Region& to, uint32_t page, uint32_t ps, uint32_t pad_from, uint8_t* buf,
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

// Runs at every reset, before main. Returns once main may start (or must not); every step is recorded first, so a power
// cut anywhere resumes from the record at the next reset.
inline Outcome boot(Dep::FlashPage& rec, Region& stage, Region& backup, Region& main) {
  static uint8_t buf[PAGE_MAX];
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
        return {BOOT_MAIN, s};
      default:
        break;
    }
    const uint32_t ps = r.page_size;
    if (!fits(r, stage, backup, main)) {
      if (s == ARMED) {
        if (!putMark(rec, r, M_REFUSED)) return {HALT, s};
        continue;
      }
      return {HALT, s};   // the layout changed under an apply already started: touch nothing
    }
    bool unreadable = false;
    uint32_t pg, off, word;
    switch (s) {
      case ARMED:   // the stage must still be the image that was armed
      case BACKING_UP:
        if (s == ARMED && !shaEquals(stage, r.length, r.sha, buf, ps)) {
          if (!putMark(rec, r, M_REFUSED)) return {HALT, s};
          continue;
        }
        if (r.done[T_BACKUP] < r.pages) {
          if (!nextPage(r, T_BACKUP, &pg, &off, &word)) {   // every slot torn: main is untouched, so refuse
            if (!putMark(rec, r, M_REFUSED)) return {HALT, s};
            continue;
          }
          if (!copyPage(main, backup, pg, ps, ps, buf, rec, off, word, &unreadable)) return {HALT, s};
          continue;
        }
        {   // the backup must read back equal to main before main is written
          uint8_t dig[32];
          const uint32_t n = r.pages * ps;
          if (!regionSha(main, n, dig, buf, ps)) return {HALT, s};
          if (!shaEquals(backup, n, dig, buf, ps) || r.next_digest < 0) {
            if (!putMark(rec, r, M_REFUSED)) return {HALT, s};
            continue;
          }
          uint8_t d[DIGEST_LEN];
          memcpy(d, dig, 32);
          const uint32_t dm = DIGEST_MAGIC;
          memcpy(d + 32, &dm, 4);
          const uint32_t dc = Dep::markerCrc32(d, 36);
          memcpy(d + 36, &dc, 4);
          if (!rec.write(digestOff((uint32_t)r.next_digest), d, sizeof(d))) return {HALT, s};
        }
        continue;
      case PROGRAMMING:
        if (r.done[T_PROGRAM] < r.pages) {
          if (!nextPage(r, T_PROGRAM, &pg, &off, &word)) {   // every slot torn: the backup is whole, so revert
            if (!putMark(rec, r, M_REVERTING)) return {HALT, s};
            continue;
          }
          const uint32_t pad = r.length - pg * ps;   // > 0; at least ps except on the last page
          if (!copyPage(stage, main, pg, ps, pad, buf, rec, off, word, &unreadable)) {
            if (unreadable && putMark(rec, r, M_REVERTING)) continue;   // main is not yet written past this page
            return {HALT, s};
          }
          continue;
        }
        if (!putMark(rec, r, r.next_mark[M_PROGRAMMED] >= 0 ? M_PROGRAMMED : M_REVERTING)) return {HALT, s};
        continue;
      case VERIFYING: {
        const bool ok = r.next_mark[M_VERIFIED] >= 0 && shaEquals(main, r.length, r.sha, buf, ps);
        if (!putMark(rec, r, ok ? M_VERIFIED : M_REVERTING)) return {HALT, s};
        continue;
      }
      case TRIAL:
        // every boot slot torn: the boots cannot be counted, so the trial ends rather than run on uncounted
        if (r.mark[M_DEADLINE] || r.boots >= TRIAL_BOOTS || r.next_boot < 0) {
          if (!putMark(rec, r, M_REVERTING)) return {HALT, s};
          continue;
        }
        if (!putWord(rec, bootOff((uint32_t)r.next_boot), bootWord(r.boots))) return {HALT, s};
        return {BOOT_MAIN, TRIAL};
      case REVERTING:
        if (r.done[T_REVERT] < r.pages) {
          if (!nextPage(r, T_REVERT, &pg, &off, &word)) return {HALT, s};
          if (!copyPage(backup, main, pg, ps, ps, buf, rec, off, word, &unreadable)) return {HALT, s};
          continue;
        }
        if (!shaEquals(main, r.pages * ps, r.digest, buf, ps)) return {HALT, s};
        if (!putMark(rec, r, M_REVERTED)) return {HALT, s};
        continue;
      default:
        return {HALT, s};
    }
  }
  return {HALT, CORRUPT};
}

}  // namespace Ldr
