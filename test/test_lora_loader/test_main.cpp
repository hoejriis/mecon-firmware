// The nRF52 apply loader's logic (src/helpers/updates/UpdLoader.h): the record page read fail-closed, the copy, backup
// and revert state machine, a power cut after every write and erase, the clear that ends an apply (a torn erase of the
// record included), and what HALT does.
#include <gtest/gtest.h>
#include <string.h>
#include <memory>
#include <vector>
#include "helpers/updates/UpdLoader.h"

using namespace Ldr;

// --- In-memory flash with a power switch ---

// Every write, program and erase in the world counts as one operation. A cut at operation N ends that operation in one
// of four ways, and from then on every access fails until the power comes back.
//   CUT_BEFORE: not done. CUT_AFTER: done. CUT_TORN: half done; a record write keeps its first half of words, and a
//   single word is not written. CUT_WORD: a record write keeps the words before `tear_word` and leaves that one holding
//   `torn` (any value: what a power cut leaves in a word on the nRF52); a page program or erase is half done and the
//   rest of the page left holding random bytes.
enum CutMode { CUT_BEFORE, CUT_TORN, CUT_AFTER, CUT_WORD };
// The value a torn word is left holding.
enum TornValue {
  TV_RANDOM,   // neither erased, nor the word written, nor any field's constant
  TV_ZERO,
  TV_NEXT,     // the next valid word: the next entry of the same log, the next try of the same mark
  TV_OTHER,    // a valid word of another field: another table's entry, another mark (verified, or confirmed)
  TV_ERASED,   // as if not written
  TV_SAME,     // the word written, whole
  TV_COUNT
};
static const char* tvName(int v) {
  static const char* n[] = {"random", "zero", "next", "other", "erased", "same"};
  return n[v];
}

struct Power {
  long ops = 0;
  long cut_at = 0;   // 0: no cut
  CutMode mode = CUT_BEFORE;
  TornValue tv = TV_RANDOM;
  uint32_t tear_word = 0;   // CUT_WORD: the word of a record write the cut tears
  uint32_t rng = 1;
  bool dead = false;
  // what the cut hit: a record write (its offset and words), a record erase, or a region
  bool cut_record_write = false, cut_record_erase = false;
  uint32_t cut_off = 0, cut_words = 0;
  // 0: apply the operation; 1: apply part of it; 2: skip it. Dead afterwards in cases 1 and 2, and after case 0 for
  // CUT_AFTER. -1: the power is already off.
  int begin() {
    if (dead) return -1;
    ops++;
    if (cut_at && ops == cut_at) {
      dead = true;
      return mode == CUT_BEFORE ? 2 : (mode == CUT_TORN || mode == CUT_WORD) ? 1 : 0;
    }
    return 0;
  }
  uint32_t next() {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return rng;
  }
  void restore() { dead = false; cut_at = 0; }
};

static bool isConstant(uint32_t w) {
  return (w & 0xFFFF0000u) == 0x4B4D0000u || (w & 0xFFFFFF00u) == 0x544F4200u || (w & 0xFFF00000u) == 0x50000000u ||
         (w & 0xFFFFFF00u) == 0x544C4800u || w == REC_MAGIC || w == DIGEST_MAGIC || w == Upd::FLOOR_MAGIC ||
         w == Upd::HOLD_MAGIC || w == Upd::RELEASE_MAGIC;
}

// A valid word of another field than v's.
static uint32_t otherField(uint32_t v) {
  // the floor page's slot kinds: a hold torn into a release, a release into a floor, a floor into a hold
  if (v == Upd::HOLD_MAGIC) return Upd::RELEASE_MAGIC;
  if (v == Upd::RELEASE_MAGIC) return Upd::FLOOR_MAGIC;
  if (v == Upd::FLOOR_MAGIC) return Upd::HOLD_MAGIC;
  if ((v & 0xFFF00000u) == 0x50000000u) return progressWord((((v >> 16) & 0xF) + 1) % T_COUNT, v & 0xFFFF);
  if ((v & 0xFFFF0000u) == 0x4B4D0000u) {
    const uint32_t m = (v >> 8) & 0xFF;
    return markWord(m == M_VERIFIED ? M_CONFIRMED : M_VERIFIED, v & 0xFF);
  }
  if ((v & 0xFFFFFF00u) == 0x544F4200u) return progressWord(T_PROGRAM, v & 0xFF);
  if ((v & 0xFFFFFF00u) == 0x544C4800u) return bootWord(v & 0xFF);
  return progressWord(T_BACKUP, 0);
}

static uint32_t tornValue(Power* pw, uint32_t v) {
  switch (pw->tv) {
    case TV_ZERO: return 0;
    case TV_NEXT: return v + 1;
    case TV_OTHER: return otherField(v);
    case TV_ERASED: return ERASED;
    case TV_SAME: return v;
    default: {
      uint32_t x;
      do { x = pw->next(); } while (x == ERASED || x == v || isConstant(x));
      return x;
    }
  }
}

class FakeRegion : public Region {
public:
  std::vector<uint8_t> b;
  size_t ps;
  Power* pw;
  int erases = 0, programs = 0;
  long unreadable_page = -1;   // reads touching this page fail
  bool fail_all_reads = false;
  FakeRegion(size_t pages, size_t page_size, Power* p) : b(pages * page_size, 0xFF), ps(page_size), pw(p) {}
  size_t size() const override { return b.size(); }
  size_t pageSize() const override { return ps; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (pw->dead || fail_all_reads || off + n > b.size()) return false;
    if (unreadable_page >= 0 && off < (unreadable_page + 1) * ps && off + n > unreadable_page * ps) return false;
    memcpy(buf, b.data() + off, n);
    return true;
  }
  bool erasePage(uint32_t page) override {
    if ((page + 1) * ps > b.size()) return false;
    const int a = pw->begin();
    if (a < 0 || a == 2) return false;
    erases++;
    std::fill(b.begin() + page * ps, b.begin() + page * ps + (a == 1 ? ps / 2 : ps), 0xFF);
    if (a == 1 && pw->mode == CUT_WORD) garbage(page);
    return a == 0 && !pw->dead;
  }
  bool programPage(uint32_t page, const void* buf) override {
    if ((page + 1) * ps > b.size()) return false;
    const int a = pw->begin();
    if (a < 0 || a == 2) return false;
    programs++;
    const uint8_t* s = static_cast<const uint8_t*>(buf);
    const size_t k = a == 1 ? ps / 2 : ps;
    for (size_t i = 0; i < k; i++) b[page * ps + i] &= s[i];   // programming only clears bits
    if (a == 1 && pw->mode == CUT_WORD) garbage(page);
    return a == 0 && !pw->dead;
  }
  void garbage(uint32_t page) {   // the torn half of a page holds anything
    for (size_t i = ps / 2; i < ps; i++) b[page * ps + i] = (uint8_t)pw->next();
  }
};

// How a torn erase of the record page leaves it. On the nRF52 a page erase cut by a power loss leaves its words
// undefined: any word may hold its old value, the erased value, or anything else.
enum ErasePattern {
  EP_HALF,               // the first half erased, the rest as it was
  EP_SNAPSHOT,           // the page exactly as it read after an earlier write: an earlier step, resurrected whole
  EP_SNAPSHOT_CLEARED,   // an earlier step, with the cleared mark's word(s) as before the erase (or torn)
  EP_WORDS,              // each word kept, erased, random or zero
  EP_KEEP_OR_ERASE,      // each word kept or erased: any subset of the page's history
  EP_OTHER_FIELDS,       // each written word kept, erased, or turned into another field's valid value or the next one
  EP_COUNT
};
static const char* epName(int e) {
  static const char* n[] = {"half", "snapshot", "snapshot+cleared", "words", "keep-or-erase", "other-fields"};
  return n[e];
}

class FakePage : public Dep::FlashPage {
public:
  std::vector<uint8_t> b = std::vector<uint8_t>(REC_SIZE, 0xFF);
  Power* pw;
  int writes = 0, erases = 0;
  bool cut_hit = false;                        // the power cut came during a write or erase of this page
  std::vector<std::vector<uint8_t>> history;   // the page after each write since the last erase
  bool tear_erase = false;                     // the next erase is cut, leaving the page as `pattern` says
  ErasePattern pattern = EP_HALF;
  size_t snap = 0;                             // EP_SNAPSHOT*: 0 the erased page, k the page after write k
  bool snap_torn_clear = false;                // EP_SNAPSHOT_CLEARED: the cleared word left torn rather than whole
  uint32_t erng = 1;
  explicit FakePage(Power* p) : pw(p) {}
  uint32_t rnd() {
    erng ^= erng << 13; erng ^= erng >> 17; erng ^= erng << 5;
    return erng;
  }
  uint32_t word(const std::vector<uint8_t>& v, uint32_t off) const {
    uint32_t w;
    memcpy(&w, v.data() + off, 4);
    return w;
  }
  void setWord(uint32_t off, uint32_t w) { memcpy(b.data() + off, &w, 4); }
  void tornErase() {
    const std::vector<uint8_t> pre = b;
    switch (pattern) {
      case EP_HALF:
        std::fill(b.begin(), b.begin() + b.size() / 2, 0xFF);
        break;
      case EP_SNAPSHOT:
      case EP_SNAPSHOT_CLEARED:
        if (snap == 0 || snap > history.size()) std::fill(b.begin(), b.end(), 0xFF);
        else b = history[snap - 1];
        if (pattern == EP_SNAPSHOT_CLEARED) {
          for (uint32_t a = 0; a < MARK_TRIES; a++) {
            const uint32_t off = markOff(M_CLEARED, a);
            const uint32_t w = word(pre, off);
            if (w == ERASED) continue;
            uint32_t x = w;
            if (snap_torn_clear) do { x = rnd(); } while (x == ERASED || x == w);
            setWord(off, x);
          }
        }
        break;
      default:
        for (uint32_t off = 0; off < REC_SIZE; off += 4) {
          const uint32_t w = word(pre, off), r = rnd();
          uint32_t x = w;
          if (pattern == EP_WORDS) {
            const uint32_t k = r % 8;
            x = k < 4 ? w : k < 6 ? ERASED : k == 6 ? rnd() : 0;
          } else if (pattern == EP_KEEP_OR_ERASE) {
            x = (r & 1) ? w : ERASED;
          } else if (w != ERASED) {
            const uint32_t k = r % 4;
            x = k == 0 ? w : k == 1 ? ERASED : k == 2 ? otherField(w) : w + 1;
          }
          setWord(off, x);
        }
    }
    history.assign(1, b);
  }
  size_t size() const override { return b.size(); }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (pw->dead || off + n > b.size()) return false;
    memcpy(buf, b.data() + off, n);
    return true;
  }
  bool write(uint32_t off, const void* buf, size_t n) override {
    if (off % 4 || n % 4 || off + n > b.size()) return false;
    const int a = pw->begin();
    if (a == 2) cut_hit = true;
    if (a < 0 || a == 2) return false;
    writes++;
    if (pw->dead) {
      cut_hit = true;
      pw->cut_record_write = true;
      pw->cut_off = off;
      pw->cut_words = (uint32_t)(n / 4);
    }
    const uint8_t* s = static_cast<const uint8_t*>(buf);
    if (a == 1 && pw->mode == CUT_WORD) {   // the words before the torn one, whole; the torn one, anything
      const uint32_t t = pw->tear_word < n / 4 ? pw->tear_word : (uint32_t)(n / 4 - 1);
      for (size_t i = 0; i < t * 4; i++) b[off + i] &= s[i];
      uint32_t v, cur;
      memcpy(&v, s + t * 4, 4);
      memcpy(&cur, b.data() + off + t * 4, 4);
      const uint32_t x = cur & tornValue(pw, v);
      memcpy(b.data() + off + t * 4, &x, 4);
      history.push_back(b);
      return false;
    }
    // a word is programmed whole: a torn write stores its first half of words (none of a single word)
    const size_t k = a == 1 ? (n / 4 / 2) * 4 : n;
    for (size_t i = 0; i < k; i++) b[off + i] &= s[i];
    history.push_back(b);
    if (a == 0 && !pw->dead && stop && recordState(*this) == stop_state) pw->dead = true;
    return a == 0 && !pw->dead;
  }
  bool stop = false;   // the power goes once a write brings the record to stop_state
  State stop_state = NONE;
  bool erase() override {
    const int a = pw->begin();
    if (a == 2) cut_hit = true;
    if (a < 0 || a == 2) return false;
    erases++;
    if (tear_erase) {
      tear_erase = false;
      cut_hit = true;
      pw->dead = true;
      pw->cut_record_erase = true;
      tornErase();
      return false;
    }
    if (pw->dead) { pw->cut_record_erase = true; cut_hit = true; }
    std::fill(b.begin(), b.begin() + (a == 1 ? b.size() / 2 : b.size()), 0xFF);
    if (a == 0) history.clear();
    return a == 0 && !pw->dead;
  }
};

static std::vector<uint8_t> bytes(size_t n, uint32_t seed) {
  std::vector<uint8_t> v(n);
  uint32_t x = seed * 2654435761u + 1;
  for (size_t i = 0; i < n; i++) {
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    v[i] = (uint8_t)x;
  }
  return v;
}

static void sha(const std::vector<uint8_t>& v, uint8_t out[32]) { Dep::sha256(v.data(), v.size(), out); }

// A self-described image of about `total` bytes (UpdLoader.h): the descriptor at IMG_DESC_OFF names its length `len`,
// and the trailer at `len` holds the SHA-256 of the bytes before it.
static std::vector<uint8_t> describedImage(size_t total, uint32_t seed) {
  const uint32_t len = (uint32_t)((total - IMG_TRAILER_LEN) & ~(size_t)3);
  std::vector<uint8_t> v = bytes(len, seed);
  const uint32_t d[2] = {IMG_MAGIC, len};
  memcpy(v.data() + IMG_DESC_OFF, d, sizeof(d));
  uint8_t t[IMG_TRAILER_LEN];
  memset(t, 0xFF, sizeof(t));   // the trailer's last 4 bytes are 0xFF (bin/mecon_image.py)
  Dep::sha256(v.data(), len, t);
  const uint32_t tm = IMG_END_MAGIC;
  memcpy(t + 32, &tm, 4);
  memcpy(t + 36, &len, 4);
  const uint32_t tc = Dep::markerCrc32(t, 40);
  memcpy(t + 40, &tc, 4);
  v.insert(v.end(), t, t + IMG_TRAILER_LEN);
  return v;
}

// When set, every World's old and new images are self-described, the old one this many bytes long (the sweeps run
// again so, to show the USB install check never fires during an apply).
static size_t g_described_old = 0;

// --- A board: the three regions, the record, the old image in main and a new one staged ---

// The running image naming itself: the first 8 bytes of the SHA-256 of main as it lies in flash, whatever main holds.
struct FakeSelf : Upd::SelfImage {
  FakeRegion* main;
  bool fail = false;
  int calls = 0;
  explicit FakeSelf(FakeRegion* m) : main(m) {}
  bool tag(Upd::ImageTag* out) override {
    calls++;
    if (fail) return false;
    uint8_t d[32];
    Dep::sha256(main->b.data(), main->b.size(), d);
    *out = Upd::imageTag(d);
    return true;
  }
};

struct World {
  Power pw;
  size_t ps;
  FakeRegion stage, backup, main;
  FakePage rec;
  FakePage floor;      // the security floor's page, on the same power
  FakeSelf self;
  std::vector<uint8_t> old_main;   // the whole main region before the apply
  std::vector<uint8_t> image;      // the new image
  std::vector<uint8_t> new_main;   // main as it must read with the new image applied
  std::vector<uint8_t> stage0;     // the stage as first written
  uint8_t image_sha[32];

  World(size_t page_size = 256, size_t main_pages = 16, size_t image_len = 2000, uint32_t seed = 1)
      : ps(page_size), stage(main_pages, page_size, &pw), backup(main_pages, page_size, &pw),
        main(main_pages, page_size, &pw), rec(&pw), floor(&pw), self(&main) {
    old_main = bytes(main_pages * page_size, seed);   // the old image and whatever lies after it, all to be kept
    main.b = old_main;
    image = bytes(image_len, seed + 100);
    stage.b = bytes(main_pages * page_size, seed + 200);   // what lies after the image in the stage is not copied
    memcpy(stage.b.data(), image.data(), image.size());
    sha(image, image_sha);
    new_main = old_main;
    const size_t end = (image_len + page_size - 1) / page_size * page_size;
    std::fill(new_main.begin(), new_main.begin() + end, 0xFF);
    memcpy(new_main.data(), image.data(), image.size());
    stage0 = stage.b;
    if (g_described_old) describe(g_described_old);
  }
  // Both images self-described: the old one `old_len` bytes at the start of main, the new one about as long as before.
  void describe(size_t old_len) {
    const std::vector<uint8_t> a = describedImage(old_len, 31);
    memcpy(old_main.data(), a.data(), a.size());
    main.b = old_main;
    image = describedImage(image.size(), 32);
    memcpy(stage.b.data(), image.data(), image.size());
    sha(image, image_sha);
    new_main = old_main;
    const size_t end = (image.size() + ps - 1) / ps * ps;
    std::fill(new_main.begin(), new_main.begin() + end, 0xFF);
    memcpy(new_main.data(), image.data(), image.size());
    stage0 = stage.b;
  }
  bool arm() { return Ldr::arm(rec, (uint32_t)image.size(), (uint32_t)ps, image_sha); }
  Outcome boot() { return Ldr::boot(rec, stage, backup, main); }
  Boot run;   // the running image's RAM for the current boot
  bool clear() { return Ldr::clear(rec, stage, backup, run); }
  bool clearHold() { return Ldr::clear(rec, stage, backup, run, floor, self); }
  void reset() { run = Boot(); }
  int mainOps() const { return main.erases + main.programs; }
  bool mainIsOld() const { return main.b == old_main; }
  bool mainIsNew() const { return main.b == new_main; }
};

// --- The power-cut sweep ---

enum Policy { CONFIRMS, NEVER_CONFIRMS };
enum Final { F_NEW, F_OLD, F_OTHER };

struct ApplyRun {
  Final final_main = F_OTHER;
  State final_state = CORRUPT;
  int trial_runs = 0;                // boots in which the new image ran unconfirmed
  bool ended = false;                // the running image cleared the record
  bool booted_other = false;         // the loader started a main that was neither image
  bool floor_rose_unconfirmed = false;
  bool new_floor_rose = false;
  bool saw_corrupt = false;
  bool saw_refused = false;
  int halts_powered = 0;             // HALT with the power on
  long ops = 0;
};

// The running image's side of one boot: what main does once the loader starts it.
static void runMain(World& w, Policy pol, ApplyRun& out) {
  w.reset();
  const State s = recordState(w.rec);
  if (w.pw.dead) return;
  if (s == CORRUPT) out.saw_corrupt = true;
  if (s == REFUSED) out.saw_refused = true;
  if (w.mainIsNew()) {
    if (s == TRIAL) out.trial_runs++;
    if (s == TRIAL && mayFloorRise(w.rec, w.run)) out.floor_rose_unconfirmed = true;
    if (pol == NEVER_CONFIRMS) {
      if (mayFloorRise(w.rec, w.run)) out.new_floor_rose = true;
      return;
    }
    if (s == TRIAL && !confirm(w.rec)) return;
    if (w.pw.dead) return;
    if (mayFloorRise(w.rec, w.run)) out.new_floor_rose = true;   // the caller raises its floor here
    if (w.pw.dead) return;
    out.ended = true;
    w.clear();
    return;
  }
  if (w.mainIsOld()) {
    if (s == ARMED) return;   // it waits for the loader
    if (s == NONE) {          // an arm the power cut stopped is made again, until the apply has ended
      if (!out.ended) w.arm();
      return;
    }
    out.ended = true;   // reverted, refused, corrupt or being cleared: the old image ends the apply
    w.clear();
  }
}

// Resets, in the sweeps with self-described images, at which a revert part way already held the old image whole in
// main: the USB install check must take that for the revert's own work.
static int g_mid_revert_old_whole = 0;

// Arms with the old image running, then resets until the board is steady. `gaps`: further cuts, each that many
// operations after the power came back from the one before.
static ApplyRun sweepOne(World& w, Policy pol, long cut_at, CutMode mode, const std::vector<long>& gaps = {}) {
  ApplyRun out;
  size_t more = 0;
  w.pw.cut_at = cut_at;
  w.pw.mode = mode;
  w.arm();
  for (int b = 0; b < 40; b++) {
    if (w.pw.dead) {   // the reset after the cut
      w.pw.restore();
      if (more < gaps.size()) {
        w.pw.cut_at = w.pw.ops + gaps[more++];
        w.pw.mode = mode;
      }
    }
    if (g_described_old) {
      static uint8_t tb[PAGE_MAX];
      Record r;
      if (recordRead(w.rec, &r) == REVERTING && !w.mainIsOld() && selfDescribed(w.main, tb)) g_mid_revert_old_whole++;
    }
    const Outcome o = w.boot();
    if (w.pw.dead) continue;
    if (o.state == CORRUPT) out.saw_corrupt = true;
    if (o.state == REFUSED) out.saw_refused = true;
    if (o.action != BOOT_MAIN) { out.halts_powered++; continue; }
    if (!w.mainIsNew() && !w.mainIsOld()) { out.booted_other = true; continue; }
    runMain(w, pol, out);
  }
  if (w.pw.dead) w.pw.restore();
  out.ops = w.pw.ops;
  out.final_state = recordState(w.rec);
  out.final_main = w.mainIsNew() ? F_NEW : w.mainIsOld() ? F_OLD : F_OTHER;
  return out;
}

static long opsWithoutCut(Policy pol, size_t ps = 256, size_t pages = 16, size_t len = 2000) {
  World w(ps, pages, len);
  return sweepOne(w, pol, 0, CUT_BEFORE).ops;
}

static const char* modeName(CutMode m) { return m == CUT_BEFORE ? "before" : m == CUT_TORN ? "torn" : "after"; }

static void sweep(Policy pol, size_t ps, size_t pages, size_t len, int* scenarios) {
  const long total = opsWithoutCut(pol, ps, pages, len);
  ASSERT_GT(total, 20);
  for (long n = 1; n <= total; n++) {
    for (CutMode m : {CUT_BEFORE, CUT_TORN, CUT_AFTER}) {
      if (testing::Test::HasFailure()) return;   // the first failing scenario says enough: a broken loader fails thousands
      World w(ps, pages, len);
      const ApplyRun r = sweepOne(w, pol, n, m);
      SCOPED_TRACE(testing::Message() << "cut at op " << n << " of " << total << ", " << modeName(m));
      (*scenarios)++;
      EXPECT_FALSE(r.booted_other) << "the loader started a main that was neither image";
      EXPECT_EQ(0, r.halts_powered);
      EXPECT_EQ(NONE, r.final_state) << "the apply ends with the record cleared";
      EXPECT_FALSE(r.floor_rose_unconfirmed) << "the floor may not rise on trial";
      EXPECT_LE(r.trial_runs, (int)TRIAL_BOOTS);
      if (pol == CONFIRMS) {
        if (r.saw_corrupt) EXPECT_EQ(F_OLD, r.final_main) << "a torn record leaves main untouched";
        else EXPECT_EQ(F_NEW, r.final_main) << "the new image, confirmed";
        if (r.final_main == F_NEW) EXPECT_TRUE(r.new_floor_rose);
      } else {
        EXPECT_EQ(F_OLD, r.final_main) << "the old image, byte-identical";
        EXPECT_FALSE(r.new_floor_rose);
      }
    }
  }
}

// The torn-word sweep: a cut at every operation leaves the word it tears holding each kind of value in turn (every word
// of a longer record write in turn), then resets until the board is steady. Allowed: the new image confirmed, the old
// image restored byte-identical, or main untouched. Never a main that is neither image, never a HALT, and CORRUPT only
// where the cut tore the arm (the header) or the erase that ends the apply.
struct TornCounts {
  int scenarios = 0, adversarial = 0, record_words = 0;
};

static void tornSweep(Policy pol, size_t ps, size_t pages, size_t len, TornCounts* c) {
  const long total = opsWithoutCut(pol, ps, pages, len);
  ASSERT_GT(total, 20);
  for (long n = 1; n <= total; n++) {
    for (int tv = 0; tv < TV_COUNT; tv++) {
      const int seeds = tv == TV_RANDOM ? 3 : 1;
      for (int seed = 1; seed <= seeds; seed++) {
        uint32_t words = 1;
        for (uint32_t tw = 0; tw < words; tw++) {
          if (testing::Test::HasFailure()) return;
          World w(ps, pages, len);
          w.pw.tv = (TornValue)tv;
          w.pw.tear_word = tw;
          w.pw.rng = 0x9E3779B9u * (uint32_t)(n * 7 + seed) + tw;
          const ApplyRun r = sweepOne(w, pol, n, CUT_WORD);
          if (w.pw.cut_record_write && w.pw.cut_words > words) words = w.pw.cut_words;
          const bool header = w.pw.cut_record_write && w.pw.cut_off == OFF_HEADER;
          const bool boot_word = w.pw.cut_record_write && w.pw.cut_off >= OFF_BOOTS && w.pw.cut_off < OFF_TABLES;
          SCOPED_TRACE(testing::Message() << "cut at op " << n << " of " << total << ", torn " << tvName(tv) << " seed "
                                          << seed << " word " << tw << (w.pw.cut_record_write ? " record" : "")
                                          << " off " << w.pw.cut_off);
          c->scenarios++;
          if (tv == TV_ZERO || tv == TV_NEXT || tv == TV_OTHER) c->adversarial++;
          if (w.pw.cut_record_write) c->record_words++;
          EXPECT_FALSE(r.booted_other) << "the loader started a main that was neither image";
          EXPECT_EQ(0, r.halts_powered);
          EXPECT_EQ(NONE, r.final_state) << "the apply ends with the record cleared";
          EXPECT_FALSE(r.floor_rose_unconfirmed) << "the floor may not rise on trial";
          EXPECT_LE(r.trial_runs, (int)TRIAL_BOOTS);
          if (r.saw_corrupt) EXPECT_TRUE(header || w.pw.cut_record_erase) << "CORRUPT for a torn step";
          if (pol == CONFIRMS) {
            if (!header) EXPECT_EQ(F_NEW, r.final_main) << "the new image, confirmed";
            else EXPECT_NE(F_OTHER, r.final_main);
            if (r.final_main == F_NEW) EXPECT_TRUE(r.new_floor_rose);
          } else {
            EXPECT_EQ(F_OLD, r.final_main) << "the old image, byte-identical";
            EXPECT_FALSE(r.new_floor_rose);
            // a torn boot word counts no boot: only one that holds its own value counts, as if written whole
            if (!r.saw_corrupt) EXPECT_EQ((int)TRIAL_BOOTS - (boot_word && tv == TV_SAME ? 1 : 0), r.trial_runs);
          }
        }
      }
    }
  }
}

TEST(LoaderSweep, ATornWordAtEveryOperationEndsConfirmedRestoredOrUntouched) {
  TornCounts c;
  tornSweep(CONFIRMS, 256, 16, 2000, &c);
  tornSweep(NEVER_CONFIRMS, 256, 16, 2000, &c);
  tornSweep(CONFIRMS, 4096, 4, 3 * 4096, &c);
  tornSweep(NEVER_CONFIRMS, 4096, 4, 3 * 4096, &c);
  EXPECT_GT(c.adversarial, 0);
  printf("[ sweep ] torn word: %d scenarios, %d with an adversarial value, %d tearing a record write\n", c.scenarios,
         c.adversarial, c.record_words);
}

TEST(LoaderSweep, TwoTornWordsInOneApply) {
  const long total = opsWithoutCut(NEVER_CONFIRMS);
  int n = 0;
  for (long a = 1; a <= total; a++) {
    for (long gap : {1L, 2L, 3L, 5L}) {
      for (TornValue tv : {TV_RANDOM, TV_ZERO, TV_NEXT, TV_OTHER}) {
        if (testing::Test::HasFailure()) return;
        World w;
        w.pw.cut_at = a;
        w.pw.mode = CUT_WORD;
        w.pw.tv = tv;
        w.pw.rng = (uint32_t)(a * 31 + gap);
        w.arm();
        int new_runs = 0;
        bool second = false;
        for (int b = 0; b < 40; b++) {
          if (w.pw.dead) {
            w.pw.restore();
            if (!second) { second = true; w.pw.cut_at = w.pw.ops + gap; w.pw.mode = CUT_WORD; }
          }
          const Outcome o = w.boot();
          if (w.pw.dead) continue;
          ASSERT_EQ(BOOT_MAIN, o.action) << "cuts at " << a << " and +" << gap << " " << tvName(tv);
          ASSERT_TRUE(w.mainIsNew() || w.mainIsOld()) << "cuts at " << a << " and +" << gap << " " << tvName(tv);
          if (w.mainIsNew()) new_runs++;
          const State s = recordState(w.rec);
          if (w.mainIsOld() && s != ARMED && s != NONE) w.clear();
        }
        if (w.pw.dead) w.pw.restore();
        n++;
        EXPECT_TRUE(w.mainIsOld()) << "cuts at " << a << " and +" << gap << " " << tvName(tv);
        EXPECT_LE(new_runs, (int)TRIAL_BOOTS);
        EXPECT_EQ(NONE, recordState(w.rec));
      }
    }
  }
  EXPECT_GT(n, 100);
  printf("[ sweep ] two torn words: %d scenarios\n", n);
}

TEST(LoaderSweep, WithoutACutTheNewImageIsConfirmed) {
  World w;
  const ApplyRun r = sweepOne(w, CONFIRMS, 0, CUT_BEFORE);
  EXPECT_EQ(F_NEW, r.final_main);
  EXPECT_EQ(NONE, r.final_state);
  EXPECT_EQ(1, r.trial_runs);
  EXPECT_TRUE(r.new_floor_rose);
  EXPECT_FALSE(r.saw_corrupt);
}

TEST(LoaderSweep, WithoutACutAnUnconfirmedImageGetsExactlyThreeBootsThenTheOldReturns) {
  World w;
  const ApplyRun r = sweepOne(w, NEVER_CONFIRMS, 0, CUT_BEFORE);
  EXPECT_EQ((int)TRIAL_BOOTS, r.trial_runs);
  EXPECT_EQ(F_OLD, r.final_main);
  EXPECT_EQ(NONE, r.final_state);
  EXPECT_FALSE(r.new_floor_rose);
}

TEST(LoaderSweep, APowerCutAtEveryOperationEndsConfirmedOrUntouched) {
  int n = 0;
  sweep(CONFIRMS, 256, 16, 2000, &n);   // a ragged last page: 2000 = 7 * 256 + 208
  EXPECT_GT(n, 0);
  printf("[ sweep ] confirms: %d scenarios\n", n);
}

TEST(LoaderSweep, APowerCutAtEveryOperationOfAnUnconfirmedImageRestoresTheOld) {
  int n = 0;
  sweep(NEVER_CONFIRMS, 256, 16, 2000, &n);
  EXPECT_GT(n, 0);
  printf("[ sweep ] never confirms: %d scenarios\n", n);
}

TEST(LoaderSweep, AnImageOfWholePagesAtTheLargestPageSize) {
  int n = 0;
  sweep(CONFIRMS, 4096, 4, 3 * 4096, &n);
  sweep(NEVER_CONFIRMS, 4096, 4, 3 * 4096, &n);
  printf("[ sweep ] 4 KB pages: %d scenarios\n", n);
}

TEST(LoaderSweep, TwoCutsInOneApply) {
  const long total = opsWithoutCut(NEVER_CONFIRMS);
  int n = 0;
  for (long a = 1; a <= total; a += 3) {
    for (long gap : {1L, 2L, 5L}) {
      if (testing::Test::HasFailure()) return;
      World w;
      w.pw.cut_at = a;
      w.pw.mode = CUT_TORN;
      w.arm();
      int new_runs = 0;
      bool second = false;
      for (int b = 0; b < 40; b++) {
        if (w.pw.dead) {
          w.pw.restore();
          if (!second) { second = true; w.pw.cut_at = w.pw.ops + gap; w.pw.mode = CUT_TORN; }
        }
        const Outcome o = w.boot();
        if (w.pw.dead) continue;
        ASSERT_EQ(BOOT_MAIN, o.action) << "cuts at " << a << " and +" << gap;
        ASSERT_TRUE(w.mainIsNew() || w.mainIsOld()) << "cuts at " << a << " and +" << gap;
        if (w.mainIsNew()) new_runs++;
        const State s = recordState(w.rec);
        if (w.mainIsOld() && s != ARMED && s != NONE) w.clear();
      }
      if (w.pw.dead) w.pw.restore();
      n++;
      EXPECT_TRUE(w.mainIsOld()) << "cuts at " << a << " and +" << gap;
      EXPECT_LE(new_runs, (int)TRIAL_BOOTS);
      EXPECT_EQ(NONE, recordState(w.rec));
    }
  }
  EXPECT_GT(n, 10);
}

TEST(LoaderSweep, ALongerOldImageIsRestoredWholeAndAShorterOneToo) {
  for (size_t len : {300u, 3500u}) {   // one ragged page; almost every page of main
    World w(256, 16, len, 7);
    const ApplyRun r = sweepOne(w, NEVER_CONFIRMS, 0, CUT_BEFORE);
    EXPECT_EQ(F_OLD, r.final_main) << len;
    World v(256, 16, len, 7);
    const ApplyRun c = sweepOne(v, CONFIRMS, 0, CUT_BEFORE);
    EXPECT_EQ(F_NEW, c.final_main) << len;
  }
}

// --- The stage, the backup and the regions ---

TEST(Loader, AStageThatDoesNotMatchTheRecordIsRefusedBeforeAnyWrite) {
  World w;
  ASSERT_TRUE(w.arm());
  w.stage.b[1234] ^= 0x01;
  const Outcome o = w.boot();
  EXPECT_EQ(BOOT_MAIN, o.action);
  EXPECT_EQ(REFUSED, o.state);
  EXPECT_EQ(0, w.main.erases + w.main.programs);
  EXPECT_EQ(0, w.backup.erases + w.backup.programs);
  EXPECT_TRUE(w.mainIsOld());
  EXPECT_FALSE(mayFloorRise(w.rec));
  EXPECT_TRUE(w.clear());
}

TEST(Loader, AnUnreadableStageIsRefused) {
  World w;
  ASSERT_TRUE(w.arm());
  w.stage.fail_all_reads = true;
  EXPECT_EQ(REFUSED, w.boot().state);
  EXPECT_EQ(0, w.main.erases + w.main.programs);
}

TEST(Loader, AnImageTooLargeForTheRegionsIsRefused) {
  World w(256, 4, 900);
  uint8_t s[32] = {0};
  ASSERT_TRUE(Ldr::arm(w.rec, 5 * 256, 256, s));
  EXPECT_EQ(REFUSED, w.boot().state);
  EXPECT_TRUE(w.mainIsOld());
  World v;
  ASSERT_TRUE(Ldr::arm(v.rec, (uint32_t)v.image.size(), 512, v.image_sha));   // another page size than the regions'
  EXPECT_EQ(REFUSED, v.boot().state);
  EXPECT_EQ(0, v.main.erases + v.main.programs);
}

TEST(Loader, ABackupThatDoesNotReadBackEqualIsRefusedBeforeMainIsWritten) {
  World w;
  ASSERT_TRUE(w.arm());
  // a backup chip whose page 2 keeps one bit set: programming cannot clear it
  struct Sticky : FakeRegion {
    using FakeRegion::FakeRegion;
    bool programPage(uint32_t page, const void* buf) override {
      const bool ok = FakeRegion::programPage(page, buf);
      if (page == 2) b[2 * ps + 5] |= 0x80;
      return ok;
    }
  } sticky(16, 256, &w.pw);
  w.main.b[2 * 256 + 5] &= 0x7F;   // so the stuck bit differs from main
  w.old_main = w.main.b;
  const Outcome o = Ldr::boot(w.rec, w.stage, sticky, w.main);
  EXPECT_EQ(REFUSED, o.state);
  EXPECT_EQ(0, w.main.erases + w.main.programs);
  EXPECT_TRUE(w.mainIsOld());
}

TEST(Loader, TheBackupHoldsMainsPagesBeforeMainIsWritten) {
  World w;
  ASSERT_TRUE(w.arm());
  // stop the apply at the first erase of main: the backup must already hold every page the image covers
  w.pw.cut_at = 0;
  struct Watch : FakeRegion {
    using FakeRegion::FakeRegion;
    const FakeRegion* backup = nullptr;
    const std::vector<uint8_t>* old = nullptr;
    size_t pages = 0;
    bool checked = false, ok = false;
    bool erasePage(uint32_t page) override {
      if (!checked) {
        checked = true;
        ok = memcmp(backup->b.data(), old->data(), pages * ps) == 0;
      }
      return FakeRegion::erasePage(page);
    }
  } watched(16, 256, &w.pw);
  watched.b = w.main.b;
  watched.backup = &w.backup;
  watched.old = &w.old_main;
  watched.pages = (w.image.size() + 255) / 256;
  Ldr::boot(w.rec, w.stage, w.backup, watched);
  EXPECT_TRUE(watched.checked);
  EXPECT_TRUE(watched.ok);
}

TEST(Loader, AnUnreadableBackupStopsTheRevertBeforeAnyPageOfMainIsErased) {
  World w;
  ASSERT_TRUE(w.arm());
  ASSERT_EQ(TRIAL, w.boot().state);
  ASSERT_TRUE(signalDeadline(w.rec));
  w.backup.unreadable_page = 3;
  const int erases_before = w.main.erases;
  const Outcome o = w.boot();
  EXPECT_EQ(HALT, o.action) << "the revert's source does not read: not started";
  EXPECT_EQ(REVERTING, o.state);
  EXPECT_EQ(0, w.main.erases - erases_before) << "the backup is checked whole before main is touched";
  Record r;
  recordRead(w.rec, &r);
  EXPECT_EQ(0u, r.done[T_REVERT]);
  EXPECT_EQ(1u, r.halts);
  EXPECT_TRUE(w.mainIsNew());
  EXPECT_EQ(HALT, w.boot().action) << "still unreadable at the next reset";
  EXPECT_EQ(0, w.main.erases - erases_before);
  w.backup.unreadable_page = -1;   // the chip reads again
  const Outcome o2 = w.boot();
  EXPECT_EQ(BOOT_MAIN, o2.action);
  EXPECT_EQ(REVERTED, o2.state);
  EXPECT_TRUE(w.mainIsOld());
}

TEST(Loader, AnUnreadableStageDuringProgrammingReverts) {
  World w;
  ASSERT_TRUE(w.arm());
  struct Flaky : FakeRegion {   // reads well for the re-hash, then fails at page 4 once programming is under way
    using FakeRegion::FakeRegion;
    int reads = 0;
    bool read(uint32_t off, void* buf, size_t n) override {
      if (++reads > 8 && off == 4 * ps) return false;   // the re-hash takes 8 reads
      return FakeRegion::read(off, buf, n);
    }
  } flaky(16, 256, &w.pw);
  flaky.b = w.stage.b;
  const Outcome o = Ldr::boot(w.rec, flaky, w.backup, w.main);
  EXPECT_EQ(BOOT_MAIN, o.action);
  EXPECT_EQ(REVERTED, o.state);
  EXPECT_TRUE(w.mainIsOld());
}

TEST(Loader, AMainThatFailsItsHashAfterProgrammingIsReverted) {
  World w;
  ASSERT_TRUE(w.arm());
  struct Flip : FakeRegion {   // main loses one bit as it is programmed with the new image
    using FakeRegion::FakeRegion;
    bool armed = true;
    bool programPage(uint32_t page, const void* buf) override {
      const bool ok = FakeRegion::programPage(page, buf);
      if (armed && page == 1) { b[page * ps + 9] ^= 0x01; armed = false; }
      return ok;
    }
  } flip(16, 256, &w.pw);
  flip.b = w.main.b;
  const Outcome o = Ldr::boot(w.rec, w.stage, w.backup, flip);
  EXPECT_EQ(REVERTED, o.state);
  EXPECT_EQ(w.old_main, flip.b);
}

TEST(Loader, TheLastPageIsPaddedWithErasedBytesAndProgrammedOnce) {
  World w;   // 2000 bytes: 8 pages, the last one 208 bytes of image
  ASSERT_TRUE(w.arm());
  ASSERT_EQ(TRIAL, w.boot().state);
  EXPECT_TRUE(w.mainIsNew());
  for (size_t i = 2000; i < 2048; i++) EXPECT_EQ(0xFF, w.main.b[i]) << i;
  EXPECT_EQ(8, w.main.programs) << "one program call a page";
  EXPECT_EQ(8, w.main.erases);
  EXPECT_EQ(8, w.backup.programs);
}

// --- Trial, confirm, deadline and the floor ---

TEST(Loader, TheTrialCountsBootsAndRevertsAfterTheThird) {
  World w;
  ASSERT_TRUE(w.arm());
  for (uint32_t i = 1; i <= TRIAL_BOOTS; i++) {
    const Outcome o = w.boot();
    ASSERT_EQ(BOOT_MAIN, o.action);
    ASSERT_EQ(TRIAL, o.state) << "boot " << i;
    ASSERT_TRUE(w.mainIsNew());
    Record r;
    recordRead(w.rec, &r);
    EXPECT_EQ(i, r.boots);
    EXPECT_FALSE(mayFloorRise(w.rec));
  }
  const Outcome o = w.boot();
  EXPECT_EQ(REVERTED, o.state);
  EXPECT_TRUE(w.mainIsOld());
}

TEST(Loader, TheBootCounterSurvivesAPowerCut) {
  for (CutMode m : {CUT_BEFORE, CUT_AFTER}) {
    World w;
    ASSERT_TRUE(w.arm());
    ASSERT_EQ(TRIAL, w.boot().state);
    ASSERT_EQ(TRIAL, w.boot().state);
    w.pw.cut_at = w.pw.ops + 1;   // the third boot's word
    w.pw.mode = m;
    w.boot();
    w.pw.restore();
    Record r;
    recordRead(w.rec, &r);
    EXPECT_EQ(m == CUT_AFTER ? 3u : 2u, r.boots) << modeName(m);
    const Outcome o = w.boot();
    EXPECT_EQ(m == CUT_AFTER ? REVERTED : TRIAL, o.state) << modeName(m);
  }
}

TEST(Loader, TheDeadlineRevertsAtTheNextBoot) {
  World w;
  ASSERT_TRUE(w.arm());
  ASSERT_EQ(TRIAL, w.boot().state);
  ASSERT_TRUE(signalDeadline(w.rec));
  EXPECT_FALSE(confirm(w.rec)) << "too late to confirm";
  EXPECT_EQ(REVERTED, w.boot().state);
  EXPECT_TRUE(w.mainIsOld());
}

TEST(Loader, TheFloorRisesOnlyAfterConfirm) {
  World w;
  EXPECT_TRUE(mayFloorRise(w.rec)) << "nothing armed: the running image's own";
  ASSERT_TRUE(w.arm());
  EXPECT_FALSE(mayFloorRise(w.rec));
  ASSERT_EQ(TRIAL, w.boot().state);
  EXPECT_FALSE(mayFloorRise(w.rec)) << "never on trial";
  ASSERT_TRUE(confirm(w.rec));
  EXPECT_TRUE(mayFloorRise(w.rec));
  EXPECT_EQ(CONFIRMED, w.boot().state) << "a confirmed record boots main and copies nothing";
  EXPECT_TRUE(w.mainIsNew());
  ASSERT_TRUE(w.clear());
  EXPECT_EQ(NONE, recordState(w.rec));
  EXPECT_TRUE(mayFloorRise(w.rec));
}

TEST(Loader, TheFloorDoesNotRiseAfterARevertOrARefusalOrOverACorruptRecord) {
  World w;
  ASSERT_TRUE(w.arm());
  ASSERT_EQ(TRIAL, w.boot().state);
  ASSERT_TRUE(signalDeadline(w.rec));
  ASSERT_EQ(REVERTED, w.boot().state);
  EXPECT_FALSE(mayFloorRise(w.rec));
  w.rec.b[0] ^= 0x10;
  EXPECT_EQ(CORRUPT, recordState(w.rec));
  EXPECT_FALSE(mayFloorRise(w.rec));
}

TEST(Loader, ArmOnlyOverAnErasedRecord) {
  World w;
  ASSERT_TRUE(w.arm());
  EXPECT_FALSE(w.arm()) << "already armed";
  World v;
  v.rec.b[100] = 0x00;   // foreign data
  EXPECT_FALSE(v.arm());
  EXPECT_EQ(CORRUPT, recordState(v.rec));
}

// --- The record page, fail closed ---

TEST(Record, AnErasedPageIsNothingArmed) {
  World w;
  EXPECT_EQ(NONE, recordState(w.rec));
  const Outcome o = w.boot();
  EXPECT_EQ(BOOT_MAIN, o.action);
  EXPECT_EQ(NONE, o.state);
  EXPECT_EQ(0, w.rec.writes);
}

TEST(Record, ArmedHoldsTheLengthPageSizeAndDigest) {
  World w;
  ASSERT_TRUE(w.arm());
  Record r;
  ASSERT_EQ(ARMED, recordRead(w.rec, &r));
  EXPECT_EQ(2000u, r.length);
  EXPECT_EQ(256u, r.page_size);
  EXPECT_EQ(8u, r.pages);
  EXPECT_EQ(0, memcmp(r.sha, w.image_sha, 32));
  EXPECT_EQ(0u, r.boots);
}

// A corrupt record starts no copy and leaves every region alone.
static void expectCorruptAndInert(World& w, const char* what) {
  EXPECT_EQ(CORRUPT, recordState(w.rec)) << what;
  const int rec_writes = w.rec.writes;
  const Outcome o = w.boot();
  EXPECT_EQ(BOOT_MAIN, o.action) << what;
  EXPECT_EQ(CORRUPT, o.state) << what;
  EXPECT_EQ(0, w.main.erases + w.main.programs + w.backup.erases + w.backup.programs) << what;
  EXPECT_EQ(rec_writes, w.rec.writes) << what;
  EXPECT_FALSE(mayFloorRise(w.rec)) << what;
  EXPECT_FALSE(w.arm()) << what;
  EXPECT_TRUE(w.mainIsOld()) << what;
}

TEST(Record, ATornArmIsCorrupt) {
  World w;
  w.pw.cut_at = 1;
  w.pw.mode = CUT_TORN;
  EXPECT_FALSE(w.arm());
  w.pw.restore();
  expectCorruptAndInert(w, "torn header");
}

TEST(Record, AForeignPageIsCorrupt) {
  World w;
  w.rec.b = bytes(REC_SIZE, 99);
  expectCorruptAndInert(w, "random bytes");
  World v;
  std::fill(v.rec.b.begin(), v.rec.b.end(), 0x00);
  expectCorruptAndInert(v, "all zero");
  World u;   // the floor page's or the marker's log over this page
  const uint32_t slot[4] = {0x31524C46u, 7, ~7u, 0};
  memcpy(u.rec.b.data(), slot, sizeof(slot));
  expectCorruptAndInert(u, "another log");
}

TEST(Record, ABitFlipAnywhereInTheHeaderIsCorrupt) {
  for (size_t i = 0; i < HEADER_LEN; i += 3) {
    World w;
    ASSERT_TRUE(w.arm());
    w.rec.b[i] &= (uint8_t)~(1u << (i % 8));
    if (recordState(w.rec) == ARMED) continue;   // the bit was already clear
    expectCorruptAndInert(w, "header bit");
  }
}

static void armAnd(World& w, uint32_t off, uint32_t v) {
  ASSERT_TRUE(w.arm());
  memcpy(w.rec.b.data() + off, &v, 4);
}

TEST(Record, FieldsNoStepWritesAreCorrupt) {
  struct Case { const char* what; uint32_t off; uint32_t v; };
  const Case cases[] = {
    {"a programmed mark, even torn, before the program", markOff(M_PROGRAMMED, 0), 0x12345678},
    {"programmed without a backup", markOff(M_PROGRAMMED, 0), markWord(M_PROGRAMMED, 0)},
    {"confirmed without a trial", markOff(M_CONFIRMED, 0), markWord(M_CONFIRMED, 0)},
    {"a torn confirm without a trial", markOff(M_CONFIRMED, 0), 0},
    {"reverted without a backup", markOff(M_REVERTED, 0), markWord(M_REVERTED, 0)},
    {"reverting without a backup", markOff(M_REVERTING, 0), markWord(M_REVERTING, 0)},
    {"a mark's second try with its first erased", markOff(M_REFUSED, 1), markWord(M_REFUSED, 1)},
    {"a boot before verify", bootOff(0), bootWord(0)},
    {"a torn boot word before verify", bootOff(0), 0},
    {"a gap in the backup table", tableOff(T_BACKUP, 1), progressWord(T_BACKUP, 1)},
    {"program progress without a backup", tableOff(T_PROGRAM, 0), progressWord(T_PROGRAM, 0)},
    {"a torn program word without a backup", tableOff(T_PROGRAM, 0), 0},
    {"a torn revert word without reverting", tableOff(T_REVERT, 0), 0x12345678},
    {"data after the header", 48, 0},
    {"data after the digest tries", OFF_DIGEST + DIGEST_TRIES * DIGEST_LEN, 0},
    {"a halt entry after an erased slot", haltOff(1), haltWord(0)},
    {"a digest, even torn, before the backup is whole", OFF_DIGEST, 0x01020304},
    {"a second digest try with the first erased", digestOff(1), 0},
  };
  for (const Case& c : cases) {
    World w;
    armAnd(w, c.off, c.v);
    expectCorruptAndInert(w, c.what);
  }
}

TEST(Record, ProgressPastTheImageIsCorrupt) {
  World w;   // 8 pages
  ASSERT_TRUE(w.arm());
  for (uint32_t i = 0; i <= 8; i++) {
    const uint32_t v = progressWord(T_BACKUP, i);
    memcpy(w.rec.b.data() + tableOff(T_BACKUP, i), &v, 4);
  }
  expectCorruptAndInert(w, "nine pages of an eight-page image");
}

TEST(Record, AFourthBootWordIsCorrupt) {
  World w;
  ASSERT_TRUE(w.arm());
  for (int i = 0; i < 3; i++) ASSERT_EQ(TRIAL, w.boot().state);
  const uint32_t v = bootWord(3);
  memcpy(w.rec.b.data() + bootOff(3), &v, 4);
  EXPECT_EQ(CORRUPT, recordState(w.rec));
  const uint32_t z = 0;   // nor a torn one: no boot word is written after the third
  memcpy(w.rec.b.data() + bootOff(3), &z, 4);
  EXPECT_EQ(CORRUPT, recordState(w.rec));
}

TEST(Record, AnUnreadablePageIsCorrupt) {
  struct Dead : FakePage {
    using FakePage::FakePage;
    bool read(uint32_t, void*, size_t) override { return false; }
  };
  Power p;
  Dead d(&p);
  EXPECT_EQ(CORRUPT, recordState(d));
  EXPECT_FALSE(mayFloorRise(d));
}

TEST(Record, EachStateOnTheWayIsReadBack) {
  // a record page that reads its own state back after every write the loader makes
  struct Spy : FakePage {
    using FakePage::FakePage;
    std::vector<State> seen;
    bool write(uint32_t off, const void* buf, size_t n) override {
      const bool ok = FakePage::write(off, buf, n);
      const State s = recordState(*this);
      if (seen.empty() || seen.back() != s) seen.push_back(s);
      return ok;
    }
  };
  World w;
  Spy spy(&w.pw);
  ASSERT_TRUE(Ldr::arm(spy, (uint32_t)w.image.size(), 256, w.image_sha));
  ASSERT_EQ(TRIAL, Ldr::boot(spy, w.stage, w.backup, w.main).state);
  ASSERT_TRUE(signalDeadline(spy));
  ASSERT_EQ(REVERTED, Ldr::boot(spy, w.stage, w.backup, w.main).state);
  const std::vector<State> want = {ARMED, BACKING_UP, PROGRAMMING, VERIFYING, TRIAL, REVERTING, REVERTED};
  EXPECT_EQ(want, spy.seen);
}

static void expectCorruptAndInertKeepMain(World& w) {
  EXPECT_EQ(CORRUPT, recordState(w.rec));
  const std::vector<uint8_t> main_before = w.main.b;
  const int ops = w.main.erases + w.main.programs + w.backup.erases + w.backup.programs;
  const Outcome o = w.boot();
  EXPECT_EQ(BOOT_MAIN, o.action);
  EXPECT_EQ(CORRUPT, o.state);
  EXPECT_EQ(ops, w.main.erases + w.main.programs + w.backup.erases + w.backup.programs);
  EXPECT_EQ(main_before, w.main.b);
  EXPECT_FALSE(mayFloorRise(w.rec));
  EXPECT_FALSE(w.arm()) << "never armed over";
}

// --- Torn words, field by field ---

// Runs the apply until a write brings the record to `s`, then stops there with the power back.
static void runTo(World& w, State s) {
  w.rec.stop = true;
  w.rec.stop_state = s;
  if (recordState(w.rec) == NONE) w.arm();
  if (!w.pw.dead) w.boot();
  w.pw.restore();
  w.rec.stop = false;
  ASSERT_EQ(s, recordState(w.rec));
}

static void put(World& w, uint32_t off, uint32_t v) { memcpy(w.rec.b.data() + off, &v, 4); }
static uint32_t at(World& w, uint32_t off) {
  uint32_t v;
  memcpy(&v, w.rec.b.data() + off, 4);
  return v;
}

// The values a torn word may hold that are not its own: each must read as the step not done.
static std::vector<uint32_t> tornValues(uint32_t v) {
  return {0u, v + 1, otherField(v), 0x12345678u, v & 0x0000FFFFu, v ^ 0x80000000u};
}

TEST(Torn, AProgressWordIsSkippedAndThePageCopiedAgainIntoTheNextSlot) {
  struct Case { Table t; State s; };
  for (const Case c : {Case{T_BACKUP, BACKING_UP}, Case{T_PROGRAM, PROGRAMMING}, Case{T_REVERT, REVERTING}}) {
    for (size_t k = 0; k < tornValues(0).size(); k++) {
      World w;
      if (c.t == T_REVERT) {
        runTo(w, TRIAL);
        ASSERT_TRUE(signalDeadline(w.rec));
      }
      runTo(w, c.s);
      Record r;
      recordRead(w.rec, &r);
      const uint32_t done = r.done[c.t];
      const int32_t slot = r.next_table[c.t];
      ASSERT_GE(slot, 0);
      const uint32_t tv = tornValues(progressWord(c.t, done))[k];
      put(w, tableOff(c.t, (uint32_t)slot), tv);   // the next entry's write, torn
      ASSERT_EQ(c.s, recordRead(w.rec, &r)) << c.t << " " << std::hex << tv;
      EXPECT_EQ(done, r.done[c.t]) << "a torn entry is no progress";
      EXPECT_EQ(1u, r.torn);
      EXPECT_EQ(slot + 1, r.next_table[c.t]) << "the entry goes into the next slot";
      const Outcome o = w.boot();
      ASSERT_EQ(BOOT_MAIN, o.action);
      recordRead(w.rec, &r);
      EXPECT_EQ(r.pages, r.done[c.t]);
      EXPECT_EQ(tv, at(w, tableOff(c.t, (uint32_t)slot))) << "the torn word is left as it is";
      EXPECT_EQ(progressWord(c.t, done), at(w, tableOff(c.t, (uint32_t)slot + 1)));
      if (c.t == T_REVERT) {
        EXPECT_EQ(REVERTED, o.state);
        EXPECT_TRUE(w.mainIsOld());
      } else {
        EXPECT_EQ(TRIAL, o.state);
        EXPECT_TRUE(w.mainIsNew());
      }
    }
  }
}

TEST(Torn, AMarkIsNotSetAndIsWrittenIntoItsNextTry) {
  for (uint32_t tv : tornValues(markWord(M_VERIFIED, 0))) {
    World w;
    runTo(w, VERIFYING);
    put(w, markOff(M_VERIFIED, 0), tv);
    Record r;
    ASSERT_EQ(VERIFYING, recordRead(w.rec, &r)) << std::hex << tv;
    EXPECT_FALSE(r.mark[M_VERIFIED]);
    EXPECT_EQ(1, r.next_mark[M_VERIFIED]);
    EXPECT_EQ(TRIAL, w.boot().state);
    EXPECT_EQ(markWord(M_VERIFIED, 1), at(w, markOff(M_VERIFIED, 1)));
    EXPECT_TRUE(w.mainIsNew());
  }
}

TEST(Torn, ARevertMarkTornIntoAnotherMarksValueIsNotThatMark) {
  // main fails its hash: the loader writes reverting, torn into verified's and confirmed's own values
  for (uint32_t tv : {markWord(M_VERIFIED, 0), markWord(M_CONFIRMED, 0), markWord(M_REVERTING, 1), 0u}) {
    World w;
    runTo(w, VERIFYING);
    w.main.b[100] ^= 0x01;
    put(w, markOff(M_REVERTING, 0), tv);
    Record r;
    ASSERT_EQ(VERIFYING, recordRead(w.rec, &r)) << std::hex << tv;
    EXPECT_FALSE(r.mark[M_VERIFIED]);
    EXPECT_FALSE(r.mark[M_REVERTING]);
    const Outcome o = w.boot();
    EXPECT_EQ(REVERTED, o.state) << "verified again, it fails again, and reverts";
    EXPECT_TRUE(w.mainIsOld());
  }
}

TEST(Torn, ABootWordCountsNoBootAndTheTrialStillEnds) {
  World w;
  runTo(w, TRIAL);
  ASSERT_EQ(TRIAL, w.boot().state);   // boot 1
  Record r;
  recordRead(w.rec, &r);
  put(w, bootOff((uint32_t)r.next_boot), bootWord(1) + 1);   // boot 2's word, torn into boot 3's value
  recordRead(w.rec, &r);
  EXPECT_EQ(1u, r.boots) << "a torn boot word counts no boot";
  int runs = 1;
  for (;;) {
    const Outcome o = w.boot();
    if (o.state != TRIAL) {
      EXPECT_EQ(REVERTED, o.state);
      break;
    }
    runs++;
    ASSERT_LE(runs, 3);
  }
  EXPECT_EQ(3, runs) << "three boots that ran, then the revert";
  EXPECT_TRUE(w.mainIsOld());

  // every boot slot torn: the trial cannot be counted, so it ends rather than run on
  World v;
  runTo(v, TRIAL);
  for (uint32_t j = 0; j < BOOT_SLOTS; j++) put(v, bootOff(j), 0);
  ASSERT_EQ(TRIAL, recordRead(v.rec, &r));
  EXPECT_EQ(-1, r.next_boot);
  EXPECT_EQ(REVERTED, v.boot().state);
  EXPECT_TRUE(v.mainIsOld());
}

TEST(Torn, ADigestIsMadeAgainIntoTheNextTry) {
  World base;
  runTo(base, PROGRAMMING);
  Record good;
  recordRead(base.rec, &good);
  ASSERT_TRUE(good.digest_set);
  const std::vector<uint8_t> rec = base.rec.b;
  for (uint32_t k = 0; k < DIGEST_LEN / 4; k++) {   // torn at each word: the ones before whole, the rest erased
    for (uint32_t tv : {0u, 0x12345678u, DIGEST_MAGIC, ERASED - 1}) {
      World w;
      w.rec.b = rec;
      w.backup.b = base.backup.b;
      for (uint32_t i = k * 4; i < DIGEST_LEN; i++) w.rec.b[OFF_DIGEST + i] = 0xFF;
      uint32_t own;
      memcpy(&own, rec.data() + OFF_DIGEST + k * 4, 4);
      if (tv == own) continue;
      put(w, OFF_DIGEST + k * 4, tv);
      Record r;
      ASSERT_EQ(BACKING_UP, recordRead(w.rec, &r)) << k << " " << std::hex << tv;
      EXPECT_FALSE(r.digest_set);
      EXPECT_EQ(1, r.next_digest);
      EXPECT_EQ(TRIAL, w.boot().state);
      recordRead(w.rec, &r);
      EXPECT_EQ(0, memcmp(r.digest, good.digest, 32));
      EXPECT_EQ(0, memcmp(w.rec.b.data() + digestOff(1), rec.data() + OFF_DIGEST, DIGEST_LEN));
    }
  }
}

TEST(Torn, WhenEveryTryIsTornTheApplyEndsSafely) {
  {   // the backup's entries: refused, main untouched
    World w;
    ASSERT_TRUE(w.arm());
    for (uint32_t j = 0; j < TABLE_SLOTS; j++) put(w, tableOff(T_BACKUP, j), 0);
    EXPECT_EQ(ARMED, recordState(w.rec));
    EXPECT_EQ(REFUSED, w.boot().state);
    EXPECT_EQ(0, w.main.erases + w.main.programs);
  }
  {   // the digest: refused, main untouched
    World w;
    runTo(w, PROGRAMMING);
    for (uint32_t i = 0; i < DIGEST_TRIES * DIGEST_LEN; i++) w.rec.b[OFF_DIGEST + i] = 0;
    EXPECT_EQ(BACKING_UP, recordState(w.rec));
    EXPECT_EQ(REFUSED, w.boot().state);
    EXPECT_EQ(0, w.main.erases + w.main.programs);
    EXPECT_TRUE(w.mainIsOld());
  }
  {   // the program's entries, part way through: reverted
    World w;
    runTo(w, PROGRAMMING);
    Record r;
    for (int i = 0; i < 3; i++) {   // three pages programmed
      w.rec.stop = true;
      w.rec.stop_state = PROGRAMMING;
      w.boot();
      w.pw.restore();
    }
    w.rec.stop = false;
    recordRead(w.rec, &r);
    ASSERT_EQ(3u, r.done[T_PROGRAM]);
    for (uint32_t j = (uint32_t)r.next_table[T_PROGRAM]; j < TABLE_SLOTS; j++) put(w, tableOff(T_PROGRAM, j), 0);
    EXPECT_EQ(REVERTED, w.boot().state);
    EXPECT_TRUE(w.mainIsOld());
  }
  {   // verified's tries: reverted rather than trial an image whose hash was never recorded
    World w;
    runTo(w, VERIFYING);
    for (uint32_t a = 0; a < MARK_TRIES; a++) put(w, markOff(M_VERIFIED, a), 0);
    EXPECT_EQ(VERIFYING, recordState(w.rec));
    EXPECT_EQ(REVERTED, w.boot().state);
    EXPECT_TRUE(w.mainIsOld());
  }
  {   // reverting's tries: the loader halts, main is not started
    World w;
    runTo(w, TRIAL);
    ASSERT_TRUE(signalDeadline(w.rec));
    for (uint32_t a = 0; a < MARK_TRIES; a++) put(w, markOff(M_REVERTING, a), 0);
    EXPECT_EQ(TRIAL, recordState(w.rec));
    for (uint32_t i = 0; i < HALT_TRIES; i++) EXPECT_EQ(HALT, w.boot().action) << i;
    const Outcome o = w.boot();   // the retries end: the new image is whole, so it starts
    EXPECT_EQ(HALTED, o.state);
    EXPECT_EQ(BOOT_MAIN, o.action);
    EXPECT_TRUE(w.mainIsNew());
  }
}

TEST(Torn, ACorruptRecordIsNeverReadAsNothingArmed) {
  // what no step writes stays corrupt and inert, torn words or not
  World w;
  runTo(w, PROGRAMMING);
  put(w, tableOff(T_PROGRAM, 1), progressWord(T_PROGRAM, 0));   // after an erased slot
  expectCorruptAndInertKeepMain(w);
}

// --- Three cuts in one apply ---

// Every operation of the apply (the clear that ends it included) as the first cut, then two more cuts a few operations
// after the power comes back each time, in each cut mode. Sampled: the second and third cuts at 1, 2, 3, 5 and 8
// operations after the reset, not at every later operation.
TEST(LoaderSweep, ThreeCutsInOneApply) {
  struct Kind { CutMode mode; TornValue tv; };
  const Kind kinds[] = {{CUT_TORN, TV_RANDOM}, {CUT_WORD, TV_RANDOM}, {CUT_WORD, TV_ZERO}, {CUT_WORD, TV_NEXT},
                        {CUT_WORD, TV_OTHER}};
  const long gaps[] = {1, 2, 3, 5, 8};
  int n = 0, refused = 0, corrupt = 0, kept_old = 0;
  for (Policy pol : {NEVER_CONFIRMS, CONFIRMS}) {
    const long total = opsWithoutCut(pol);
    for (long a = 1; a <= total; a++) {
      for (long g1 : gaps) {
        for (long g2 : gaps) {
          for (const Kind& k : kinds) {
            if (testing::Test::HasFailure()) return;   // stop at the first failing scenario
            World w;
            w.pw.tv = k.tv;
            w.pw.rng = (uint32_t)(a * 131 + g1 * 17 + g2 * 5 + k.tv) | 1u;
            const ApplyRun r = sweepOne(w, pol, a, k.mode, {g1, g2});
            SCOPED_TRACE(testing::Message() << (pol == CONFIRMS ? "confirms" : "never confirms") << ", cuts at " << a
                                            << ", +" << g1 << ", +" << g2 << ", " << (k.mode == CUT_TORN ? "torn" : "word")
                                            << " " << tvName(k.tv));
            n++;
            if (r.saw_refused) refused++;
            if (r.saw_corrupt) corrupt++;
            EXPECT_FALSE(r.booted_other) << "the loader started a main that was neither image";
            EXPECT_EQ(0, r.halts_powered);
            EXPECT_EQ(NONE, r.final_state) << "the apply ends with the record cleared";
            EXPECT_FALSE(r.floor_rose_unconfirmed);
            EXPECT_LE(r.trial_runs, (int)TRIAL_BOOTS);
            if (pol == CONFIRMS) {
              // the new image confirmed with the floor raised, or the old one kept whole with the floor where it was: a
              // torn arm, three torn tries of the backup digest (refused), or three cuts that each stopped the confirm
              EXPECT_NE(F_OTHER, r.final_main);
              if (r.final_main == F_NEW) EXPECT_TRUE(r.new_floor_rose);
              else EXPECT_FALSE(r.new_floor_rose) << "never the old image back over a raised floor";
              if (r.final_main == F_OLD) kept_old++;
            } else {
              EXPECT_EQ(F_OLD, r.final_main) << "the old image, byte-identical";
              EXPECT_FALSE(r.new_floor_rose);
            }
          }
        }
      }
    }
  }
  EXPECT_GT(n, 1000);
  printf("[ sweep ] three cuts: %d scenarios (%d refused, %d with a corrupt record on the way, %d confirming ones that kept "
         "the old image)\n", n, refused, corrupt, kept_old);
}

// --- Ending an apply: the clear, and a torn erase of the record ---

TEST(Clear, TheMarkComesFirstThenBothSourcesAreSpoiledThenTheRecordIsErased) {
  World w;
  runTo(w, TRIAL);
  ASSERT_TRUE(confirm(w.rec));
  struct Op { char what; uint32_t at; };
  std::vector<Op> ops;
  struct SpyPage : FakePage {
    using FakePage::FakePage;
    std::vector<Op>* ops = nullptr;
    bool write(uint32_t off, const void* buf, size_t n) override { ops->push_back({'w', off}); return FakePage::write(off, buf, n); }
    bool erase() override { ops->push_back({'e', 0}); return FakePage::erase(); }
  } spy(&w.pw);
  spy.b = w.rec.b;
  spy.ops = &ops;
  struct SpyRegion : FakeRegion {
    using FakeRegion::FakeRegion;
    std::vector<Op>* ops = nullptr;
    char tag = 's';
    bool erasePage(uint32_t page) override { ops->push_back({tag, page}); return FakeRegion::erasePage(page); }
  } stage(16, 256, &w.pw), backup(16, 256, &w.pw);
  stage.b = w.stage.b; stage.ops = &ops;
  backup.b = w.backup.b; backup.ops = &ops; backup.tag = 'b';
  Boot boot;
  ASSERT_TRUE(Ldr::clear(spy, stage, backup, boot));
  EXPECT_FALSE(boot.floor_held) << "a confirmed apply's floor is not held";
  ASSERT_EQ(4u, ops.size());
  EXPECT_EQ('w', ops[0].what);
  EXPECT_EQ(markOff(M_CLEARED, 0), ops[0].at) << "the cleared mark first";
  EXPECT_EQ('s', ops[1].what);
  EXPECT_EQ(0u, ops[1].at);
  EXPECT_EQ('b', ops[2].what);
  EXPECT_EQ(0u, ops[2].at);
  EXPECT_EQ('e', ops[3].what) << "the record last";
  EXPECT_EQ(NONE, recordState(spy));
  EXPECT_TRUE(stageFree(spy));
  for (size_t i = 0; i < 256; i++) ASSERT_EQ(0xFF, stage.b[i]);
  for (size_t i = 0; i < 256; i++) ASSERT_EQ(0xFF, backup.b[i]);
}

TEST(Clear, ACutAfterTheMarkReadsClearingAndTheLoaderTouchesNothing) {
  for (int cut = 1; cut <= 3; cut++) {   // after the mark; after the stage's page; after the backup's page
    World w;
    runTo(w, TRIAL);
    ASSERT_TRUE(confirm(w.rec));
    w.pw.cut_at = w.pw.ops + cut;
    w.pw.mode = CUT_AFTER;
    EXPECT_FALSE(w.clear());
    w.pw.restore();
    Record r;
    ASSERT_EQ(CLEARING, recordRead(w.rec, &r)) << cut;
    EXPECT_FALSE(stageFree(w.rec)) << "the stage is not free until the record reads erased";
    EXPECT_FALSE(mayFloorRise(w.rec));
    EXPECT_FALSE(confirm(w.rec));
    EXPECT_FALSE(w.arm());
    const int writes = w.rec.writes, regions = w.mainOps() + w.backup.erases + w.backup.programs + w.stage.erases;
    const Outcome o = w.boot();
    EXPECT_EQ(BOOT_MAIN, o.action);
    EXPECT_EQ(CLEARING, o.state);
    EXPECT_EQ(writes, w.rec.writes);
    EXPECT_EQ(regions, w.mainOps() + w.backup.erases + w.backup.programs + w.stage.erases);
    EXPECT_TRUE(w.clear()) << "the clear is done again";
    EXPECT_EQ(NONE, recordState(w.rec));
  }
}

TEST(Clear, AnyWordInTheClearedTriesReadsClearing) {
  for (uint32_t tv : {markWord(M_CLEARED, 0), 0u, 0x12345678u, markWord(M_VERIFIED, 0), progressWord(T_PROGRAM, 3),
                      markWord(M_CLEARED, 1)}) {
    for (uint32_t a = 0; a < MARK_TRIES; a++) {
      World w;
      runTo(w, PROGRAMMING);
      put(w, markOff(M_CLEARED, a), tv);
      EXPECT_EQ(CLEARING, recordState(w.rec)) << std::hex << tv << " try " << a;
      EXPECT_EQ(CLEARING, w.boot().state);
      EXPECT_FALSE(stageFree(w.rec));
    }
  }
  World v;   // without a header that checks, it stays corrupt (another firmware's page)
  put(v, markOff(M_CLEARED, 0), markWord(M_CLEARED, 0));
  EXPECT_EQ(CORRUPT, recordState(v.rec));
}

TEST(Clear, NeverDuringATrialAndAlwaysOverEveryEndedRecord) {
  World w;
  runTo(w, TRIAL);
  const int erases = w.stage.erases + w.backup.erases;
  EXPECT_FALSE(w.clear()) << "a trial ends by confirm or revert";
  EXPECT_EQ(TRIAL, recordState(w.rec));
  EXPECT_EQ(erases, w.stage.erases + w.backup.erases);
  World c;   // a corrupt record: no mark can be read into it; spoiled and erased all the same
  c.rec.b = bytes(REC_SIZE, 5);
  EXPECT_TRUE(c.clear());
  EXPECT_EQ(NONE, recordState(c.rec));
  World e;   // nothing armed: nothing to do, the stage is left alone
  EXPECT_TRUE(e.clear());
  EXPECT_EQ(0, e.stage.erases + e.backup.erases);
}

TEST(Clear, TheStageIsFreeOnlyWhenTheRecordReadsErased) {
  for (State st : {ARMED, BACKING_UP, PROGRAMMING, VERIFYING, TRIAL}) {
    World w;
    runTo(w, st);
    EXPECT_FALSE(stageFree(w.rec)) << st;
  }
  World t;
  runTo(t, TRIAL);
  ASSERT_TRUE(signalDeadline(t.rec));
  ASSERT_EQ(REVERTED, t.boot().state);
  EXPECT_FALSE(stageFree(t.rec));
  put(t, markOff(M_CLEARED, 0), markWord(M_CLEARED, 0));
  ASSERT_EQ(CLEARING, recordState(t.rec));
  EXPECT_FALSE(stageFree(t.rec));
  World c;
  c.rec.b[200] = 0;
  EXPECT_FALSE(stageFree(c.rec)) << "corrupt";
  World n;
  EXPECT_TRUE(stageFree(n.rec));
}

// How the apply ended before the running image clears it.
enum Ending { E_CONFIRMED, E_REVERTED, E_REFUSED, E_HALTED, E_COUNT };
static const char* endingName(int e) {
  static const char* n[] = {"confirmed", "reverted", "refused", "halted"};
  return n[e];
}

static void endApply(World& w, Ending e) {
  switch (e) {
    case E_CONFIRMED:
      runTo(w, TRIAL);
      ASSERT_TRUE(confirm(w.rec));
      ASSERT_TRUE(w.mainIsNew());
      break;
    case E_REVERTED:
      ASSERT_TRUE(w.arm());
      for (uint32_t i = 0; i < TRIAL_BOOTS; i++) ASSERT_EQ(TRIAL, w.boot().state);
      ASSERT_EQ(REVERTED, w.boot().state);
      ASSERT_TRUE(w.mainIsOld());
      break;
    case E_REFUSED:
      w.stage.b[300] ^= 0x01;
      ASSERT_TRUE(w.arm());
      ASSERT_EQ(REFUSED, w.boot().state);
      ASSERT_TRUE(w.mainIsOld());
      break;
    default:   // the revert's source cannot be read, three resets running
      runTo(w, TRIAL);
      ASSERT_TRUE(signalDeadline(w.rec));
      w.backup.unreadable_page = 2;
      for (uint32_t i = 0; i < HALT_TRIES; i++) ASSERT_EQ(HALT, w.boot().action);
      ASSERT_EQ(HALTED, w.boot().state);
      w.backup.unreadable_page = -1;
      ASSERT_TRUE(w.mainIsNew());
  }
}

struct EraseCounts {
  int scenarios = 0, clearing = 0, resurrected = 0, corrupt = 0, halted = 0, stage_overwritten = 0;
};

// The running image clears the ended apply and the erase of the record is cut, leaving the page as `pattern` says.
// Then resets until steady: the running image ends whatever the record reads, and writes the stage again only once
// stageFree() says so. Optionally the stage is first overwritten with an unrelated image. Never may main be written
// again, nor a main that is not whole be started, nor the retries run on.
static void tornEraseOne(size_t ps, size_t pages, size_t len, Ending e, ErasePattern ep, size_t snap, bool torn_clear,
                         uint32_t seed, bool overwrite_stage, EraseCounts* c) {
  if (testing::Test::HasFailure()) return;   // stop at the first failing scenario
  World w(ps, pages, len, 3);
  endApply(w, e);
  if (testing::Test::HasFatalFailure()) return;
  const Policy pol = e == E_CONFIRMED ? CONFIRMS : NEVER_CONFIRMS;
  w.rec.tear_erase = true;
  w.rec.pattern = ep;
  w.rec.snap = snap;
  w.rec.snap_torn_clear = torn_clear;
  w.rec.erng = seed * 2654435761u | 1u;
  EXPECT_FALSE(w.clear());
  ASSERT_TRUE(w.pw.dead);
  w.pw.restore();
  const std::vector<uint8_t> main0 = w.main.b;
  const int main_ops = w.mainOps();
  const std::vector<uint8_t> unrelated = bytes(w.stage.b.size(), 777 + seed);
  if (overwrite_stage) w.stage.b = unrelated;
  const State after = recordState(w.rec);
  c->scenarios++;
  if (overwrite_stage) c->stage_overwritten++;
  if (after == CLEARING) c->clearing++;
  else if (after == CORRUPT) c->corrupt++;
  else if (after != NONE) c->resurrected++;
  SCOPED_TRACE(testing::Message() << endingName(e) << ", " << epName(ep) << " snap " << snap << (torn_clear ? " torn" : "")
                                  << " seed " << seed << (overwrite_stage ? ", stage overwritten" : "") << ", reads "
                                  << after);
  // A torn erase that left the cleared mark, whole or torn, over a header that checks: the loader touches nothing.
  if (ep == EP_SNAPSHOT_CLEARED && snap >= 1) {
    EXPECT_EQ(CLEARING, after);
    const int writes = w.rec.writes, regions = w.mainOps() + w.backup.erases + w.backup.programs;
    const Outcome o = w.boot();
    EXPECT_EQ(BOOT_MAIN, o.action);
    EXPECT_EQ(CLEARING, o.state);
    EXPECT_EQ(writes, w.rec.writes) << "the loader writes nothing over a cleared record";
    EXPECT_EQ(regions, w.mainOps() + w.backup.erases + w.backup.programs);
  }
  int halts = 0, dfu = 0;
  bool old_on_trial = false, reused = false, saw_halted = false;
  for (int b = 0; b < 40; b++) {
    const Outcome o = w.boot();
    if (o.state == HALTED) saw_halted = true;
    if (o.action == HALT) { halts++; continue; }
    if (o.action == DFU) { dfu++; continue; }
    const State s = recordState(w.rec);
    if (s == TRIAL) {
      if (!w.mainIsNew()) old_on_trial = true;
      if (pol == CONFIRMS) confirm(w.rec);
      continue;
    }
    if (s != NONE) { w.clear(); continue; }
    if (stageFree(w.rec) && !reused) {   // a new transfer begins: only over a record that reads erased
      for (uint8_t x : w.rec.b) ASSERT_EQ(0xFF, x);
      reused = true;
      w.stage.b = bytes(w.stage.b.size(), 999);
    }
  }
  if (saw_halted) c->halted++;
  EXPECT_EQ(main0, w.main.b) << "nothing copied into main after the clear began";
  EXPECT_EQ(main_ops, w.mainOps());
  EXPECT_EQ(0, dfu) << "main is whole: it starts";
  EXPECT_LE(halts, (int)HALT_TRIES) << "the retries are bounded";
  EXPECT_FALSE(old_on_trial) << "only the armed image runs on trial";
  EXPECT_EQ(NONE, recordState(w.rec));
  EXPECT_TRUE(reused);
}

static void tornEraseSweep(size_t ps, size_t pages, size_t len, EraseCounts* c) {
  for (int e = 0; e < E_COUNT; e++) {
    size_t history = 0;
    {
      World w(ps, pages, len, 3);
      endApply(w, (Ending)e);
      ASSERT_FALSE(testing::Test::HasFatalFailure());
      history = w.rec.history.size() + 1;   // the cleared mark's write comes next
    }
    for (bool ow : {false, true}) {
      for (size_t j = 0; j <= history; j++) {
        tornEraseOne(ps, pages, len, (Ending)e, EP_SNAPSHOT, j, false, 1, ow, c);
        tornEraseOne(ps, pages, len, (Ending)e, EP_SNAPSHOT_CLEARED, j, false, 1, ow, c);
        tornEraseOne(ps, pages, len, (Ending)e, EP_SNAPSHOT_CLEARED, j, true, (uint32_t)j + 1, ow, c);
      }
      tornEraseOne(ps, pages, len, (Ending)e, EP_HALF, 0, false, 1, ow, c);
      for (uint32_t seed = 1; seed <= 25; seed++) {
        for (ErasePattern ep : {EP_WORDS, EP_KEEP_OR_ERASE, EP_OTHER_FIELDS})
          tornEraseOne(ps, pages, len, (Ending)e, ep, 0, false, seed, ow, c);
      }
    }
  }
}

TEST(LoaderSweep, ATornEraseOfTheRecordNeverCopiesIntoMain) {
  EraseCounts c;
  tornEraseSweep(256, 16, 2000, &c);
  tornEraseSweep(4096, 4, 3 * 4096, &c);
  EXPECT_GT(c.resurrected, 0) << "some torn erases left an earlier step";
  EXPECT_GT(c.clearing, 0);
  printf("[ sweep ] torn erase: %d scenarios (%d with the stage overwritten): %d read cleared, %d an earlier step, %d "
         "corrupt, %d reached HALTED\n",
         c.scenarios, c.stage_overwritten, c.clearing, c.resurrected, c.corrupt, c.halted);
}

// --- Every earlier step left by a torn erase, field by field ---

TEST(Clear, AnEarlierStepOverSpoiledSourcesCopiesNothingAndEndsWithMainAsItWas) {
  // the confirmed image, with the record put back to programming page 3 (the cleared mark and later fields gone)
  World w;
  runTo(w, TRIAL);
  ASSERT_TRUE(confirm(w.rec));
  const std::vector<uint8_t> confirmed = w.main.b;
  ASSERT_TRUE(w.rec.history.size() > 12);
  const std::vector<uint8_t> programming = w.rec.history[1 + 8 + 1 + 3 - 1];   // arm, 8 backup pages, digest, 3 pages
  w.rec.tear_erase = true;
  w.rec.pattern = EP_SNAPSHOT;
  w.rec.snap = 1 + 8 + 1 + 3;
  EXPECT_FALSE(w.clear());
  w.pw.restore();
  ASSERT_EQ(programming, w.rec.b);
  Record r;
  ASSERT_EQ(PROGRAMMING, recordRead(w.rec, &r));
  ASSERT_EQ(3u, r.done[T_PROGRAM]);
  const int ops = w.mainOps();
  // the stage no longer checks: the revert starts; the backup no longer checks: halts, three times, then HALTED
  for (uint32_t i = 0; i < HALT_TRIES; i++) EXPECT_EQ(HALT, w.boot().action) << i;
  const Outcome o = w.boot();
  EXPECT_EQ(HALTED, o.state);
  EXPECT_EQ(BOOT_MAIN, o.action) << "main is the new image, whole";
  EXPECT_EQ(ops, w.mainOps());
  EXPECT_EQ(confirmed, w.main.b);
  EXPECT_FALSE(mayFloorRise(w.rec));
  EXPECT_TRUE(w.clear());
}

TEST(Clear, AnEarlierRevertFindsMainAlreadyOldAndCopiesNothing) {
  World w;
  ASSERT_TRUE(w.arm());
  for (uint32_t i = 0; i < TRIAL_BOOTS; i++) ASSERT_EQ(TRIAL, w.boot().state);
  ASSERT_EQ(REVERTED, w.boot().state);
  // every earlier record from verified on: verifying, trial, reverting part way, reverting whole
  const size_t h = w.rec.history.size();
  for (size_t j = 1 + 8 + 1 + 8 + 1; j < h; j++) {
    World v;
    ASSERT_TRUE(v.arm());
    for (uint32_t i = 0; i < TRIAL_BOOTS; i++) ASSERT_EQ(TRIAL, v.boot().state);
    ASSERT_EQ(REVERTED, v.boot().state);
    v.rec.tear_erase = true;
    v.rec.pattern = EP_SNAPSHOT;
    v.rec.snap = j;
    EXPECT_FALSE(v.clear());
    v.pw.restore();
    const State before = recordState(v.rec);
    const int ops = v.mainOps();
    const Outcome o = v.boot();
    EXPECT_EQ(BOOT_MAIN, o.action) << j << " " << before;
    EXPECT_EQ(REVERTED, o.state) << j << " " << before;
    EXPECT_EQ(ops, v.mainOps()) << j << " " << before;
    EXPECT_TRUE(v.mainIsOld());
  }
}

// --- HALT: bounded retries, then main if whole, else the bootloader's DFU ---

TEST(Halt, ARevertWhoseSourceNeverReadsRetriesThreeTimesThenStartsTheWholeNewImage) {
  World w;
  runTo(w, TRIAL);
  ASSERT_TRUE(signalDeadline(w.rec));
  w.backup.fail_all_reads = true;
  for (uint32_t i = 0; i < HALT_TRIES; i++) {
    const Outcome o = w.boot();
    EXPECT_EQ(HALT, o.action) << i;
    Record r;
    recordRead(w.rec, &r);
    EXPECT_EQ(i + 1, r.halts);
  }
  for (int i = 0; i < 5; i++) {   // terminal: the same answer at every reset, nothing written
    const int writes = w.rec.writes;
    const Outcome o = w.boot();
    EXPECT_EQ(HALTED, o.state);
    EXPECT_EQ(BOOT_MAIN, o.action);
    EXPECT_EQ(writes, w.rec.writes);
  }
  EXPECT_TRUE(w.mainIsNew());
  EXPECT_FALSE(mayFloorRise(w.rec));
  EXPECT_FALSE(confirm(w.rec));
  EXPECT_FALSE(stageFree(w.rec));
  EXPECT_TRUE(w.clear());
}

TEST(Halt, AHalfRestoredMainStaysInTheBootloadersDfu) {
  World w;
  runTo(w, TRIAL);
  ASSERT_TRUE(signalDeadline(w.rec));
  struct Failing : FakeRegion {   // reads whole for the check, then fails at page 4 of the copy
    using FakeRegion::FakeRegion;
    int reads = 0;
    bool read(uint32_t off, void* buf, size_t n) override {
      if (++reads > 8 && off >= 4 * ps) return false;
      return FakeRegion::read(off, buf, n);
    }
  } failing(16, 256, &w.pw);
  failing.b = w.backup.b;
  const int erases_before = w.main.erases;
  const Outcome o = Ldr::boot(w.rec, w.stage, failing, w.main);
  EXPECT_EQ(HALT, o.action);
  Record r;
  recordRead(w.rec, &r);
  EXPECT_EQ(4u, r.done[T_REVERT]);
  EXPECT_EQ(4, w.main.erases - erases_before) << "page 4's source did not read: page 4 of main is never erased";
  EXPECT_EQ(0, memcmp(w.main.b.data() + 4 * 256, w.new_main.data() + 4 * 256, 256 * 4)) << "pages 4-7 still new";
  const int ops = w.mainOps();
  int halts = 1, dfu = 0;
  for (int i = 0; i < 8; i++) {
    const Outcome p = Ldr::boot(w.rec, w.stage, failing, w.main);
    if (p.action == HALT) halts++;
    if (p.action == DFU) { dfu++; EXPECT_EQ(HALTED, p.state); }
    EXPECT_NE(BOOT_MAIN, p.action) << "main is neither image: never started";
  }
  EXPECT_EQ((int)HALT_TRIES, halts);
  EXPECT_EQ(8 - ((int)HALT_TRIES - 1), dfu);
  EXPECT_EQ(ops, w.mainOps()) << "no more of main is erased";
  EXPECT_FALSE(w.mainIsNew() || w.mainIsOld());
}

TEST(Halt, ALayoutChangedUnderTheApplyRetriesThenStartsMainUntouched) {
  World w;
  runTo(w, BACKING_UP);
  FakeRegion small(16, 512, &w.pw);   // the regions' page size changed
  small.b = w.main.b;
  for (uint32_t i = 0; i < HALT_TRIES; i++) EXPECT_EQ(HALT, Ldr::boot(w.rec, w.stage, w.backup, small).action);
  const Outcome o = Ldr::boot(w.rec, w.stage, w.backup, small);
  EXPECT_EQ(HALTED, o.state);
  EXPECT_EQ(BOOT_MAIN, o.action) << "main was never written: it is the running image";
  EXPECT_EQ(0, small.erases + small.programs);
}

TEST(Halt, AHaltEntryTheFlashRefusesEndsTheRetriesAtOnce) {
  World w;
  runTo(w, TRIAL);
  ASSERT_TRUE(signalDeadline(w.rec));
  struct NoHalts : FakePage {
    using FakePage::FakePage;
    bool write(uint32_t off, const void* buf, size_t n) override {
      if (off >= OFF_HALTS) return false;
      return FakePage::write(off, buf, n);
    }
  } rec(&w.pw);
  rec.b = w.rec.b;
  w.backup.fail_all_reads = true;
  const Outcome o = Ldr::boot(rec, w.stage, w.backup, w.main);
  EXPECT_EQ(HALTED, o.state);
  EXPECT_EQ(BOOT_MAIN, o.action) << "never a loop of resets: main is whole, so it starts";
}

TEST(Halt, ATornHaltEntryCountsNoRetryAndAFourthEntryIsCorrupt) {
  World w;
  runTo(w, TRIAL);
  ASSERT_TRUE(signalDeadline(w.rec));
  put(w, haltOff(0), 0x12345678u);
  Record r;
  ASSERT_EQ(TRIAL, recordRead(w.rec, &r));
  EXPECT_EQ(0u, r.halts);
  EXPECT_EQ(1, r.next_halt);
  for (uint32_t i = 0; i < HALT_SLOTS; i++) put(w, haltOff(i), 0);
  ASSERT_EQ(HALTED, recordRead(w.rec, &r)) << "every halt slot torn: no retry can be counted";
  World v;
  runTo(v, TRIAL);
  for (uint32_t i = 0; i <= HALT_TRIES; i++) put(v, haltOff(i), haltWord(i));
  EXPECT_EQ(CORRUPT, recordState(v.rec));
}

TEST(Loader, AStageThatChangedAfterTheBackupIsNeverProgrammed) {
  World w;
  runTo(w, PROGRAMMING);
  w.stage.b[3 * 256 + 7] ^= 0x40;   // the stage changes while main still holds the old image
  const int ops = w.mainOps();
  const Outcome o = w.boot();
  EXPECT_EQ(REVERTED, o.state);
  EXPECT_EQ(ops, w.mainOps()) << "main already holds the old pages: no copy at all";
  EXPECT_TRUE(w.mainIsOld());
}

TEST(Loader, OnlyTheArmedImageRunsOnTrial) {
  World w;
  runTo(w, TRIAL);
  w.main.b[10] ^= 0x01;   // main is no longer the image the record names
  const Outcome o = w.boot();
  EXPECT_EQ(REVERTED, o.state);
  EXPECT_TRUE(w.mainIsOld());
}

// --- The floor after an apply ends ---

TEST(Floor, ClearingAnUnconfirmedApplyHoldsTheFloorForThatBoot) {
  for (int e = 0; e < E_COUNT; e++) {
    World w;
    endApply(w, (Ending)e);
    ASSERT_FALSE(testing::Test::HasFatalFailure());
    w.reset();
    const bool confirmed = e == E_CONFIRMED;
    ASSERT_TRUE(w.clear()) << endingName(e);
    EXPECT_EQ(NONE, recordState(w.rec));
    EXPECT_EQ(confirmed, mayFloorRise(w.rec, w.run)) << endingName(e) << ": only a confirmed apply lets the floor rise";
    EXPECT_EQ(!confirmed, w.run.floor_held) << endingName(e);
  }
}

TEST(Floor, AHaltedNewImageClearedDoesNotRaiseTheFloor) {
  World w;
  endApply(w, E_HALTED);
  ASSERT_TRUE(w.mainIsNew()) << "the unconfirmed new image runs";
  w.reset();
  EXPECT_FALSE(mayFloorRise(w.rec, w.run)) << "halted";
  ASSERT_TRUE(w.clear());
  EXPECT_FALSE(mayFloorRise(w.rec, w.run)) << "cleared this boot: still held";
}

TEST(Floor, ACorruptOrPartlyClearedRecordHoldsTheFloorToo) {
  World c;   // corrupt
  c.rec.b[500] = 0;
  ASSERT_TRUE(c.clear());
  EXPECT_FALSE(mayFloorRise(c.rec, c.run));
  World r;   // a revert whose clear was cut after the cleared mark: CLEARING at the next boot
  endApply(r, E_REVERTED);
  r.pw.cut_at = r.pw.ops + 1;
  r.pw.mode = CUT_AFTER;
  EXPECT_FALSE(r.clear());
  r.pw.restore();
  r.reset();
  ASSERT_EQ(CLEARING, recordState(r.rec));
  ASSERT_TRUE(r.clear());
  EXPECT_FALSE(mayFloorRise(r.rec, r.run));
}

TEST(Floor, AUsbInstallWithNoRecordAndAConfirmedApplyMayRaiseIt) {
  World u;   // a USB install: no loader record at all, nothing cleared
  u.reset();
  EXPECT_TRUE(mayFloorRise(u.rec, u.run));
  EXPECT_TRUE(u.clear()) << "nothing to clear";
  EXPECT_TRUE(mayFloorRise(u.rec, u.run)) << "clearing an erased record holds nothing";
  World c;
  endApply(c, E_CONFIRMED);
  c.reset();
  EXPECT_TRUE(mayFloorRise(c.rec, c.run)) << "confirmed";
  ASSERT_TRUE(c.clear());
  EXPECT_TRUE(mayFloorRise(c.rec, c.run));
}

// --- The floor hold across resets: the floor page's hold (UpdFloorPage.h) ---

const uint32_t V_OLD = 1000, V_NEW = 1001, V_USB = 1002;   // each image's compiled security version

static const std::vector<uint8_t>& usbImage(const World& w) {
  static std::vector<uint8_t> v;
  if (v.size() != w.main.b.size()) v = describedImage(w.main.b.size(), 4242);
  return v;
}

static uint32_t versionOf(World& w) {
  if (w.mainIsOld()) return V_OLD;
  if (w.mainIsNew()) return V_NEW;
  if (w.main.b == usbImage(w)) return V_USB;
  return 0;
}

static bool floorValue(World& w, uint32_t* f) { return Upd::floorPageRead(w.floor, f); }

// Is the floor held for the image in main (true when that cannot be told)?
static bool heldForMain(World& w) {
  bool held = true;
  Upd::floorPageHeldFor(w.floor, w.self, &held);
  return held;
}

static bool mayRise(World& w) { return mayFloorRise(w.rec, w.run, w.floor, w.self); }
static bool raiseNow(World& w) { return raiseFloor(w.rec, w.run, w.floor, w.self, versionOf(w)); }

// The floor page with `slots` floor slots, the last at V_OLD: the old image came by USB and raised it.
static void prefillFloor(World& w, size_t slots) {
  for (uint32_t v = 1; v < slots; v++) ASSERT_TRUE(Upd::floorPageRaise(w.floor, v));
  ASSERT_TRUE(Upd::floorPageRaise(w.floor, V_OLD));
  ASSERT_EQ(slots * Upd::FLOOR_SLOT, Upd::floorPageScan(w.floor).next);
}

// The USB recovery package: the image written into main; the record page and the floor page kept (the bootloader keeps
// the pages reserved for the application's data across a serial DFU and a UF2).
static void usbInstall(World& w) { w.main.b = usbImage(w); }

// How the board stands when the sweep begins.
enum HoldStart {
  HS_HALTED,     // the new image runs, halted, never confirmed: the case the hold is for
  HS_REVERTED,   // the old image runs again
  HS_REFUSED,    // the old image runs; main never written
  HS_REAPPLY,    // the new image runs held (a halted apply cleared), and the same image is applied again and confirmed
  HS_COUNT
};
static const char* startName(int h) {
  static const char* n[] = {"halted", "reverted", "refused", "re-apply"};
  return n[h];
}

static void holdSetup(World& w, HoldStart hs, size_t prefill) {
  prefillFloor(w, prefill);
  if (testing::Test::HasFatalFailure()) return;
  switch (hs) {
    case HS_REVERTED: endApply(w, E_REVERTED); break;
    case HS_REFUSED: endApply(w, E_REFUSED); break;
    default:
      endApply(w, E_HALTED);
      if (hs == HS_REAPPLY) {
        w.reset();
        ASSERT_TRUE(w.clearHold());
        ASSERT_TRUE(heldForMain(w));
        w.stage.b = w.stage0;   // the same image staged again
      }
  }
}

struct HoldRun {
  bool confirmed = false;     // a confirm reached the record
  bool ended = false;         // the running image ended an apply
  bool held_after_confirm = false;   // a clear cut after the confirm left a record that cannot show it: held again
  bool rose_held = false;     // before the USB install, the floor reached V_NEW without a confirm
  bool saw_corrupt = false;
  bool booted_other = false;
  int halts = 0;
  bool pre_readable = false, pre_held = false;
  uint32_t pre_floor = 0;
  State pre_state = CORRUPT;
  bool post_readable = false, post_held = false;
  uint32_t post_floor = 0;
  long ops = 0;
};

// One boot of the running image as a loader-path firmware makes it: on trial it confirms (and so releases any hold),
// it raises its floor when it may, ends an apply that has ended, and asks again.
static void holdImageBoot(World& w, bool rearm, HoldRun& out) {
  w.reset();
  const State s = recordState(w.rec);
  if (w.pw.dead) return;
  if (s == CORRUPT) out.saw_corrupt = true;
  if (s == TRIAL) {
    confirm(w.rec, w.floor);
    if (w.pw.dead) return;
  }
  const State c = recordState(w.rec);
  if (w.pw.dead) return;
  if (c == CONFIRMED) out.confirmed = true;
  raiseNow(w);
  if (w.pw.dead) return;
  if (c == NONE) {
    if (rearm && !out.ended && !out.confirmed) w.arm();
    return;
  }
  if (c == TRIAL) return;
  if (out.confirmed && c != CONFIRMED) out.held_after_confirm = true;
  out.ended = true;
  w.clearHold();
  if (w.pw.dead) return;
  raiseNow(w);
}

static void checkRose(World& w, HoldRun& out) {
  uint32_t f;
  if (floorValue(w, &f) && f >= V_NEW && !out.confirmed) out.rose_held = true;
}

// From the start, resets until the board is steady with a power cut at operation `cut_at` (0: none), then a USB
// install of a third image and resets again.
static HoldRun holdRun(World& w, HoldStart hs, long cut_at, CutMode mode) {
  HoldRun out;
  w.pw.cut_at = cut_at;
  w.pw.mode = mode;
  for (int b = 0; b < 12; b++) {
    if (w.pw.dead) w.pw.restore();
    checkRose(w, out);
    const Outcome o = w.boot();
    if (w.pw.dead) continue;
    if (o.action != BOOT_MAIN) { out.halts++; continue; }
    if (!w.mainIsNew() && !w.mainIsOld()) { out.booted_other = true; continue; }
    holdImageBoot(w, hs == HS_REAPPLY, out);
  }
  if (w.pw.dead) w.pw.restore();
  checkRose(w, out);
  out.pre_readable = floorValue(w, &out.pre_floor);
  out.pre_held = heldForMain(w);
  out.pre_state = recordState(w.rec);
  usbInstall(w);
  for (int b = 0; b < 4; b++) {
    if (w.pw.dead) w.pw.restore();
    const Outcome o = w.boot();
    if (w.pw.dead) continue;
    if (o.action != BOOT_MAIN || versionOf(w) != V_USB) { out.halts++; continue; }
    w.reset();
    raiseNow(w);
  }
  if (w.pw.dead) w.pw.restore();
  out.post_readable = floorValue(w, &out.post_floor);
  out.post_held = Upd::floorPageScan(w.floor).held;
  out.ops = w.pw.ops;
  return out;
}

struct HoldCounts {
  int scenarios = 0, floor_cuts = 0, floor_torn_words = 0, unreadable = 0, compactions = 0;
};

static void holdOne(HoldStart hs, size_t prefill, long n, CutMode mode, int tv, uint32_t tw, uint32_t seed,
                    HoldCounts* c, uint32_t* words) {
  World w;
  holdSetup(w, hs, prefill);
  if (testing::Test::HasFatalFailure()) return;
  const int erases0 = w.floor.erases;
  w.floor.cut_hit = false;
  w.pw.tv = (TornValue)tv;
  w.pw.tear_word = tw;
  w.pw.rng = 0x9E3779B9u * (uint32_t)(n * 7 + seed) + tw;
  const HoldRun r = holdRun(w, hs, n == 0 ? 0 : w.pw.ops + n, mode);
  if (w.pw.cut_record_write && w.pw.cut_words > *words) *words = w.pw.cut_words;
  SCOPED_TRACE(testing::Message() << startName(hs) << ", " << prefill << " floor slots, cut at op " << n << " "
                                  << (mode == CUT_WORD ? "torn word" : modeName(mode))
                                  << (mode == CUT_WORD ? tvName(tv) : "") << " word " << tw
                                  << (w.floor.cut_hit ? ", on the floor page" : ""));
  c->scenarios++;
  if (w.floor.cut_hit) c->floor_cuts++;
  if (w.floor.cut_hit && mode == CUT_WORD) c->floor_torn_words++;
  if (w.floor.erases > erases0) c->compactions++;
  EXPECT_FALSE(r.booted_other);
  EXPECT_EQ(0, r.halts);
  EXPECT_FALSE(r.rose_held) << "the floor rose to an image never confirmed on the loader path";
  if (!r.pre_readable || !r.post_readable) {   // only a cut in a write or erase of the floor page leaves it unreadable
    c->unreadable++;
    EXPECT_TRUE(w.floor.cut_hit);
    EXPECT_FALSE(r.post_readable) << "nothing heals an unreadable page; no install passes";
    EXPECT_FALSE(r.post_floor >= V_NEW);
    if (!r.pre_readable) {
      EXPECT_TRUE(r.pre_held) << "fail closed: held";
      return;
    }
  }
  EXPECT_EQ(NONE, r.pre_state) << "the apply ends with the record cleared";
  const bool reapplied = hs == HS_REAPPLY && r.confirmed;
  if (hs == HS_REAPPLY && !r.confirmed) EXPECT_TRUE(r.saw_corrupt) << "only a torn arm ends the re-apply unconfirmed";
  EXPECT_EQ(reapplied ? V_NEW : V_OLD, r.pre_floor);
  if (reapplied && r.held_after_confirm) EXPECT_TRUE(r.pre_held) << "held again, over a floor that already rose";
  else EXPECT_EQ(!reapplied, r.pre_held) << (reapplied ? "the confirm released the hold" : "held across every reset");
  if (hs == HS_HALTED || hs == HS_REAPPLY) EXPECT_TRUE(w.mainIsNew() || w.main.b == usbImage(w));
  if (!r.post_readable) return;
  EXPECT_EQ(V_USB, r.post_floor) << "a USB install ends the hold, and its floor rises";
  EXPECT_FALSE(r.post_held);
}

static void holdSweep(HoldStart hs, size_t prefill, HoldCounts* c) {
  long total;
  {
    World w;
    holdSetup(w, hs, prefill);
    ASSERT_FALSE(testing::Test::HasFatalFailure());
    const long base = w.pw.ops;
    total = holdRun(w, hs, 0, CUT_BEFORE).ops - base;
  }
  ASSERT_GT(total, 4);
  for (long n = 1; n <= total; n++) {
    for (CutMode m : {CUT_BEFORE, CUT_TORN, CUT_AFTER}) {
      if (testing::Test::HasFailure()) return;
      uint32_t words = 1;
      holdOne(hs, prefill, n, m, TV_RANDOM, 0, 1, c, &words);
    }
    for (int tv = 0; tv < TV_COUNT; tv++) {
      uint32_t words = 1;
      for (uint32_t tw = 0; tw < words; tw++) {
        if (testing::Test::HasFailure()) return;
        holdOne(hs, prefill, n, CUT_WORD, tv, tw, 1, c, &words);
      }
    }
  }
}

TEST(LoaderSweep, TheFloorHoldSurvivesEveryCutAndEndsOnlyByConfirmOrUsb) {
  HoldCounts c;
  // 1 slot: room everywhere; 252: the release appends and the raise after it erases; 254: the release erases
  for (size_t prefill : {(size_t)1, (size_t)252, (size_t)254})
    for (int hs = 0; hs < HS_COUNT; hs++) holdSweep((HoldStart)hs, prefill, &c);
  EXPECT_GT(c.floor_torn_words, 0);
  EXPECT_GT(c.compactions, 0);
  printf("[ sweep ] floor hold: %d scenarios, %d cutting a floor-page write or erase (%d of them torn words), %d "
         "leaving it unreadable, %d compacting the floor page\n",
         c.scenarios, c.floor_cuts, c.floor_torn_words, c.unreadable, c.compactions);
}

// The floor page's compacting erase torn, leaving the page as each torn-erase pattern says (an earlier set of slots
// resurrected, words kept, erased, random or turned into other slots' values): a hold may come back, never go early.
TEST(LoaderSweep, ATornEraseOfTheFloorPageNeverLetsTheFloorRiseUnconfirmed) {
  int scenarios = 0, unreadable = 0, torn = 0;
  for (HoldStart hs : {HS_HALTED, HS_REAPPLY}) {
    for (int ep = 0; ep < EP_COUNT; ep++) {
      const bool snapshots = ep == EP_SNAPSHOT || ep == EP_SNAPSHOT_CLEARED;
      // snapshots: the page after none to 8 of the prefilled raises, and after each of the last ones and the hold
      for (size_t j = 0; j < (snapshots ? 260u : 25u); j = (snapshots && j == 8) ? 240 : j + 1) {
        if (testing::Test::HasFailure()) return;
        World w;
        holdSetup(w, hs, 254);
        ASSERT_FALSE(testing::Test::HasFatalFailure());
        w.floor.tear_erase = true;
        w.floor.pattern = (ErasePattern)ep;
        w.floor.snap = snapshots ? j : 0;
        w.floor.erng = (uint32_t)(j + 1) * 2654435761u | 1u;
        const HoldRun r = holdRun(w, hs, 0, CUT_BEFORE);
        SCOPED_TRACE(testing::Message() << startName(hs) << ", " << epName(ep) << " " << j);
        scenarios++;
        if (w.floor.cut_hit) torn++;
        EXPECT_FALSE(r.rose_held) << "the floor rose to an image never confirmed on the loader path";
        EXPECT_EQ(0, r.halts);
        if (!r.post_readable) { unreadable++; continue; }
        EXPECT_EQ(V_USB, r.post_floor);
        EXPECT_FALSE(r.post_held);
      }
    }
  }
  EXPECT_GT(torn, 0);
  printf("[ sweep ] floor page torn erase: %d scenarios (%d tore an erase), %d left unreadable\n", scenarios, torn,
         unreadable);
}

TEST(FloorHold, AHaltedImageStaysHeldAcrossResetsUntilAUsbInstall) {
  World w;
  holdSetup(w, HS_HALTED, 1);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  w.reset();
  ASSERT_TRUE(w.clearHold());
  EXPECT_TRUE(w.run.floor_held) << "the one-boot hold is kept";
  EXPECT_FALSE(mayRise(w));
  for (int b = 0; b < 6; b++) {
    w.reset();
    ASSERT_EQ(BOOT_MAIN, w.boot().action);
    ASSERT_TRUE(w.mainIsNew());
    EXPECT_EQ(NONE, recordState(w.rec)) << "the record reads like a USB install";
    EXPECT_TRUE(mayFloorRise(w.rec, w.run)) << "the record alone would let it rise";
    EXPECT_FALSE(mayRise(w)) << "reset " << b;
    EXPECT_FALSE(raiseNow(w));
    uint32_t f;
    ASSERT_TRUE(floorValue(w, &f));
    EXPECT_EQ(V_OLD, f);
  }
  usbInstall(w);
  w.reset();
  ASSERT_EQ(BOOT_MAIN, w.boot().action);
  EXPECT_TRUE(mayRise(w));
  ASSERT_TRUE(raiseNow(w));
  uint32_t f;
  ASSERT_TRUE(floorValue(w, &f));
  EXPECT_EQ(V_USB, f);
  EXPECT_FALSE(Upd::floorPageScan(w.floor).held);
}

TEST(FloorHold, AConfirmOnTheLoaderPathReleasesTheHoldInThatBoot) {
  World w;
  holdSetup(w, HS_REAPPLY, 1);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  w.reset();
  ASSERT_TRUE(w.arm());
  ASSERT_EQ(TRIAL, w.boot().state);
  ASSERT_TRUE(w.mainIsNew());
  w.reset();
  EXPECT_FALSE(mayRise(w)) << "on trial";
  ASSERT_TRUE(confirm(w.rec, w.floor));
  EXPECT_FALSE(heldForMain(w)) << "the confirm released the hold";
  EXPECT_TRUE(mayRise(w)) << "before the record is cleared";
  ASSERT_TRUE(raiseNow(w));
  uint32_t f;
  ASSERT_TRUE(floorValue(w, &f));
  EXPECT_EQ(V_NEW, f);
  ASSERT_TRUE(w.clearHold());
  EXPECT_FALSE(w.run.floor_held);
}

TEST(FloorHold, AClearOverAConfirmedRecordEndsAHoldTheConfirmLeft) {
  World w;
  holdSetup(w, HS_REAPPLY, 1);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  w.reset();
  ASSERT_TRUE(w.arm());
  ASSERT_EQ(TRIAL, w.boot().state);
  ASSERT_TRUE(confirm(w.rec)) << "the mark only: the power went before the release";
  w.reset();
  ASSERT_EQ(CONFIRMED, recordState(w.rec));
  EXPECT_FALSE(mayRise(w)) << "still held";
  ASSERT_TRUE(w.clearHold());
  EXPECT_FALSE(heldForMain(w));
  w.reset();
  ASSERT_TRUE(raiseNow(w));
  uint32_t f;
  ASSERT_TRUE(floorValue(w, &f));
  EXPECT_EQ(V_NEW, f);
}

TEST(FloorHold, TheHoldIsWrittenBeforeTheRecordIsTouched) {
  World w;
  holdSetup(w, HS_HALTED, 1);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  const std::vector<uint8_t> rec0 = w.rec.b;
  w.reset();
  w.pw.cut_at = w.pw.ops + 1;   // the hold's write is the first operation of the clear
  w.pw.mode = CUT_BEFORE;
  EXPECT_FALSE(w.clearHold());
  EXPECT_TRUE(w.floor.cut_hit) << "the floor page is written first";
  w.pw.restore();
  EXPECT_EQ(rec0, w.rec.b) << "the record untouched";
  w.reset();
  EXPECT_EQ(HALTED, recordState(w.rec));
  EXPECT_FALSE(mayRise(w)) << "the record holds the floor until the hold is written";
  ASSERT_TRUE(w.clearHold());
  w.reset();
  EXPECT_FALSE(mayRise(w));
}

TEST(FloorHold, ATornHoldReadsHeldAndTheRecordStays) {
  for (int tv = 0; tv < TV_COUNT; tv++) {
    for (uint32_t tw = 0; tw < 4; tw++) {
      World w;
      holdSetup(w, HS_HALTED, 1);
      ASSERT_FALSE(testing::Test::HasFatalFailure());
      w.reset();
      w.pw.cut_at = w.pw.ops + 1;
      w.pw.mode = CUT_WORD;
      w.pw.tv = (TornValue)tv;
      w.pw.tear_word = tw;
      w.pw.rng = 77 + tw;
      EXPECT_FALSE(w.clearHold());
      w.pw.restore();
      SCOPED_TRACE(testing::Message() << tvName(tv) << " word " << tw);
      for (int b = 0; b < 4; b++) {   // the torn hold, at every later boot
        w.reset();
        ASSERT_EQ(BOOT_MAIN, w.boot().action);
        EXPECT_FALSE(mayRise(w)) << "a torn hold is held, never released";
        EXPECT_FALSE(raiseNow(w));
        w.clearHold();
      }
      if (tv == TV_SAME && tw == 3) {   // the last word whole: the hold was written
        EXPECT_EQ(NONE, recordState(w.rec));
        continue;
      }
      EXPECT_TRUE(heldForMain(w));
      uint32_t f;
      if (!floorValue(w, &f)) EXPECT_EQ(HALTED, recordState(w.rec)) << "no hold can be read: the record stays";
    }
  }
}

TEST(FloorHold, AnImageThatCannotNameItselfNeitherClearsNorRaises) {
  World w;
  holdSetup(w, HS_HALTED, 1);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  w.self.fail = true;
  w.reset();
  EXPECT_FALSE(w.clearHold());
  EXPECT_EQ(HALTED, recordState(w.rec));
  EXPECT_FALSE(mayRise(w));
  w.self.fail = false;
  ASSERT_TRUE(w.clearHold());
  w.self.fail = true;
  w.reset();
  EXPECT_FALSE(mayRise(w)) << "a hold is on and the image cannot say it is another";
}

TEST(FloorHold, TheOldImageRunningAgainIsHeldTooAndAConfirmedApplyEndsIt) {
  World w;
  holdSetup(w, HS_REVERTED, 1);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  w.reset();
  ASSERT_TRUE(w.clearHold());
  w.reset();
  EXPECT_FALSE(mayRise(w)) << "never confirmed here either; its floor rose when it came";
  w.stage.b = w.stage0;   // the new image again, applied and confirmed this time
  ASSERT_TRUE(w.arm());
  ASSERT_EQ(TRIAL, w.boot().state);
  w.reset();
  ASSERT_TRUE(confirm(w.rec, w.floor));
  ASSERT_TRUE(raiseNow(w));
  ASSERT_TRUE(w.clearHold());
  uint32_t f;
  ASSERT_TRUE(floorValue(w, &f));
  EXPECT_EQ(V_NEW, f);
  w.reset();
  EXPECT_TRUE(mayRise(w));
}

// --- A USB install over an apply ---
// The bootloader keeps the record page across a serial DFU and a UF2, so a USB install leaves the record as it was. The
// loader recognises a whole self-described image in main that is neither image the record names, ends the apply and
// starts it: where it would halt or stay in DFU, and before it writes main.

// A serial DFU of `img`: the pages it covers erased and written, every other page of main, the record and the floor
// page left as they were. Returns main as installed.
static std::vector<uint8_t> installUsb(World& w, const std::vector<uint8_t>& img) {
  const size_t end = (img.size() + w.ps - 1) / w.ps * w.ps;
  std::fill(w.main.b.begin(), w.main.b.begin() + end, 0xFF);
  memcpy(w.main.b.data(), img.data(), img.size());
  return w.main.b;
}

// The revert's source reads whole for its check, then fails at page 4 of the copy and at every read after.
struct FailingBackup : FakeRegion {
  using FakeRegion::FakeRegion;
  int reads = 0;
  bool read(uint32_t off, void* buf, size_t n) override {
    if (++reads > 8 && off >= 4 * ps) return false;
    return FakeRegion::read(off, buf, n);
  }
};

// Self-described old and new images (2000 bytes each, 256-byte pages), the new one on trial past its deadline, and the
// revert halted at page 4: pages 0-3 old, 4-7 new. After `halts` resets with the failing source; HALT_TRIES of them
// bring HALTED, where main is neither image: DFU.
static void halfRestored(World& w, FailingBackup& failing, uint32_t halts) {
  runTo(w, TRIAL);
  ASSERT_TRUE(signalDeadline(w.rec));
  failing.b = w.backup.b;
  for (uint32_t i = 0; i < halts; i++)
    ASSERT_EQ(HALT, Ldr::boot(w.rec, w.stage, failing, w.main).action) << i;
  ASSERT_FALSE(w.mainIsNew() || w.mainIsOld());
  if (halts >= HALT_TRIES) {
    const Outcome o = w.boot();
    ASSERT_EQ(DFU, o.action);
    ASSERT_EQ(HALTED, o.state);
  }
}

static World* describedWorld(size_t old_len = 2000) {
  World* w = new World();
  w->describe(old_len);
  return w;
}

static const std::vector<uint8_t>& usbC() {
  static const std::vector<uint8_t> c = describedImage(1500, 77);
  return c;
}

static bool pageErased(const FakeRegion& g, uint32_t page) {
  for (size_t i = page * g.ps; i < (page + 1) * g.ps; i++)
    if (g.b[i] != 0xFF) return false;
  return true;
}

TEST(Usb, ABoardInDfuStartsAUsbInstallAndTheApplyEnds) {
  std::unique_ptr<World> w(describedWorld());
  FailingBackup failing(16, 256, &w->pw);
  halfRestored(*w, failing, HALT_TRIES);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  const std::vector<uint8_t> installed = installUsb(*w, usbC());
  ASSERT_EQ(HALTED, recordState(w->rec)) << "the install leaves the record";
  const int ops = w->mainOps();
  const Outcome o = w->boot();
  EXPECT_EQ(BOOT_MAIN, o.action);
  EXPECT_EQ(NONE, o.state);
  EXPECT_EQ(NONE, recordState(w->rec)) << "the apply ended";
  EXPECT_EQ(installed, w->main.b);
  EXPECT_EQ(ops, w->mainOps()) << "main is never written";
  EXPECT_TRUE(pageErased(w->stage, 0)) << "cleared in the clear's order: the stage spoiled";
  EXPECT_TRUE(pageErased(w->backup, 0)) << "and the backup";
  EXPECT_TRUE(stageFree(w->rec));
  w->reset();
  EXPECT_TRUE(mayFloorRise(w->rec, w->run, w->floor, w->self)) << "a USB install: its floor may rise";
  const Outcome again = w->boot();
  EXPECT_EQ(BOOT_MAIN, again.action);
  EXPECT_EQ(NONE, again.state);
}

TEST(Usb, AnImageThatDoesNotDescribeItselfStaysInDfu) {
  std::unique_ptr<World> w(describedWorld());
  FailingBackup failing(16, 256, &w->pw);
  halfRestored(*w, failing, HALT_TRIES);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  installUsb(*w, bytes(1500, 78));
  const std::vector<uint8_t> rec = w->rec.b;
  for (int i = 0; i < 3; i++) {
    const Outcome o = w->boot();
    EXPECT_EQ(DFU, o.action);
    EXPECT_EQ(HALTED, o.state);
  }
  EXPECT_EQ(rec, w->rec.b) << "nothing written";
}

// The self-description, field by field: only a whole one is a USB install.
TEST(Usb, OnlyAWholeSelfDescriptionIsAUsbInstall) {
  const std::vector<uint8_t> c = usbC();
  const uint32_t len = (uint32_t)(c.size() - IMG_TRAILER_LEN);
  auto setWord = [](std::vector<uint8_t>& v, size_t off, uint32_t x) { memcpy(v.data() + off, &x, 4); };
  // A trailer that checks for `n` bytes of v, written at n (v grown as needed).
  auto retrail = [](std::vector<uint8_t>& v, uint32_t n) {
    if (v.size() < n + IMG_TRAILER_LEN) v.resize(n + IMG_TRAILER_LEN, 0xFF);
    uint8_t t[IMG_TRAILER_LEN];
    Dep::sha256(v.data(), n, t);
    const uint32_t tm = IMG_END_MAGIC;
    memcpy(t + 32, &tm, 4);
    memcpy(t + 36, &n, 4);
    const uint32_t tc = Dep::markerCrc32(t, 40);
    memcpy(t + 40, &tc, 4);
    memcpy(v.data() + n, t, IMG_TRAILER_LEN);
  };
  struct Case { const char* what; std::vector<uint8_t> img; bool whole; };
  std::vector<Case> cases;
  cases.push_back({"whole", c, true});
  cases.push_back({"erased", std::vector<uint8_t>(16 * 256, 0xFF), false});
  cases.push_back({"garbage", bytes(1500, 79), false});
  {
    std::vector<uint8_t> v = c;
    v[700] ^= 0x01;
    cases.push_back({"a byte of the image changed", v, false});
  }
  {
    std::vector<uint8_t> v = c;
    v[len + 5] ^= 0x01;
    cases.push_back({"the trailer's hash changed", v, false});
  }
  {
    std::vector<uint8_t> v = c;
    setWord(v, len + 32, 0x12345678u);
    cases.push_back({"the trailer's magic torn", v, false});
  }
  {
    std::vector<uint8_t> v = c;
    setWord(v, len + 40, 0);
    cases.push_back({"the trailer's crc torn", v, false});
  }
  {
    std::vector<uint8_t> v = c;   // the trailer names another length, its crc made to check
    setWord(v, len + 36, len - 4);
    setWord(v, len + 40, Dep::markerCrc32(v.data() + len, 40));
    cases.push_back({"the trailer names another length", v, false});
  }
  {
    std::vector<uint8_t> v = c;
    setWord(v, IMG_DESC_OFF, IMG_MAGIC ^ 1);
    retrail(v, len);
    cases.push_back({"the descriptor's magic", v, false});
  }
  {
    std::vector<uint8_t> v(16 * 256);   // a length past main's end
    v = bytes(16 * 256, 80);
    setWord(v, IMG_DESC_OFF, IMG_MAGIC);
    setWord(v, IMG_DESC_OFF + 4, 16 * 256 + 64);
    cases.push_back({"a length past main's end", v, false});
  }
  {
    std::vector<uint8_t> v = bytes(16 * 256, 81);   // the trailer would run past main's end
    setWord(v, IMG_DESC_OFF, IMG_MAGIC);
    setWord(v, IMG_DESC_OFF + 4, 16 * 256 - 44);
    cases.push_back({"a trailer past main's end", v, false});
  }
  {
    std::vector<uint8_t> v = bytes(16 * 256 - IMG_TRAILER_LEN, 82);   // the largest: the trailer ends at main's end
    setWord(v, IMG_DESC_OFF, IMG_MAGIC);
    setWord(v, IMG_DESC_OFF + 4, 16 * 256 - IMG_TRAILER_LEN);
    retrail(v, 16 * 256 - IMG_TRAILER_LEN);
    cases.push_back({"the largest, whole", v, true});
  }
  {
    std::vector<uint8_t> v = bytes(1501, 83);   // an unaligned length, its trailer checking
    setWord(v, IMG_DESC_OFF, IMG_MAGIC);
    setWord(v, IMG_DESC_OFF + 4, 1501);
    retrail(v, 1501);
    cases.push_back({"an unaligned length", v, false});
  }
  {
    std::vector<uint8_t> v = bytes(1500, 84);   // a length shorter than the descriptor: a trailer of nothing at 0
    setWord(v, IMG_DESC_OFF, IMG_MAGIC);
    setWord(v, IMG_DESC_OFF + 4, 0);
    retrail(v, 0);
    cases.push_back({"a length inside the descriptor", v, false});
  }
  for (const Case& k : cases) {
    SCOPED_TRACE(k.what);
    std::unique_ptr<World> w(describedWorld());
    FailingBackup failing(16, 256, &w->pw);
    halfRestored(*w, failing, HALT_TRIES);
    ASSERT_FALSE(testing::Test::HasFatalFailure());
    const std::vector<uint8_t> installed = installUsb(*w, k.img);
    const std::vector<uint8_t> rec = w->rec.b;
    static uint8_t tb[PAGE_MAX];
    EXPECT_EQ(k.whole, selfDescribed(w->main, tb));
    const Outcome o = w->boot();
    EXPECT_EQ(installed, w->main.b);
    if (k.whole) {
      EXPECT_EQ(BOOT_MAIN, o.action);
      EXPECT_EQ(NONE, recordState(w->rec));
    } else {
      EXPECT_EQ(DFU, o.action);
      EXPECT_EQ(rec, w->rec.b) << "nothing written";
    }
  }
}

TEST(Usb, AUsbImageEqualToAnImageTheRecordNamesTakesTheHaltedPath) {
  {   // the new image: it starts, the record stays halted, and the running image ends it with a hold in its own name
    std::unique_ptr<World> w(describedWorld());
    FailingBackup failing(16, 256, &w->pw);
    halfRestored(*w, failing, HALT_TRIES);
    ASSERT_FALSE(testing::Test::HasFatalFailure());
    installUsb(*w, w->image);
    ASSERT_TRUE(w->mainIsNew());
    const int writes = w->rec.writes;
    const Outcome o = w->boot();
    EXPECT_EQ(BOOT_MAIN, o.action);
    EXPECT_EQ(HALTED, o.state);
    EXPECT_EQ(writes, w->rec.writes) << "the loader does not end it";
    w->reset();
    EXPECT_FALSE(mayFloorRise(w->rec, w->run, w->floor, w->self));
    ASSERT_TRUE(w->clearHold());
    w->reset();
    EXPECT_FALSE(mayFloorRise(w->rec, w->run, w->floor, w->self)) << "still never confirmed: held";
  }
  {   // the old pages exactly as backed up: the old image, whole by the record
    std::unique_ptr<World> w(describedWorld());
    FailingBackup failing(16, 256, &w->pw);
    halfRestored(*w, failing, HALT_TRIES);
    ASSERT_FALSE(testing::Test::HasFatalFailure());
    w->main.b = w->old_main;
    const int writes = w->rec.writes;
    const Outcome o = w->boot();
    EXPECT_EQ(BOOT_MAIN, o.action);
    EXPECT_EQ(HALTED, o.state);
    EXPECT_EQ(writes, w->rec.writes);
  }
  {   // the old image installed by USB, its last page's tail erased: not the pages backed up, so a USB install
    std::unique_ptr<World> w(describedWorld(1900));
    FailingBackup failing(16, 256, &w->pw);
    halfRestored(*w, failing, HALT_TRIES);
    ASSERT_FALSE(testing::Test::HasFatalFailure());
    const std::vector<uint8_t> installed = installUsb(*w, describedImage(1900, 31));
    ASSERT_NE(0, memcmp(installed.data(), w->old_main.data(), 8 * 256));
    const Outcome o = w->boot();
    EXPECT_EQ(BOOT_MAIN, o.action);
    EXPECT_EQ(NONE, recordState(w->rec));
    EXPECT_EQ(installed, w->main.b);
  }
}

TEST(Usb, AUsbInstallBetweenHaltRetriesIsNeverWrittenOver) {
  std::unique_ptr<World> w(describedWorld());
  FailingBackup failing(16, 256, &w->pw);
  halfRestored(*w, failing, 1);
  ASSERT_FALSE(testing::Test::HasFatalFailure());
  Record r;
  ASSERT_EQ(REVERTING, recordRead(w->rec, &r));
  ASSERT_EQ(1u, r.halts);
  const std::vector<uint8_t> installed = installUsb(*w, usbC());
  const int ops = w->mainOps();
  const Outcome o = w->boot();   // the revert's source reads again: the revert would go on over the install
  EXPECT_EQ(BOOT_MAIN, o.action);
  EXPECT_EQ(NONE, recordState(w->rec));
  EXPECT_EQ(installed, w->main.b);
  EXPECT_EQ(ops, w->mainOps());
}

TEST(Usb, AUsbInstallDuringAnApplyIsNeverWrittenOver) {
  // a shorter image, and one as long as the old image (the revert's source) but not it
  const std::vector<uint8_t> same_len = describedImage(2000, 99);
  for (const std::vector<uint8_t>* img : {&usbC(), &same_len})
  for (State st : {PROGRAMMING, VERIFYING, TRIAL, REVERTING}) {
    SCOPED_TRACE(testing::Message() << st << " " << img->size());
    std::unique_ptr<World> w(describedWorld());
    if (st == REVERTING) {
      runTo(*w, TRIAL);
      ASSERT_TRUE(signalDeadline(w->rec));
    }
    runTo(*w, st);
    if (st == PROGRAMMING || st == REVERTING) {   // three pages copied
      for (int i = 0; i < 3; i++) {
        w->rec.stop = true;
        w->rec.stop_state = st;
        w->boot();
        w->pw.restore();
      }
      w->rec.stop = false;
      ASSERT_EQ(st, recordState(w->rec));
    }
    const std::vector<uint8_t> installed = installUsb(*w, *img);
    const int ops = w->mainOps();
    const Outcome o = w->boot();
    EXPECT_EQ(BOOT_MAIN, o.action);
    EXPECT_EQ(NONE, recordState(w->rec));
    EXPECT_EQ(installed, w->main.b);
    EXPECT_EQ(ops, w->mainOps()) << "main is never written";
  }
}

TEST(Usb, ARevertPartWayIsNotTakenForAUsbInstall) {
  // the old image fits in pages 0-2: once three pages are restored, main holds it whole, the new image's pages after it
  std::unique_ptr<World> w(describedWorld(600));
  runTo(*w, TRIAL);
  ASSERT_TRUE(signalDeadline(w->rec));
  runTo(*w, REVERTING);
  for (int i = 0; i < 4; i++) {
    w->rec.stop = true;
    w->rec.stop_state = REVERTING;
    w->boot();
    w->pw.restore();
  }
  w->rec.stop = false;
  Record r;
  ASSERT_EQ(REVERTING, recordRead(w->rec, &r));
  ASSERT_EQ(4u, r.done[T_REVERT]);
  static uint8_t tb[PAGE_MAX];
  ASSERT_TRUE(selfDescribed(w->main, tb)) << "the old image, whole, in the restored pages";
  ASSERT_FALSE(w->mainIsOld());
  const int stage_erases = w->stage.erases;
  const Outcome o = w->boot();
  EXPECT_EQ(REVERTED, o.state) << "the revert goes on";
  EXPECT_TRUE(w->mainIsOld()) << "byte-identical, the pages after the old image included";
  EXPECT_EQ(stage_erases, w->stage.erases) << "the loader cleared nothing";

  // the same revert halted there (its source unreadable): main holds the old image whole, so it starts, not DFU
  std::unique_ptr<World> v(describedWorld(600));
  runTo(*v, TRIAL);
  ASSERT_TRUE(signalDeadline(v->rec));
  runTo(*v, REVERTING);
  for (int i = 0; i < 4; i++) {
    v->rec.stop = true;
    v->rec.stop_state = REVERTING;
    v->boot();
    v->pw.restore();
  }
  v->rec.stop = false;
  v->backup.fail_all_reads = true;
  const std::vector<uint8_t> main0 = v->main.b;
  const Outcome h = v->boot();
  EXPECT_EQ(BOOT_MAIN, h.action);
  EXPECT_EQ(NONE, recordState(v->rec));
  EXPECT_EQ(main0, v->main.b);
  EXPECT_EQ(0, memcmp(v->main.b.data(), v->old_main.data(), 600)) << "the old image runs";
}

// A power cut at every operation of the loader's clear after a USB install (cut before, torn, after, or tearing a word
// with each kind of value), a torn erase of the record in each pattern, and two cuts. The running image ends whatever
// record it finds, with the floor page. Never may main be written, nor DFU or a halt follow the install, and the record
// ends erased. The USB image's floor rises, or stays held in its name where a cut left the record being cleared (the
// running image cannot tell who began that clear, so it holds): never a floor risen while the page holds it.
struct UsbCounts {
  int scenarios = 0, torn_words = 0, torn_erases = 0, two_cuts = 0, held = 0, risen = 0, unreadable = 0;
};

static void usbOne(long n, CutMode mode, int tv, uint32_t tw, ErasePattern ep, bool tear, uint32_t seed, long gap,
                   UsbCounts* c) {
  if (testing::Test::HasFailure()) return;
  std::unique_ptr<World> w(describedWorld());
  FailingBackup failing(16, 256, &w->pw);
  halfRestored(*w, failing, HALT_TRIES);
  if (testing::Test::HasFatalFailure()) return;
  for (uint32_t v = 1; v < 3; v++) ASSERT_TRUE(Upd::floorPageRaise(w->floor, v));
  const std::vector<uint8_t> installed = installUsb(*w, usbC());
  const int ops = w->mainOps();
  w->pw.cut_at = n ? w->pw.ops + n : 0;
  w->pw.mode = mode;
  w->pw.tv = (TornValue)tv;
  w->pw.tear_word = tw;
  w->pw.rng = 0x9E3779B9u * (uint32_t)(n * 7 + seed) + tw;
  w->rec.tear_erase = tear;
  w->rec.pattern = ep;
  w->rec.erng = seed * 2654435761u | 1u;
  bool second = gap == 0;
  int dfu = 0, halts = 0, other = 0;
  for (int b = 0; b < 16; b++) {
    if (w->pw.dead) {
      w->pw.restore();
      if (!second) { second = true; w->pw.cut_at = w->pw.ops + gap; w->pw.mode = mode; }
    }
    const Outcome o = w->boot();
    if (w->pw.dead) continue;
    if (o.action == DFU) { dfu++; continue; }
    if (o.action == HALT) { halts++; continue; }
    if (w->main.b != installed) { other++; continue; }
    w->reset();   // the USB image runs: it raises its floor when it may, and ends any record it finds
    const State s = recordState(w->rec);
    if (w->pw.dead) continue;
    if (s != NONE && s != TRIAL) w->clearHold();
    if (w->pw.dead) continue;
    raiseFloor(w->rec, w->run, w->floor, w->self, V_USB);
  }
  if (w->pw.dead) w->pw.restore();
  SCOPED_TRACE(testing::Message() << "cut at op " << n << " " << (mode == CUT_WORD ? "torn word " : modeName(mode))
                                  << (mode == CUT_WORD ? tvName(tv) : "") << " word " << tw
                                  << (tear ? " torn erase " : "") << (tear ? epName(ep) : "") << " gap " << gap);
  c->scenarios++;
  EXPECT_EQ(installed, w->main.b) << "main is never written";
  EXPECT_EQ(ops, w->mainOps());
  EXPECT_EQ(0, dfu);
  EXPECT_EQ(0, other);
  EXPECT_LE(halts, (int)HALT_TRIES);
  uint32_t f = 0;
  if (!Upd::floorPageRead(w->floor, &f)) {
    // a cut tore the running image's own floor-page write: held, as for any torn floor slot, and with no hold the
    // running image can write, the record it found (being cleared, or corrupt from a torn erase) is left, holding the
    // floor too; main still starts, untouched
    c->unreadable++;
    EXPECT_TRUE(w->floor.cut_hit);
    EXPECT_TRUE(heldForMain(*w));
    EXPECT_EQ(BOOT_MAIN, w->boot().action) << recordState(w->rec);
    EXPECT_EQ(installed, w->main.b);
    return;
  }
  EXPECT_EQ(NONE, recordState(w->rec)) << "the apply ends";
  if (heldForMain(*w)) {
    c->held++;
    EXPECT_LT(f, V_USB) << "held: the USB image's floor did not rise";
  } else {
    c->risen++;
    EXPECT_EQ(V_USB, f) << "not held: the USB image raised its floor";
  }
}

TEST(LoaderSweep, APowerCutWhileTheLoaderEndsAnApplyOverAUsbInstallNeverWritesMain) {
  UsbCounts c;
  long total = 0;
  {
    std::unique_ptr<World> w(describedWorld());
    FailingBackup failing(16, 256, &w->pw);
    halfRestored(*w, failing, HALT_TRIES);
    ASSERT_FALSE(testing::Test::HasFatalFailure());
    installUsb(*w, usbC());
    const long base = w->pw.ops;
    for (int b = 0; b < 4; b++) {
      w->boot();
      w->reset();
      raiseFloor(w->rec, w->run, w->floor, w->self, V_USB);
    }
    total = w->pw.ops - base;
  }
  ASSERT_GE(total, 4) << "the cleared mark, the stage's and the backup's first pages, the record";
  for (long n = 1; n <= total; n++) {
    for (CutMode m : {CUT_BEFORE, CUT_TORN, CUT_AFTER}) usbOne(n, m, TV_RANDOM, 0, EP_HALF, false, 1, 0, &c);
    for (int tv = 0; tv < TV_COUNT; tv++) {
      usbOne(n, CUT_WORD, tv, 0, EP_HALF, false, 1, 0, &c);
      c.torn_words++;
    }
    for (long gap : {1L, 2L, 3L, 5L}) {
      for (CutMode m : {CUT_BEFORE, CUT_TORN, CUT_AFTER}) usbOne(n, m, TV_RANDOM, 0, EP_HALF, false, 1, gap, &c);
      c.two_cuts += 3;
    }
  }
  for (int ep = 0; ep < EP_COUNT; ep++) {
    for (uint32_t seed = 1; seed <= 10; seed++) {
      usbOne(0, CUT_BEFORE, TV_RANDOM, 0, (ErasePattern)ep, true, seed, 0, &c);
      c.torn_erases++;
    }
  }
  EXPECT_GT(c.risen, 0);
  EXPECT_GT(c.held, 0);
  printf("[ sweep ] USB install over an apply: %d scenarios (%d torn words, %d torn erases, %d two-cut); the USB "
         "image's floor rose in %d, held in %d, its floor page torn by the running image in %d\n",
         c.scenarios, c.torn_words, c.torn_erases, c.two_cuts, c.risen, c.held, c.unreadable);
}

// The apply sweeps again with both images self-described: the USB install check never fires during an apply, and a
// revert part way that already holds the old image whole goes on to restore it byte-identical.
TEST(LoaderSweep, WithSelfDescribedImagesEveryCutStillEndsConfirmedOrRestored) {
  int n = 0;
  g_mid_revert_old_whole = 0;
  for (size_t old_len : {(size_t)600, (size_t)3000}) {
    g_described_old = old_len;
    sweep(CONFIRMS, 256, 16, 2000, &n);
    sweep(NEVER_CONFIRMS, 256, 16, 2000, &n);
    sweep(NEVER_CONFIRMS, 4096, 4, 3 * 4096, &n);
  }
  TornCounts t;
  g_described_old = 600;
  tornSweep(NEVER_CONFIRMS, 256, 16, 2000, &t);
  EraseCounts e;
  tornEraseSweep(256, 16, 2000, &e);
  g_described_old = 0;
  EXPECT_GT(g_mid_revert_old_whole, 0) << "a reset part way through a revert found the old image whole";
  printf("[ sweep ] self-described images: %d single cuts, %d torn words, %d torn erases; %d resets mid-revert with "
         "the old image already whole\n",
         n, t.scenarios, e.scenarios, g_mid_revert_old_whole);
}

// --- The image bin/mecon_image.py writes ---
// The build's post-build step (bin/mecon_image.py) makes an nRF52 release image describe itself. test/fixtures/
// self_described_image_v1.json holds a small image it made; the same file is checked against the script in
// tools/tests/test_mecon_image.py, so the script and this loader agree on the bytes.

static std::string describedFixture(const char* key) {
  FILE* f = fopen("test/fixtures/self_described_image_v1.json", "rb");
  if (!f) return "";
  std::string j;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) j.append(buf, n);
  fclose(f);
  const std::string k = std::string("\"") + key + "\": \"";
  size_t a = j.find(k);
  if (a == std::string::npos) return "";
  a += k.size();
  return j.substr(a, j.find('"', a) - a);
}

static std::vector<uint8_t> describedFixtureBytes() {
  const std::string h = describedFixture("image_hex");
  auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < h.size(); i += 2) out.push_back((uint8_t)(nib(h[i]) << 4 | nib(h[i + 1])));
  return out;
}

TEST(LoaderScriptImage, TheImageTheBuildScriptWritesIsSelfDescribedAndAnyByteChangedIsNot) {
  const std::vector<uint8_t> img = describedFixtureBytes();
  ASSERT_GT(img.size(), IMG_DESC_OFF + 8 + IMG_TRAILER_LEN) << "test/fixtures/self_described_image_v1.json";
  uint32_t len;
  memcpy(&len, img.data() + IMG_DESC_OFF + 4, 4);
  ASSERT_EQ(img.size(), len + IMG_TRAILER_LEN) << "the image is its length and the trailer";
  static uint8_t tb[PAGE_MAX];
  const size_t region = 4096;   // 16 pages of 256 bytes, the rest erased
  ASSERT_LE(img.size(), region);
  {
    Power pw;
    FakeRegion g(region / 256, 256, &pw);
    memcpy(g.b.data(), img.data(), img.size());
    EXPECT_TRUE(selfDescribed(g, tb));
  }
  // Every byte of the image, one at a time (the padding after the trailer's crc is not read: it is no part of the check).
  for (size_t i = 0; i < img.size(); i++) {
    if (i >= len + 44) continue;
    Power pw;
    FakeRegion g(region / 256, 256, &pw);
    memcpy(g.b.data(), img.data(), img.size());
    g.b[i] ^= 0x01;
    EXPECT_FALSE(selfDescribed(g, tb)) << "byte " << i << " changed";
  }
  Power pw;
  FakeRegion erased(region / 256, 256, &pw);
  EXPECT_FALSE(selfDescribed(erased, tb));
}

// --- A loader board's slots (UpdLoaderBoard.h): the update service's two-slot calls over the record ---

#include "helpers/updates/UpdLoaderBoard.h"

struct BoardWorld : World {
  std::vector<uint8_t> buf = std::vector<uint8_t>(PAGE_MAX);
  std::unique_ptr<Upd::LoaderBoard> board;   // main's, made again each boot as on the board (its Boot is this boot's)
  BoardWorld() : World(256, 16, 2000, 7) {
    describe(1500);
    start();
  }
  void start() {
    board.reset(new Upd::LoaderBoard(rec, stage, backup, main, floor, buf.data(), buf.size()));
    board->refresh();
  }
  // A reset: the loader runs, then main starts and reads the record once.
  Outcome restart() {
    const Outcome o = boot();
    start();
    return o;
  }
  uint32_t size() const { return (uint32_t)image.size(); }
};

TEST(LoaderBoard, BeforeAnApplyTheOldImageIsSlotOneAndTheStageSlotTwo) {
  BoardWorld w;
  EXPECT_EQ(1u, w.board->running());
  EXPECT_EQ(2u, w.board->written());
  EXPECT_EQ(1u, w.board->booting());
  EXPECT_FALSE(w.board->pending());
  EXPECT_FALSE(w.board->setBoot(2)) << "nothing armed: slot 2 cannot boot";
  EXPECT_TRUE(w.board->setBoot(1)) << "slot 1 boots already";
  EXPECT_FALSE(w.board->setBoot(0));
  EXPECT_FALSE(w.board->setBoot(3));
}

TEST(LoaderBoard, ActivateArmsOverTheStagesOwnBytesAndTheRebootRunsItOnTrial) {
  BoardWorld w;
  ASSERT_TRUE(w.board->activate(w.size()));
  Record r;
  ASSERT_EQ(ARMED, recordRead(w.rec, &r));
  EXPECT_EQ(w.size(), r.length);
  EXPECT_EQ(0, memcmp(r.sha, w.image_sha, 32)) << "the digest is read from the stage";
  EXPECT_EQ(2u, w.board->booting());
  EXPECT_EQ(1u, w.board->running()) << "main still holds the old image until the reboot";
  EXPECT_TRUE(w.board->setBoot(2));
  ASSERT_EQ(TRIAL, w.restart().state);
  EXPECT_TRUE(w.mainIsNew());
  EXPECT_EQ(2u, w.board->running());
  EXPECT_EQ(1u, w.board->written());
  EXPECT_TRUE(w.board->pending());
  EXPECT_EQ(2u, w.board->booting());
}

TEST(LoaderBoard, ActivateRefusesASizeItCannotApplyOrAnImageOnTrial) {
  BoardWorld w;
  EXPECT_FALSE(w.board->activate(0));
  EXPECT_FALSE(w.board->activate((uint32_t)w.stage.size() + 1));
  EXPECT_EQ(NONE, recordState(w.rec)) << "nothing armed by a refusal";
  ASSERT_TRUE(w.board->activate(w.size()));
  ASSERT_EQ(TRIAL, w.restart().state);
  EXPECT_FALSE(w.board->activate(w.size())) << "slot 2 runs: there is no stage to arm";
  EXPECT_FALSE(w.board->open()) << "and no new transfer during the trial";
  EXPECT_EQ(TRIAL, recordState(w.rec));
}

TEST(LoaderBoard, ActivateFailsOnAStageThatDoesNotRead) {
  BoardWorld w;
  w.stage.fail_all_reads = true;
  EXPECT_FALSE(w.board->activate(w.size()));
  EXPECT_EQ(NONE, recordState(w.rec));
}

TEST(LoaderBoard, SetBootOneOnTrialIsTheDeadlineAndTheLoaderReverts) {
  BoardWorld w;
  ASSERT_TRUE(w.board->activate(w.size()));
  ASSERT_EQ(TRIAL, w.restart().state);
  ASSERT_TRUE(w.board->setBoot(1));
  EXPECT_EQ(1u, w.board->booting());
  EXPECT_FALSE(w.board->setBoot(2)) << "the deadline cannot be taken back";
  EXPECT_FALSE(w.board->confirm()) << "too late to confirm";
  EXPECT_EQ(REVERTED, w.restart().state);
  EXPECT_TRUE(w.mainIsOld());
  EXPECT_EQ(1u, w.board->running());
  EXPECT_FALSE(w.board->pending());
}

TEST(LoaderBoard, SetBootOneBeforeTheRebootEndsTheArmAndMainIsUntouched) {
  BoardWorld w;
  ASSERT_TRUE(w.board->activate(w.size()));
  ASSERT_TRUE(w.board->setBoot(1));
  EXPECT_EQ(NONE, recordState(w.rec));
  EXPECT_EQ(1u, w.board->booting());
  const int before = w.mainOps() + w.backup.erases + w.backup.programs;
  EXPECT_EQ(NONE, w.restart().state);
  EXPECT_EQ(before, w.mainOps() + w.backup.erases + w.backup.programs) << "the loader wrote nothing";
  EXPECT_TRUE(w.mainIsOld());
  EXPECT_EQ(1u, w.board->running());
}

TEST(LoaderBoard, TheConfirmKeepsSlotTwoUntilTheRecordIsEnded) {
  BoardWorld w;
  ASSERT_TRUE(w.board->activate(w.size()));
  ASSERT_EQ(TRIAL, w.restart().state);
  EXPECT_FALSE(w.board->settle()) << "never during a trial";
  EXPECT_EQ(TRIAL, recordState(w.rec));
  ASSERT_TRUE(w.board->confirm());
  EXPECT_FALSE(w.board->pending());
  EXPECT_EQ(CONFIRMED, w.restart().state);
  EXPECT_TRUE(w.mainIsNew());
  EXPECT_EQ(2u, w.board->running()) << "confirmed: the staged image runs";
  ASSERT_TRUE(w.board->settle());
  EXPECT_EQ(NONE, recordState(w.rec));
  EXPECT_EQ(1u, w.board->running()) << "ended: main's image is slot 1 for the next apply";
  EXPECT_TRUE(w.mainIsNew());
  EXPECT_TRUE(w.board->settle()) << "nothing to end";
}

TEST(LoaderBoard, OpenEndsARecordThatIsOverAndThenNeedsItErased) {
  BoardWorld w;
  EXPECT_TRUE(w.board->open());
  ASSERT_TRUE(w.board->activate(w.size()));
  ASSERT_EQ(TRIAL, w.restart().state);
  ASSERT_TRUE(w.board->setBoot(1));
  ASSERT_EQ(REVERTED, w.restart().state);
  EXPECT_TRUE(w.board->open()) << "a reverted record is ended first";
  EXPECT_EQ(NONE, recordState(w.rec));
}

TEST(LoaderBoard, TheRunningHashIsMainsSelfDescribedImageTrailerAndAll) {
  BoardWorld w;
  const std::vector<uint8_t> old = describedImage(1500, 31);
  uint8_t want[32], got[32];
  sha(old, want);
  ASSERT_TRUE(w.board->runningHash(got));
  EXPECT_EQ(0, memcmp(want, got, 32));
  ASSERT_TRUE(w.board->activate(w.size()));
  ASSERT_EQ(TRIAL, w.restart().state);
  ASSERT_TRUE(w.board->runningHash(got));
  EXPECT_EQ(0, memcmp(w.image_sha, got, 32)) << "after the apply, the staged image's";
}

TEST(LoaderBoard, NoRunningHashForAMainThatDoesNotDescribeItself) {
  BoardWorld w;
  w.main.b[IMG_DESC_OFF] ^= 1;
  uint8_t got[32];
  EXPECT_FALSE(w.board->runningHash(got));
}

TEST(LoaderBoard, AStagedImageIsDescribedOnlyAtItsWholeLength) {
  BoardWorld w;
  EXPECT_TRUE(w.board->imageDescribed(w.stage, w.size()));
  EXPECT_FALSE(w.board->imageDescribed(w.stage, w.size() - 4));
  EXPECT_FALSE(w.board->imageDescribed(w.stage, w.size() + 4));
  w.stage.b[IMG_DESC_OFF] ^= 1;
  EXPECT_FALSE(w.board->imageDescribed(w.stage, w.size()));
}

TEST(LoaderBoard, TheFloorRisesThroughTheRecordOnlyOnceConfirmed) {
  BoardWorld w;
  uint32_t f = 0;
  ASSERT_TRUE(w.board->activate(w.size()));
  EXPECT_FALSE(w.board->raiseFloor(5)) << "armed";
  ASSERT_EQ(TRIAL, w.restart().state);
  EXPECT_FALSE(w.board->raiseFloor(5)) << "on trial";
  ASSERT_TRUE(Upd::floorPageRead(w.floor, &f));
  EXPECT_EQ(0u, f);
  ASSERT_TRUE(w.board->confirm());
  EXPECT_TRUE(w.board->raiseFloor(5));
  ASSERT_TRUE(Upd::floorPageRead(w.floor, &f));
  EXPECT_EQ(5u, f);
}

TEST(LoaderBoard, AnApplyThatNeverConfirmedHoldsTheFloorWhenItIsEnded) {
  BoardWorld w;
  ASSERT_TRUE(w.board->activate(w.size()));
  ASSERT_EQ(TRIAL, w.restart().state);
  ASSERT_TRUE(w.board->setBoot(1));
  ASSERT_EQ(REVERTED, w.restart().state);
  ASSERT_TRUE(w.board->settle());
  EXPECT_FALSE(w.board->raiseFloor(5)) << "the hold keeps the floor for the image the revert brought back";
  uint32_t f = 0;
  ASSERT_TRUE(Upd::floorPageRead(w.floor, &f));
  EXPECT_EQ(0u, f);
}

TEST(LoaderBoard, TheNextConfirmReleasesAnEarlierHold) {
  BoardWorld w;
  ASSERT_TRUE(w.board->activate(w.size()));
  ASSERT_EQ(TRIAL, w.restart().state);
  ASSERT_TRUE(w.board->setBoot(1));
  ASSERT_EQ(REVERTED, w.restart().state);
  ASSERT_TRUE(w.board->settle());   // the hold, for the image the revert brought back
  EXPECT_FALSE(w.board->raiseFloor(5));
  // The same image applied again, so the hold names the image that is then confirmed: only the release lets it rise.
  const std::vector<uint8_t> same = describedImage(1500, 31);
  ASSERT_TRUE(w.board->open());
  memcpy(w.stage.b.data(), same.data(), same.size());
  ASSERT_TRUE(w.board->activate((uint32_t)same.size()));
  ASSERT_EQ(TRIAL, w.restart().state);
  EXPECT_FALSE(w.board->raiseFloor(5)) << "held, and on trial";
  ASSERT_TRUE(w.board->confirm());
  EXPECT_TRUE(w.board->raiseFloor(5)) << "the confirm released the hold";
  uint32_t f = 0;
  ASSERT_TRUE(Upd::floorPageRead(w.floor, &f));
  EXPECT_EQ(5u, f);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
