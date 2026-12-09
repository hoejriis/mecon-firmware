// The security floor's flash page on the nRF52 (src/helpers/updates/UpdFloorPage.h): the slot log, its fail-closed
// reading, and the faults a flash page can show.
#include <gtest/gtest.h>
#include <algorithm>
#include <string.h>
#include <vector>
#include "helpers/updates/UpdFloorPage.h"

using namespace Dep;
using namespace Upd;

// A 4 KB page that behaves like NOR flash: a write can only clear bits, an erase sets every byte to 0xFF.
class RamPage : public FlashPage {
public:
  std::vector<uint8_t> b = std::vector<uint8_t>(4096, 0xFF);
  int erases = 0, writes = 0;
  bool fail_read = false, fail_write = false, fail_erase = false;
  bool stuck = false;      // writes report success and store nothing (worn or write-protected flash)
  size_t tear_after = 0;   // >0: the next write stores only this many bytes, then fails (a power cut)
  size_t size() const override { return b.size(); }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (fail_read || off + n > b.size()) return false;
    memcpy(buf, b.data() + off, n);
    return true;
  }
  bool write(uint32_t off, const void* buf, size_t n) override {
    if (fail_write || off % 4 || n % 4 || off + n > b.size()) return false;
    if (stuck) { writes++; return true; }
    const uint8_t* s = static_cast<const uint8_t*>(buf);
    size_t k = tear_after ? tear_after : n;
    for (size_t i = 0; i < k && i < n; i++) b[off + i] &= s[i];
    writes++;
    if (tear_after) { tear_after = 0; return false; }
    return true;
  }
  bool erase() override {
    if (fail_erase) return false;
    std::fill(b.begin(), b.end(), 0xFF);
    erases++;
    return true;
  }
};

static uint32_t floorOf(RamPage& p) {
  uint32_t f = 0xDEADBEEF;
  EXPECT_TRUE(floorPageRead(p, &f));
  return f;
}

TEST(FloorPage, AnErasedPageIsAFloorOfZero) {
  RamPage p;
  EXPECT_EQ(0u, floorOf(p));
}

TEST(FloorPage, ARaiseStoresTheFloorAndOnlyARaiseWrites) {
  RamPage p;
  ASSERT_TRUE(floorPageRaise(p, 0x00090100));
  EXPECT_EQ(0x00090100u, floorOf(p));
  ASSERT_TRUE(floorPageRaise(p, 0x00080000)) << "a lower version is already covered";
  ASSERT_TRUE(floorPageRaise(p, 0x00090100));
  EXPECT_EQ(1, p.writes);
  EXPECT_EQ(0x00090100u, floorOf(p)) << "never lowered";
  ASSERT_TRUE(floorPageRaise(p, 0x00090200));
  EXPECT_EQ(0x00090200u, floorOf(p));
  EXPECT_EQ(2, p.writes);
}

// Issue #775: on the board every write is programmed word by word (src/helpers/NrfFlashWords.h), never by erasing the
// page and programming it again. So the log itself must only ever write words that are still erased, and change no
// other word: a raise below a full page touches exactly one erased slot, and nothing erases the page but a compaction.
TEST(FloorPage, ARaiseProgramsOnlyErasedWordsOfOneSlotAndNeverErases) {
  RamPage p;
  for (uint32_t v = 1; v <= 200; v++) {
    const std::vector<uint8_t> before = p.b;
    ASSERT_TRUE(floorPageRaise(p, v)) << v;
    size_t changed = 0, first = p.b.size(), last = 0;
    for (size_t i = 0; i < p.b.size(); i += 4) {
      if (memcmp(&before[i], &p.b[i], 4) == 0) continue;
      const uint32_t erased = 0xFFFFFFFFu;
      ASSERT_EQ(0, memcmp(&before[i], &erased, 4)) << "raise " << v << " rewrote a programmed word at " << i;
      changed += 4;
      first = std::min(first, i);
      last = i;
    }
    EXPECT_LE(last + 4 - first, 16u) << "raise " << v << ": one 16-byte slot";
    EXPECT_GT(changed, 0u) << v;
  }
  EXPECT_EQ(0, p.erases);
  EXPECT_EQ(200, p.writes);
}

TEST(FloorPage, AFullPageIsErasedAndTheFloorKept) {
  RamPage p;
  for (uint32_t v = 1; v <= 600; v++) {
    ASSERT_TRUE(floorPageRaise(p, v)) << v;
    EXPECT_EQ(v, floorOf(p)) << v;
  }
  EXPECT_EQ(2, p.erases);   // 256 slots per page, FLOOR_RESERVE of them left for holds
}

TEST(FloorPage, AnythingThatIsNotOursCannotBeReadAndIsLeftAlone) {
  RamPage p;
  for (size_t i = 0; i < p.b.size(); i++) p.b[i] = (uint8_t)(i * 37 + 11);
  uint32_t f = 1;
  EXPECT_FALSE(floorPageRead(p, &f));
  EXPECT_EQ(0u, f);
  EXPECT_FALSE(floorPageRaise(p, 5)) << "fail closed: no install passes, nothing erased";
  EXPECT_EQ(0, p.erases);
  EXPECT_EQ(0, p.writes);
}

TEST(FloorPage, DataAfterTheValidSlotsCannotBeRead) {
  RamPage p;
  ASSERT_TRUE(floorPageRaise(p, 7));
  p.b[100] = 0x00;   // stray bits in an erased slot
  uint32_t f;
  EXPECT_FALSE(floorPageRead(p, &f));
}

TEST(FloorPage, ATornWriteCannotBeRead) {
  RamPage p;
  ASSERT_TRUE(floorPageRaise(p, 7));
  p.tear_after = 8;
  EXPECT_FALSE(floorPageRaise(p, 9));
  uint32_t f;
  EXPECT_FALSE(floorPageRead(p, &f)) << "half a slot is not ours";
}

TEST(FloorPage, ASlotWithABadComplementOrCrcIsNotValid) {
  uint32_t w[4] = {FLOOR_MAGIC, 5, ~5u, 0};
  w[3] = markerCrc32(reinterpret_cast<const uint8_t*>(w), 12);
  uint32_t f = 0;
  EXPECT_TRUE(floorSlotValid(reinterpret_cast<const uint8_t*>(w), &f));
  EXPECT_EQ(5u, f);
  uint32_t a[4];
  memcpy(a, w, sizeof(a)); a[0] ^= 1;
  EXPECT_FALSE(floorSlotValid(reinterpret_cast<const uint8_t*>(a), &f));
  memcpy(a, w, sizeof(a)); a[2] ^= 1;
  a[3] = markerCrc32(reinterpret_cast<const uint8_t*>(a), 12);   // a bad complement under a good crc
  EXPECT_FALSE(floorSlotValid(reinterpret_cast<const uint8_t*>(a), &f));
  memcpy(a, w, sizeof(a)); a[3] ^= 1;
  EXPECT_FALSE(floorSlotValid(reinterpret_cast<const uint8_t*>(a), &f));
}

TEST(FloorPage, AStuckWriteIsNotARaise) {
  RamPage p;
  p.stuck = true;
  EXPECT_FALSE(floorPageRaise(p, 3)) << "only the read-back proves it";
  EXPECT_EQ(0u, floorOf(p));
}

TEST(FloorPage, AFailedEraseOnAFullPageKeepsTheOldFloor) {
  RamPage p;
  const uint32_t room = 256 - FLOOR_RESERVE;   // slots a raise fills before it erases
  for (uint32_t v = 1; v <= room; v++) ASSERT_TRUE(floorPageRaise(p, v));
  EXPECT_EQ(0, p.erases);
  p.fail_erase = true;
  EXPECT_FALSE(floorPageRaise(p, 300));
  EXPECT_EQ(room, floorOf(p));
}

TEST(FloorPage, AnUnreadablePageReadsAsUnreadable) {
  RamPage p;
  p.fail_read = true;
  uint32_t f;
  EXPECT_FALSE(floorPageRead(p, &f));
  EXPECT_FALSE(floorPageRaise(p, 1));
}

// --- The hold: a floor that may not rise while a named image runs ---

struct Self : SelfImage {
  ImageTag t = {{0x11111111u, 0x22222222u}};
  bool fail = false;
  int calls = 0;
  bool tag(ImageTag* out) override {
    calls++;
    if (fail) return false;
    *out = t;
    return true;
  }
};

static bool heldFor(RamPage& p, Self& s) {
  bool held = false;
  const bool ok = floorPageHeldFor(p, s, &held);
  EXPECT_TRUE(ok);
  return held;
}

TEST(FloorHold, AHoldBlocksTheRaiseForTheImageItNamesAndKeepsTheFloor) {
  RamPage p;
  Self a;
  ASSERT_TRUE(floorPageRaise(p, 5));
  EXPECT_FALSE(heldFor(p, a));
  ASSERT_TRUE(floorPageHold(p, a));
  EXPECT_TRUE(heldFor(p, a));
  EXPECT_EQ(5u, floorOf(p)) << "a hold is not a floor";
  EXPECT_FALSE(floorPageRaiseAs(p, 7, a)) << "held for this image";
  EXPECT_TRUE(floorPageRaiseAs(p, 5, a)) << "no raise needed";
  EXPECT_FALSE(floorPageRaise(p, 7)) << "without a tag, whose hold it is cannot be told";
  EXPECT_EQ(5u, floorOf(p));
  const int writes = p.writes;
  ASSERT_TRUE(floorPageHold(p, a));
  EXPECT_EQ(writes, p.writes) << "already held for it: nothing written";
}

TEST(FloorHold, AnotherImageIsAUsbInstallItsRaiseReleasesTheHold) {
  RamPage p;
  Self a, b;
  b.t.w[1] ^= 1;   // one bit apart
  ASSERT_TRUE(floorPageRaise(p, 5));
  ASSERT_TRUE(floorPageHold(p, a));
  EXPECT_FALSE(heldFor(p, b));
  ASSERT_TRUE(floorPageRaiseAs(p, 9, b));
  EXPECT_EQ(9u, floorOf(p));
  EXPECT_FALSE(heldFor(p, a)) << "released: the held image coming back later is not held";
  FloorScan s = floorPageScan(p);
  EXPECT_FALSE(s.held);
}

TEST(FloorHold, AUsbInstallBelowTheFloorStillReleases) {
  RamPage p;
  Self a, b;
  b.t.w[0] ^= 4;
  ASSERT_TRUE(floorPageRaise(p, 9));
  ASSERT_TRUE(floorPageHold(p, a));
  ASSERT_TRUE(floorPageRaiseAs(p, 5, b));
  EXPECT_EQ(9u, floorOf(p)) << "never lowered";
  EXPECT_FALSE(heldFor(p, a));
}

TEST(FloorHold, AReleaseEndsTheHoldAndARaiseFollows) {
  RamPage p;
  Self a;
  ASSERT_TRUE(floorPageRaise(p, 5));
  ASSERT_TRUE(floorPageRelease(p)) << "no hold: nothing to do";
  EXPECT_EQ(1, p.writes);
  ASSERT_TRUE(floorPageHold(p, a));
  ASSERT_TRUE(floorPageRelease(p));
  EXPECT_FALSE(heldFor(p, a));
  ASSERT_TRUE(floorPageRaiseAs(p, 7, a));
  EXPECT_EQ(7u, floorOf(p));
}

TEST(FloorHold, TheImageIsAskedForItsTagOnlyWhenAHoldIsOn) {
  RamPage p;
  Self a;
  ASSERT_TRUE(floorPageRaise(p, 5));
  ASSERT_TRUE(floorPageRaiseAs(p, 6, a));
  EXPECT_FALSE(heldFor(p, a));
  EXPECT_EQ(0, a.calls) << "hashing the image costs a boot its time: only when it matters";
  ASSERT_TRUE(floorPageHold(p, a));
  EXPECT_GT(a.calls, 0);
}

TEST(FloorHold, AnImageThatCannotNameItselfIsHeldAndWritesNoHold) {
  RamPage p;
  Self a, b;
  ASSERT_TRUE(floorPageRaise(p, 5));
  ASSERT_TRUE(floorPageHold(p, a));
  b.fail = true;
  bool held = false;
  EXPECT_FALSE(floorPageHeldFor(p, b, &held));
  EXPECT_TRUE(held);
  EXPECT_FALSE(floorPageRaiseAs(p, 9, b));
  EXPECT_TRUE(heldFor(p, a));
  RamPage q;
  EXPECT_FALSE(floorPageHold(q, b));
  EXPECT_EQ(0, q.writes);
}

TEST(FloorHold, ATornHoldOrReleaseReadsAsHeldNeverAsReleased) {
  for (size_t tear = 4; tear < FLOOR_SLOT; tear += 4) {
    Self a;
    RamPage p;   // a hold torn after `tear` bytes
    ASSERT_TRUE(floorPageRaise(p, 5));
    p.tear_after = tear;
    EXPECT_FALSE(floorPageHold(p, a));
    bool held = false;
    EXPECT_FALSE(floorPageHeldFor(p, a, &held)) << tear;
    EXPECT_TRUE(held) << tear;
    EXPECT_FALSE(floorPageRaiseAs(p, 7, a));
    RamPage q;   // a release torn after `tear` bytes
    ASSERT_TRUE(floorPageRaise(q, 5));
    ASSERT_TRUE(floorPageHold(q, a));
    q.tear_after = tear;
    EXPECT_FALSE(floorPageRelease(q));
    held = false;
    EXPECT_FALSE(floorPageHeldFor(q, a, &held)) << tear;
    EXPECT_TRUE(held) << tear << ": a torn release is not a release";
    EXPECT_FALSE(floorPageRaiseAs(q, 7, a));
    uint32_t f;
    EXPECT_FALSE(floorPageRead(q, &f)) << "and no install passes: the page reads fail-closed as before";
  }
}

TEST(FloorHold, AReleaseWithAGoodMagicAndABadCrcIsNotARelease) {
  RamPage p;
  Self a;
  ASSERT_TRUE(floorPageRaise(p, 5));
  ASSERT_TRUE(floorPageHold(p, a));
  const size_t at = floorPageScan(p).next;
  uint32_t w[4] = {RELEASE_MAGIC, a.t.w[0], a.t.w[1], 0};
  w[3] = markerCrc32(reinterpret_cast<const uint8_t*>(w), 12) ^ 0x100;
  memcpy(p.b.data() + at, w, sizeof(w));
  bool held = false;
  EXPECT_FALSE(floorPageHeldFor(p, a, &held));
  EXPECT_TRUE(held);
  w[3] ^= 0x100;   // whole: a release
  memcpy(p.b.data() + at, w, sizeof(w));
  EXPECT_FALSE(heldFor(p, a));
}

TEST(FloorHold, RaisesAndReleasesLeaveRoomForTwoHoldsAndAHoldNeverErases) {
  RamPage p;
  Self a, b;
  b.t.w[0] ^= 1;
  for (uint32_t v = 1; v <= 600; v++) {   // whenever no hold is on, room for FLOOR_RESERVE of them
    ASSERT_TRUE(floorPageRaise(p, v));
    ASSERT_TRUE(floorPageScan(p).next + FLOOR_RESERVE * FLOOR_SLOT <= p.size()) << v;
  }
  const int erases = p.erases;
  ASSERT_TRUE(floorPageHold(p, a));
  ASSERT_TRUE(floorPageHold(p, b)) << "a second image's hold over the first";
  EXPECT_EQ(erases, p.erases);
  EXPECT_EQ(600u, floorOf(p));
  // fill the page right up, then a hold for a third image is refused rather than erasing the floor away
  RamPage q;
  Self c;
  c.t.w[1] ^= 8;
  for (uint32_t v = 1; v <= 256 - FLOOR_RESERVE; v++) ASSERT_TRUE(floorPageRaise(q, v));
  ASSERT_TRUE(floorPageHold(q, a));
  ASSERT_TRUE(floorPageHold(q, b));
  EXPECT_EQ(q.size(), floorPageScan(q).next) << "full";
  EXPECT_FALSE(floorPageHold(q, c));
  EXPECT_EQ(0, q.erases);
  EXPECT_TRUE(heldFor(q, b));
  // a release on the full page compacts, keeping the floor
  ASSERT_TRUE(floorPageRelease(q));
  EXPECT_EQ(1, q.erases);
  EXPECT_EQ(256u - FLOOR_RESERVE, floorOf(q));
  EXPECT_FALSE(heldFor(q, b));
}

TEST(FloorHold, ACompactingReleaseThatFailsItsEraseKeepsTheHold) {
  RamPage p;
  Self a;
  for (uint32_t v = 1; v <= 256 - FLOOR_RESERVE; v++) ASSERT_TRUE(floorPageRaise(p, v));
  ASSERT_TRUE(floorPageHold(p, a));
  p.fail_erase = true;
  EXPECT_FALSE(floorPageRelease(p));
  EXPECT_TRUE(heldFor(p, a));
}

TEST(FloorHold, HoldAndReleaseSlotsAreNeverAFloor) {
  RamPage p;
  Self a;
  a.t = {{0xFFFFFFF0u, 0x0000000Fu}};   // a tag that would read as a floor and its complement
  ASSERT_TRUE(floorPageHold(p, a));
  EXPECT_EQ(0u, floorOf(p));
  ASSERT_TRUE(floorPageRelease(p));
  EXPECT_EQ(0u, floorOf(p));
}

// ---- recovery of a page that cannot be read (update.floor.recover) ----------------------------------------------

static void putFloorSlot(RamPage& p, size_t at, uint32_t v) {   // a verifying floor slot written straight in
  ASSERT_TRUE(floorPageAppend(p, at, FLOOR_MAGIC, v, ~v));
}

static void tearSlot(RamPage& p, size_t at, uint32_t magic) {   // a slot with the magic and a bad CRC
  uint32_t w[4] = {magic, 7, 8, 0x12345678};
  memcpy(p.b.data() + at, w, sizeof(w));
}

TEST(FloorRecover, AReadablePageIsNeverTouchedHeldOrNot) {
  RamPage p;
  Self a;
  ASSERT_TRUE(floorPageRaise(p, 9));
  ASSERT_TRUE(floorPageHold(p, a));
  const std::vector<uint8_t> before = p.b;
  FloorRecovery r;
  EXPECT_EQ(FLOOR_PAGE_READABLE, floorPageRecover(p, 3, &r));
  EXPECT_EQ(before, p.b);
  EXPECT_EQ(0, p.erases);
  EXPECT_TRUE(heldFor(p, a)) << "a signature cannot drop a hold from a healthy page";
  RamPage e;   // an erased page reads cleanly too: a floor of 0
  EXPECT_EQ(FLOOR_PAGE_READABLE, floorPageRecover(e, 3, &r));
  EXPECT_EQ(0, e.erases);
}

TEST(FloorRecover, ATornFloorSlotIsRecoveredToTheHighestVerifyingSlot) {
  RamPage p;
  for (uint32_t v = 1; v <= 5; v++) ASSERT_TRUE(floorPageRaise(p, v));
  tearSlot(p, 5 * FLOOR_SLOT, FLOOR_MAGIC);
  uint32_t f;
  ASSERT_FALSE(floorPageRead(p, &f));
  FloorRecovery r;
  ASSERT_EQ(FLOOR_RECOVERED, floorPageRecover(p, 2, &r));
  EXPECT_EQ(5u, r.floor);
  EXPECT_TRUE(r.from_slot);
  EXPECT_TRUE(r.slot_found);
  EXPECT_EQ(5u, r.slot_max);
  EXPECT_EQ(1u, r.torn_slots);
  EXPECT_FALSE(r.holds_dropped);
  EXPECT_EQ(5u, floorOf(p));
}

TEST(FloorRecover, AVerifyingSlotAfterATornOneCounts) {
  RamPage p;
  putFloorSlot(p, 0, 4);
  tearSlot(p, FLOOR_SLOT, FLOOR_MAGIC);
  putFloorSlot(p, 2 * FLOOR_SLOT, 11);   // beyond the clean prefix
  p.b[40 * FLOOR_SLOT] = 0x00;           // and stray bits further on
  FloorRecovery r;
  ASSERT_EQ(FLOOR_RECOVERED, floorPageRecover(p, 6, &r));
  EXPECT_EQ(11u, r.floor);
  EXPECT_TRUE(r.from_slot);
  EXPECT_EQ(2u, r.torn_slots);
  EXPECT_EQ(11u, floorOf(p));
}

TEST(FloorRecover, NeverBelowTheCompiledVersion) {
  RamPage p;
  putFloorSlot(p, 0, 4);
  tearSlot(p, FLOOR_SLOT, FLOOR_MAGIC);
  FloorRecovery r;
  ASSERT_EQ(FLOOR_RECOVERED, floorPageRecover(p, 7, &r));
  EXPECT_EQ(7u, r.floor);
  EXPECT_FALSE(r.from_slot) << "the compiled version set it";
  EXPECT_TRUE(r.slot_found);
  EXPECT_EQ(4u, r.slot_max);
  EXPECT_EQ(7u, floorOf(p));
}

TEST(FloorRecover, WithNoVerifyingSlotTheCompiledVersionIsWrittenAndSaysSo) {
  RamPage p;
  memset(p.b.data(), 0x5A, 64);   // another firmware's data over the page
  FloorRecovery r;
  ASSERT_EQ(FLOOR_RECOVERED, floorPageRecover(p, 3, &r));
  EXPECT_EQ(3u, r.floor);
  EXPECT_FALSE(r.from_slot);
  EXPECT_FALSE(r.slot_found) << "the floor the page held is unknown: possibly a downgrade";
  EXPECT_EQ(4u, r.torn_slots);
  EXPECT_EQ(3u, floorOf(p));
}

TEST(FloorRecover, ATornHoldOrReleaseIsRecoveredAndTheHoldDropped) {
  for (uint32_t magic : {HOLD_MAGIC, RELEASE_MAGIC}) {
    RamPage p;
    Self a;
    ASSERT_TRUE(floorPageRaise(p, 9));
    ASSERT_TRUE(floorPageHold(p, a));
    if (magic == RELEASE_MAGIC) tearSlot(p, 2 * FLOOR_SLOT, RELEASE_MAGIC);   // a release cut short
    else tearSlot(p, 1 * FLOOR_SLOT, HOLD_MAGIC);                            // the hold itself cut short
    FloorRecovery r;
    ASSERT_EQ(FLOOR_RECOVERED, floorPageRecover(p, 2, &r));
    EXPECT_EQ(9u, r.floor);
    EXPECT_TRUE(r.holds_dropped);
    EXPECT_FALSE(heldFor(p, a));
    EXPECT_EQ(9u, floorOf(p));
  }
}

TEST(FloorRecover, AReleasedHoldIsNotReportedDropped) {
  RamPage p;
  Self a;
  ASSERT_TRUE(floorPageRaise(p, 9));
  ASSERT_TRUE(floorPageHold(p, a));
  ASSERT_TRUE(floorPageRelease(p));
  tearSlot(p, 3 * FLOOR_SLOT, FLOOR_MAGIC);
  FloorRecovery r;
  ASSERT_EQ(FLOOR_RECOVERED, floorPageRecover(p, 2, &r));
  EXPECT_FALSE(r.holds_dropped);
}

TEST(FloorRecover, AFailedEraseOrWriteOrAStuckWriteIsAnIoError) {
  {
    RamPage p;
    tearSlot(p, 0, FLOOR_MAGIC);
    p.fail_erase = true;
    FloorRecovery r;
    EXPECT_EQ(FLOOR_RECOVER_IO, floorPageRecover(p, 3, &r));
    uint32_t f;
    EXPECT_FALSE(floorPageRead(p, &f)) << "left as the failure leaves it: still unreadable";
  }
  {
    RamPage p;
    tearSlot(p, 0, FLOOR_MAGIC);
    p.fail_write = true;
    FloorRecovery r;
    EXPECT_EQ(FLOOR_RECOVER_IO, floorPageRecover(p, 3, &r));
  }
  {
    RamPage p;
    tearSlot(p, 0, FLOOR_MAGIC);
    p.stuck = true;   // the write reports success and stores nothing: only the read-back catches it
    FloorRecovery r;
    EXPECT_EQ(FLOOR_RECOVER_IO, floorPageRecover(p, 3, &r));
  }
}

TEST(FloorRecover, ACutAfterTheEraseEndsAtTheCompiledVersionAndNeedsNoRepeat) {
  RamPage p;
  putFloorSlot(p, 0, 12);
  tearSlot(p, FLOOR_SLOT, FLOOR_MAGIC);
  p.tear_after = 0;
  p.fail_write = true;   // the erase happens, then the power goes before the slot is written
  FloorRecovery r;
  EXPECT_EQ(FLOOR_RECOVER_IO, floorPageRecover(p, 7, &r));
  EXPECT_EQ(1, p.erases);
  p.fail_write = false;
  EXPECT_EQ(0u, floorOf(p)) << "an erased page: a floor of 0, readable";
  ASSERT_TRUE(floorPageRaise(p, 7)) << "the next boot raises it to the compiled version";
  EXPECT_EQ(7u, floorOf(p)) << "the compiled version, not the slot of 12 recovery found";
  EXPECT_EQ(FLOOR_PAGE_READABLE, floorPageRecover(p, 7, &r)) << "nothing left to recover";
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
