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
// The record is one 4 KB flash page (a Dep::FlashPage), written only by appending: every field below is written once
// between two erases, a word at a time where it can, so a power cut at any point leaves either the old value (erased) or
// the new one. Layout, in bytes:
//      0  header, 48 bytes, written by the running image when it arms:
//         {magic "LDR1", image length, page size, sha256 of the staged image (32), crc32 of the 44 bytes before};
//         bytes 48-63 stay erased
//     64  marks, 16 words: each erased or its own constant (refused, programmed, verified, confirmed, deadline,
//         reverting, reverted); the rest stay erased
//    128  the backup digest, 40 bytes: {sha256 of main's pages as backed up (32), magic "BKUP", crc32 of the 36 before},
//         written once the backup is complete and read back equal to main
//    192  boot words, 8 words: one written by the loader before each trial boot (the first 3 are used)
//    256  three page-progress tables (backup, program, revert) of TABLE_PAGES words each: word i is written once page i
//         of that copy is complete, with a constant that also names its table and index
// The state is derived from which fields are set, never stored on its own, and the page is read fail-closed:
//   - every byte erased: nothing is armed (NONE);
//   - a header that does not check, a word that is neither erased nor its constant, a table with a gap, or fields that
//     no sequence of steps writes (a mark without the one before it): CORRUPT. A torn arm, another firmware's data and a
//     half-erased page all read so. CORRUPT never starts a copy: the loader leaves every region alone and starts main.
//
// A word write is taken to be atomic (the nRF52's flash controller programs 32-bit words); a power cut inside a longer
// write (the header, the digest, a page) leaves it torn. A torn header or digest reads CORRUPT before main has been
// written; a torn page is copied again from the progress table, since every page copy is idempotent until its table word
// is set.
//
// Every page copy is: read the source page into RAM, erase the target page, program it whole in one call, then set the
// progress word. The ragged last page of the new image is padded with 0xFF (the erased value) after the image's length.
// The backup and the revert copy the pages the new image covers, whole, so a revert leaves main byte-identical to what
// it was, including what lay after the old image's end.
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
const size_t TABLE_PAGES = 320;   // the largest image, in pages: 1280 KB at 4 KB pages
const uint32_t TRIAL_BOOTS = 3;   // unconfirmed boots of a new image before the loader reverts it (the ESP32 rule)

const uint32_t REC_MAGIC = 0x3152444Cu;      // "LDR1"
const uint32_t DIGEST_MAGIC = 0x50554B42u;   // "BKUP"
const uint32_t ERASED = 0xFFFFFFFFu;

const uint32_t OFF_HEADER = 0, HEADER_LEN = 48, HEADER_AREA = 64;
const uint32_t OFF_MARKS = 64, MARK_SLOTS = 16;
const uint32_t OFF_DIGEST = 128, DIGEST_LEN = 40, DIGEST_AREA = 64;
const uint32_t OFF_BOOTS = 192, BOOT_SLOTS = 8;
const uint32_t OFF_TABLES = 256;

enum Mark { M_REFUSED = 0, M_PROGRAMMED, M_VERIFIED, M_CONFIRMED, M_DEADLINE, M_REVERTING, M_REVERTED, M_COUNT };
enum Table { T_BACKUP = 0, T_PROGRAM, T_REVERT, T_COUNT };

inline uint32_t markWord(uint32_t m) { return 0x4B4D4C00u | m; }                     // "\0LMK" + index
inline uint32_t bootWord(uint32_t i) { return 0x544F4200u | i; }                     // "\0BOT" + index
inline uint32_t progressWord(uint32_t t, uint32_t i) { return 0x50000000u | (t << 16) | i; }
inline uint32_t tableOff(uint32_t t, uint32_t i) { return OFF_TABLES + (t * TABLE_PAGES + i) * 4; }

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
};

inline bool recWord(Dep::FlashPage& p, uint32_t off, uint32_t* w) { return p.read(off, w, 4); }

inline State corrupt(Record* r) { r->state = CORRUPT; return CORRUPT; }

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
  if (r->pages > TABLE_PAGES) return corrupt(r);
  memcpy(r->sha, h + 12, 32);

  for (uint32_t m = 0; m < MARK_SLOTS; m++) {
    if (!recWord(p, OFF_MARKS + m * 4, &w)) return corrupt(r);
    if (w == ERASED) continue;
    if (m >= M_COUNT || w != markWord(m)) return corrupt(r);
    r->mark[m] = true;
  }

  uint8_t d[DIGEST_AREA];
  if (!p.read(OFF_DIGEST, d, sizeof(d))) return corrupt(r);
  bool d_erased = true;
  for (uint32_t i = 0; i < DIGEST_AREA; i++)
    if (d[i] != 0xFF) d_erased = false;
  if (!d_erased) {
    uint32_t dm, dc;
    memcpy(&dm, d + 32, 4);
    memcpy(&dc, d + 36, 4);
    if (dm != DIGEST_MAGIC || dc != Dep::markerCrc32(d, 36)) return corrupt(r);
    for (uint32_t i = DIGEST_LEN; i < DIGEST_AREA; i++)
      if (d[i] != 0xFF) return corrupt(r);
    r->digest_set = true;
    memcpy(r->digest, d, 32);
  }

  bool ended = false;   // the boot words: a run of set ones, then erased ones
  for (uint32_t i = 0; i < BOOT_SLOTS; i++) {
    if (!recWord(p, OFF_BOOTS + i * 4, &w)) return corrupt(r);
    if (w == ERASED) { ended = true; continue; }
    if (ended || w != bootWord(i) || i >= TRIAL_BOOTS) return corrupt(r);
    r->boots = i + 1;
  }
  for (uint32_t i = OFF_BOOTS + BOOT_SLOTS * 4; i < OFF_TABLES; i += 4) {
    if (!recWord(p, i, &w) || w != ERASED) return corrupt(r);
  }

  for (uint32_t t = 0; t < T_COUNT; t++) {   // each table: a run of set words no longer than the image, then erased
    ended = false;
    for (uint32_t i = 0; i < TABLE_PAGES; i++) {
      if (!recWord(p, tableOff(t, i), &w)) return corrupt(r);
      if (w == ERASED) { ended = true; continue; }
      if (ended || w != progressWord(t, i) || i >= r->pages) return corrupt(r);
      r->done[t] = i + 1;
    }
  }

  // Only the combinations a sequence of steps writes.
  const bool* mk = r->mark;
  const uint32_t n = r->pages;
  const bool later = r->digest_set || r->done[T_PROGRAM] || r->done[T_REVERT] || r->boots || mk[M_PROGRAMMED] ||
                     mk[M_VERIFIED] || mk[M_CONFIRMED] || mk[M_DEADLINE] || mk[M_REVERTING] || mk[M_REVERTED];
  if (mk[M_REFUSED]) {
    if (later) return corrupt(r);
    r->state = REFUSED;
    return REFUSED;
  }
  if (!r->digest_set) {
    if (later) return corrupt(r);
    r->state = r->done[T_BACKUP] == 0 ? ARMED : BACKING_UP;
    return r->state;
  }
  if (r->done[T_BACKUP] != n) return corrupt(r);
  if (mk[M_PROGRAMMED] && r->done[T_PROGRAM] != n) return corrupt(r);
  if (mk[M_VERIFIED] && !mk[M_PROGRAMMED]) return corrupt(r);
  if ((r->boots || mk[M_DEADLINE] || mk[M_CONFIRMED]) && !mk[M_VERIFIED]) return corrupt(r);
  if (mk[M_CONFIRMED] && (mk[M_DEADLINE] || mk[M_REVERTING])) return corrupt(r);
  if (mk[M_REVERTING]) {
    if (mk[M_REVERTED] && r->done[T_REVERT] != n) return corrupt(r);
    r->state = mk[M_REVERTED] ? REVERTED : REVERTING;
    return r->state;
  }
  if (r->done[T_REVERT] || mk[M_REVERTED]) return corrupt(r);
  if (mk[M_CONFIRMED]) r->state = CONFIRMED;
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
inline bool putMark(Dep::FlashPage& p, Mark m) { return putWord(p, OFF_MARKS + m * 4, markWord(m)); }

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
  return putMark(p, M_CONFIRMED) && recordState(p) == CONFIRMED;
}

// The trial's deadline passed unconfirmed: the loader reverts at the next boot.
inline bool signalDeadline(Dep::FlashPage& p) {
  Record r;
  const State s = recordRead(p, &r);
  if (s != TRIAL) return false;
  return r.mark[M_DEADLINE] || putMark(p, M_DEADLINE);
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
// The progress word follows the copy. pad_from: bytes from here on in the page are set to 0xFF (the ragged end).
inline bool copyPage(Region& from, Region& to, uint32_t page, uint32_t ps, uint32_t pad_from, uint8_t* buf,
                     Dep::FlashPage& rec, uint32_t table, bool* source_unreadable) {
  *source_unreadable = false;
  if (!from.read(page * ps, buf, ps)) { *source_unreadable = true; return false; }
  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);
  if (!to.erasePage(page)) return false;
  if (!to.programPage(page, buf)) return false;
  return putWord(rec, tableOff(table, page), progressWord(table, page));
}

// Runs at every reset, before main. Returns once main may start (or must not); every step is recorded first, so a power
// cut anywhere resumes from the record at the next reset.
inline Outcome boot(Dep::FlashPage& rec, Region& stage, Region& backup, Region& main) {
  static uint8_t buf[PAGE_MAX];
  const uint32_t limit = T_COUNT * TABLE_PAGES + 32;   // every step sets a field, so this is never reached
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
        if (!putMark(rec, M_REFUSED)) return {HALT, s};
        continue;
      }
      return {HALT, s};   // the layout changed under an apply already started: touch nothing
    }
    bool unreadable = false;
    switch (s) {
      case ARMED:   // the stage must still be the image that was armed
        if (!shaEquals(stage, r.length, r.sha, buf, ps)) {
          if (!putMark(rec, M_REFUSED)) return {HALT, s};
          continue;
        }
        if (!copyPage(main, backup, 0, ps, ps, buf, rec, T_BACKUP, &unreadable)) return {HALT, s};
        continue;
      case BACKING_UP:
        if (r.done[T_BACKUP] < r.pages) {
          if (!copyPage(main, backup, r.done[T_BACKUP], ps, ps, buf, rec, T_BACKUP, &unreadable)) return {HALT, s};
          continue;
        }
        {   // the backup must read back equal to main before main is written
          uint8_t dig[32];
          const uint32_t n = r.pages * ps;
          if (!regionSha(main, n, dig, buf, ps)) return {HALT, s};
          if (!shaEquals(backup, n, dig, buf, ps)) {
            if (!putMark(rec, M_REFUSED)) return {HALT, s};
            continue;
          }
          uint8_t d[DIGEST_LEN];
          memcpy(d, dig, 32);
          const uint32_t dm = DIGEST_MAGIC;
          memcpy(d + 32, &dm, 4);
          const uint32_t dc = Dep::markerCrc32(d, 36);
          memcpy(d + 36, &dc, 4);
          if (!rec.write(OFF_DIGEST, d, sizeof(d))) return {HALT, s};
        }
        continue;
      case PROGRAMMING:
        if (r.done[T_PROGRAM] < r.pages) {
          const uint32_t pg = r.done[T_PROGRAM];
          const uint32_t pad = r.length - pg * ps;   // > 0; at least ps except on the last page
          if (!copyPage(stage, main, pg, ps, pad, buf, rec, T_PROGRAM, &unreadable)) {
            if (unreadable && putMark(rec, M_REVERTING)) continue;   // main is not yet written past this page
            return {HALT, s};
          }
          continue;
        }
        if (!putMark(rec, M_PROGRAMMED)) return {HALT, s};
        continue;
      case VERIFYING:
        if (!putMark(rec, shaEquals(main, r.length, r.sha, buf, ps) ? M_VERIFIED : M_REVERTING)) return {HALT, s};
        continue;
      case TRIAL:
        if (r.mark[M_DEADLINE] || r.boots >= TRIAL_BOOTS) {
          if (!putMark(rec, M_REVERTING)) return {HALT, s};
          continue;
        }
        if (!putWord(rec, OFF_BOOTS + r.boots * 4, bootWord(r.boots))) return {HALT, s};
        return {BOOT_MAIN, TRIAL};
      case REVERTING:
        if (r.done[T_REVERT] < r.pages) {
          if (!copyPage(backup, main, r.done[T_REVERT], ps, ps, buf, rec, T_REVERT, &unreadable)) return {HALT, s};
          continue;
        }
        if (!shaEquals(main, r.pages * ps, r.digest, buf, ps)) return {HALT, s};
        if (!putMark(rec, M_REVERTED)) return {HALT, s};
        continue;
      default:
        return {HALT, s};
    }
  }
  return {HALT, CORRUPT};
}

}  // namespace Ldr
