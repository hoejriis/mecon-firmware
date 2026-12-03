// The nRF52 apply loader's logic (src/helpers/updates/UpdLoader.h): the record page read fail-closed, the copy, backup
// and revert state machine, and a power cut after every write and erase.
#include <gtest/gtest.h>
#include <string.h>
#include <vector>
#include "helpers/updates/UpdLoader.h"

using namespace Ldr;

// --- In-memory flash with a power switch ---

// Every write, program and erase in the world counts as one operation. A cut at operation N ends that operation in one
// of three ways, and from then on every access fails until the power comes back.
enum CutMode { CUT_BEFORE, CUT_TORN, CUT_AFTER };
struct Power {
  long ops = 0;
  long cut_at = 0;   // 0: no cut
  CutMode mode = CUT_BEFORE;
  bool dead = false;
  // 0: apply the operation; 1: apply half of it; 2: skip it. Dead afterwards in cases 1 and 2, and after case 0 for
  // CUT_AFTER. -1: the power is already off.
  int begin() {
    if (dead) return -1;
    ops++;
    if (cut_at && ops == cut_at) {
      dead = true;
      return mode == CUT_BEFORE ? 2 : mode == CUT_TORN ? 1 : 0;
    }
    return 0;
  }
  void restore() { dead = false; cut_at = 0; }
};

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
    return a == 0 && !pw->dead;
  }
};

class FakePage : public Dep::FlashPage {
public:
  std::vector<uint8_t> b = std::vector<uint8_t>(REC_SIZE, 0xFF);
  Power* pw;
  int writes = 0, erases = 0;
  explicit FakePage(Power* p) : pw(p) {}
  size_t size() const override { return b.size(); }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (pw->dead || off + n > b.size()) return false;
    memcpy(buf, b.data() + off, n);
    return true;
  }
  bool write(uint32_t off, const void* buf, size_t n) override {
    if (off % 4 || n % 4 || off + n > b.size()) return false;
    const int a = pw->begin();
    if (a < 0 || a == 2) return false;
    writes++;
    const uint8_t* s = static_cast<const uint8_t*>(buf);
    // a word is programmed whole: a torn write stores its first half of words (none of a single word)
    const size_t k = a == 1 ? (n / 4 / 2) * 4 : n;
    for (size_t i = 0; i < k; i++) b[off + i] &= s[i];
    return a == 0 && !pw->dead;
  }
  bool erase() override {
    const int a = pw->begin();
    if (a < 0 || a == 2) return false;
    erases++;
    std::fill(b.begin(), b.begin() + (a == 1 ? b.size() / 2 : b.size()), 0xFF);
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

// --- A board: the three regions, the record, the old image in main and a new one staged ---

struct World {
  Power pw;
  size_t ps;
  FakeRegion stage, backup, main;
  FakePage rec;
  std::vector<uint8_t> old_main;   // the whole main region before the apply
  std::vector<uint8_t> image;      // the new image
  std::vector<uint8_t> new_main;   // main as it must read with the new image applied
  uint8_t image_sha[32];

  World(size_t page_size = 256, size_t main_pages = 16, size_t image_len = 2000, uint32_t seed = 1)
      : ps(page_size), stage(main_pages, page_size, &pw), backup(main_pages, page_size, &pw),
        main(main_pages, page_size, &pw), rec(&pw) {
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
  }
  bool arm() { return Ldr::arm(rec, (uint32_t)image.size(), (uint32_t)ps, image_sha); }
  Outcome boot() { return Ldr::boot(rec, stage, backup, main); }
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
  int halts_powered = 0;             // HALT with the power on
  long ops = 0;
};

// The running image's side of one boot: what main does once the loader starts it.
static void runMain(World& w, Policy pol, ApplyRun& out) {
  const State s = recordState(w.rec);
  if (w.pw.dead) return;
  if (s == CORRUPT) out.saw_corrupt = true;
  if (w.mainIsNew()) {
    if (s == TRIAL) out.trial_runs++;
    if (s == TRIAL && mayFloorRise(w.rec)) out.floor_rose_unconfirmed = true;
    if (pol == NEVER_CONFIRMS) {
      if (mayFloorRise(w.rec)) out.new_floor_rose = true;
      return;
    }
    if (s == TRIAL && !confirm(w.rec)) return;
    if (w.pw.dead) return;
    if (mayFloorRise(w.rec)) out.new_floor_rose = true;   // the caller raises its floor here
    if (w.pw.dead) return;
    out.ended = true;
    clear(w.rec);
    return;
  }
  if (w.mainIsOld()) {
    if (s == ARMED) return;   // it waits for the loader
    if (s == NONE) {          // an arm the power cut stopped is made again, until the apply has ended
      if (!out.ended) w.arm();
      return;
    }
    out.ended = true;   // reverted, refused or corrupt: the old image ends the apply
    clear(w.rec);
  }
}

// Arms with the old image running, then resets until the board is steady.
static ApplyRun sweepOne(World& w, Policy pol, long cut_at, CutMode mode) {
  ApplyRun out;
  w.pw.cut_at = cut_at;
  w.pw.mode = mode;
  w.arm();
  for (int b = 0; b < 30; b++) {
    if (w.pw.dead) w.pw.restore();   // the reset after the cut
    const Outcome o = w.boot();
    if (w.pw.dead) continue;
    if (o.state == CORRUPT) out.saw_corrupt = true;
    if (o.action == HALT) { out.halts_powered++; continue; }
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
        if (w.mainIsOld() && s != ARMED && s != NONE) clear(w.rec);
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
  EXPECT_TRUE(clear(w.rec));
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

TEST(Loader, AnUnreadableBackupDuringARevertErasesNoMoreOfMain) {
  World w;
  ASSERT_TRUE(w.arm());
  ASSERT_EQ(TRIAL, w.boot().state);
  ASSERT_TRUE(signalDeadline(w.rec));
  w.backup.unreadable_page = 3;
  const int erases_before = w.main.erases;
  const Outcome o = w.boot();
  EXPECT_EQ(HALT, o.action) << "main is half restored: not to be started";
  EXPECT_EQ(REVERTING, o.state);
  EXPECT_EQ(3, w.main.erases - erases_before) << "pages 0-2 restored, page 3 never erased";
  Record r;
  recordRead(w.rec, &r);
  EXPECT_EQ(3u, r.done[T_REVERT]);
  // page 3 and on still hold the new image
  EXPECT_EQ(0, memcmp(w.main.b.data() + 3 * 256, w.new_main.data() + 3 * 256, 256 * 5));
  EXPECT_EQ(HALT, w.boot().action) << "still unreadable at the next reset";
  EXPECT_EQ(3, w.main.erases - erases_before);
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
  ASSERT_TRUE(clear(w.rec));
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
    {"a mark that is not its constant", OFF_MARKS + M_PROGRAMMED * 4, 0x12345678},
    {"an unknown mark", OFF_MARKS + 12 * 4, markWord(12)},
    {"programmed without a backup", OFF_MARKS + M_PROGRAMMED * 4, markWord(M_PROGRAMMED)},
    {"confirmed without a trial", OFF_MARKS + M_CONFIRMED * 4, markWord(M_CONFIRMED)},
    {"reverted without a backup", OFF_MARKS + M_REVERTED * 4, markWord(M_REVERTED)},
    {"a boot before verify", OFF_BOOTS, bootWord(0)},
    {"a gap in the backup table", tableOff(T_BACKUP, 1), progressWord(T_BACKUP, 1)},
    {"a progress word of another table", tableOff(T_BACKUP, 0), progressWord(T_PROGRAM, 0)},
    {"a progress word of another page", tableOff(T_BACKUP, 0), progressWord(T_BACKUP, 1)},
    {"program progress without a backup", tableOff(T_PROGRAM, 0), progressWord(T_PROGRAM, 0)},
    {"data after the header", 48, 0},
    {"data after the boot words", OFF_BOOTS + BOOT_SLOTS * 4, 0},
    {"a torn digest", OFF_DIGEST, 0x01020304},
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
  memcpy(w.rec.b.data() + OFF_BOOTS + 12, &v, 4);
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

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
