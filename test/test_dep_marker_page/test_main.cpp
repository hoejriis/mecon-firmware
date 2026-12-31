// The provisioned marker's flash page (src/helpers/deployment/DepMarkerPage.h): the slot log, its fail-closed reading,
// and every fault a flash page can show (torn writes, failed erases, another firmware's data over the page).
#include <gtest/gtest.h>
#include <algorithm>
#include <string.h>
#include <vector>
#include "helpers/deployment/DepMarkerPage.h"

using namespace Dep;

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

TEST(MarkerPage, AnErasedPageIsAbsentAndSetClearSetFollow) {
  RamPage p;
  EXPECT_EQ(MK_ABSENT, markerPageRead(p));
  ASSERT_TRUE(markerPageWrite(p, true));
  EXPECT_EQ(MK_PRESENT, markerPageRead(p));
  ASSERT_TRUE(markerPageWrite(p, false));
  EXPECT_EQ(MK_ABSENT, markerPageRead(p));
  ASSERT_TRUE(markerPageWrite(p, true));
  EXPECT_EQ(MK_PRESENT, markerPageRead(p));
  EXPECT_EQ(0, p.erases) << "three changes fit the log without an erase";
}

TEST(MarkerPage, TheSameStateTwiceUsesNoSlot) {
  RamPage p;
  ASSERT_TRUE(markerPageWrite(p, false));   // absent on an erased page: nothing to write
  EXPECT_EQ(0, p.writes);
  ASSERT_TRUE(markerPageWrite(p, true));
  ASSERT_TRUE(markerPageWrite(p, true));
  EXPECT_EQ(1, p.writes);
}

// Issue #775: on the board every write is programmed word by word (src/helpers/NrfFlashWords.h), never by erasing the
// page and programming it again. So a marker change must only write words that are still erased, within one slot, and
// change no other word; nothing erases the page but a compaction of a full log.
TEST(MarkerPage, AChangeProgramsOnlyErasedWordsOfOneSlotAndNeverErases) {
  RamPage p;
  for (int i = 0; i < 200; i++) {
    const std::vector<uint8_t> before = p.b;
    ASSERT_TRUE(markerPageWrite(p, i % 2 == 0)) << i;
    size_t first = p.b.size(), last = 0;
    bool any = false;
    for (size_t o = 0; o < p.b.size(); o += 4) {
      if (memcmp(&before[o], &p.b[o], 4) == 0) continue;
      const uint32_t erased = 0xFFFFFFFFu;
      ASSERT_EQ(0, memcmp(&before[o], &erased, 4)) << "change " << i << " rewrote a programmed word at " << o;
      first = std::min(first, o);
      last = o;
      any = true;
    }
    ASSERT_TRUE(any) << i;
    EXPECT_LE(last + 4 - first, (size_t)MARKER_SLOT) << "change " << i << ": one slot";
  }
  EXPECT_EQ(0, p.erases);
  EXPECT_EQ(200, p.writes);
}

TEST(MarkerPage, AFullPageIsErasedOnceEvery256Changes) {
  RamPage p;
  for (int i = 0; i < 600; i++) {
    ASSERT_TRUE(markerPageWrite(p, i % 2 == 0)) << i;
    EXPECT_EQ(i % 2 == 0 ? MK_PRESENT : MK_ABSENT, markerPageRead(p)) << i;
  }
  EXPECT_EQ(2, p.erases);   // slots 0..255, then 256..511, then the rest
}

TEST(MarkerPage, AnythingThatIsNotOursReadsPresent) {
  RamPage p;
  for (size_t i = 0; i < p.b.size(); i++) p.b[i] = (uint8_t)(i * 37 + 11);   // another firmware's file system data
  EXPECT_EQ(MK_PRESENT, markerPageRead(p)) << "fail closed: never reopen a first provisioning";
  ASSERT_TRUE(markerPageWrite(p, false));   // a clear erases it and starts the log afresh
  EXPECT_EQ(MK_ABSENT, markerPageRead(p));
  EXPECT_EQ(1, p.erases);
}

TEST(MarkerPage, ATornSlotReadsPresentAndTheNextWriteRecovers) {
  RamPage p;
  ASSERT_TRUE(markerPageWrite(p, true));
  ASSERT_TRUE(markerPageWrite(p, false));
  p.tear_after = 8;   // the power fails halfway through the next slot
  EXPECT_FALSE(markerPageWrite(p, true));
  EXPECT_EQ(MK_PRESENT, markerPageRead(p)) << "a torn slot is not ours: fail closed";
  ASSERT_TRUE(markerPageWrite(p, false));
  EXPECT_EQ(MK_ABSENT, markerPageRead(p));
}

TEST(MarkerPage, ASlotWithABadCrcOrBadInverseReadsPresent) {
  RamPage p;
  ASSERT_TRUE(markerPageWrite(p, true));
  RamPage q = p;
  q.b[12] = 0x00;   // bits of the CRC cleared: it no longer matches
  EXPECT_EQ(MK_PRESENT, markerPageRead(q));
  RamPage r;
  ASSERT_TRUE(markerPageWrite(r, true));
  ASSERT_TRUE(markerPageWrite(r, false));
  r.b[16 + 8] = 0x00;   // the second slot's inverted copy damaged: it must not count as a clear
  EXPECT_EQ(MK_PRESENT, markerPageRead(r));
}

TEST(MarkerPage, DataAfterAnErasedSlotReadsPresent) {
  RamPage p;
  ASSERT_TRUE(markerPageWrite(p, true));
  ASSERT_TRUE(markerPageWrite(p, false));
  p.b[4000] = 0x00;   // something far down the page, after the log's end
  EXPECT_EQ(MK_PRESENT, markerPageRead(p));
  RamPage q, clear;   // a whole clear slot does not count there either
  ASSERT_TRUE(markerPageWrite(q, true));
  ASSERT_TRUE(markerPageWrite(clear, true));
  ASSERT_TRUE(markerPageWrite(clear, false));
  memcpy(&q.b[2 * MARKER_SLOT], &clear.b[MARKER_SLOT], MARKER_SLOT);
  EXPECT_EQ(MK_PRESENT, markerPageRead(q));
}

TEST(MarkerPage, FailuresAreReportedAndFailClosed) {
  RamPage p;
  p.fail_read = true;
  EXPECT_EQ(MK_PRESENT, markerPageRead(p)) << "an unreadable page is present";
  p.fail_read = false;
  p.fail_write = true;
  EXPECT_FALSE(markerPageWrite(p, true));
  EXPECT_EQ(MK_ABSENT, markerPageRead(p));
  p.fail_write = false;
  for (size_t i = 0; i < 64; i++) p.b[i] = 0x00;   // not ours: a write must erase, and the erase fails
  p.fail_erase = true;
  EXPECT_FALSE(markerPageWrite(p, false));
  EXPECT_EQ(MK_PRESENT, markerPageRead(p));
}

TEST(MarkerPage, AWriteThatDoesNotStickIsAFailure) {
  RamPage p;
  p.stuck = true;
  EXPECT_FALSE(markerPageWrite(p, true)) << "only the read-back proves the marker is set";
  EXPECT_EQ(MK_ABSENT, markerPageRead(p));
}

TEST(MarkerPage, TheCrcIsTheStandardCrc32) {
  EXPECT_EQ(0xCBF43926u, markerCrc32(reinterpret_cast<const uint8_t*>("123456789"), 9));
}

TEST(MarkerPage, EverySlotOfThePageIsUsedBeforeAnErase) {
  RamPage p;
  const size_t slots = p.size() / MARKER_SLOT;
  for (size_t i = 0; i < slots; i++) ASSERT_TRUE(markerPageWrite(p, i % 2 == 0)) << i;
  EXPECT_EQ(0, p.erases);
  EXPECT_EQ((int)slots, p.writes);
  EXPECT_EQ(MK_ABSENT, markerPageRead(p)) << "the last slot is the state";
  ASSERT_TRUE(markerPageWrite(p, true));
  EXPECT_EQ(1, p.erases);
}

// Garbage reads present, but it is not a marker: a set writes a real one, so the next read does not rest on the garbage.
TEST(MarkerPage, ASetOverWhatIsNotOursWritesARealMarker) {
  RamPage p;
  std::fill(p.b.begin(), p.b.begin() + 64, 0x00);
  ASSERT_TRUE(markerPageWrite(p, true));
  EXPECT_EQ(1, p.erases);
  EXPECT_EQ(1, p.writes);
  EXPECT_TRUE(markerScan(p).clean);
  RamPage q;   // the same for a page that cannot be read
  q.fail_read = true;
  markerPageWrite(q, true);
  EXPECT_EQ(1, q.writes);
}

// A slot right in all but one word, under a CRC that matches it: none may count as a clear, which would reopen a first provisioning.
TEST(MarkerPage, ASlotWithOneWrongWordIsNotOurs) {
  const auto read = [](uint32_t magic, uint32_t state, uint32_t inverse, uint32_t crc_flip = 0) {
    RamPage p;
    uint32_t w[4] = {magic, state, inverse, 0};
    w[3] = markerCrc32(reinterpret_cast<const uint8_t*>(w), 12) ^ crc_flip;
    memcpy(p.b.data(), w, sizeof(w));
    return markerPageRead(p);
  };
  EXPECT_EQ(MK_ABSENT, read(MARKER_MAGIC, MARKER_CLEAR, ~MARKER_CLEAR)) << "the control";
  EXPECT_EQ(MK_PRESENT, read(MARKER_MAGIC ^ 1u, MARKER_CLEAR, ~MARKER_CLEAR)) << "another magic";
  EXPECT_EQ(MK_PRESENT, read(MARKER_MAGIC, 7, ~7u)) << "a state this firmware does not know";
  EXPECT_EQ(MK_PRESENT, read(MARKER_MAGIC, MARKER_CLEAR, MARKER_CLEAR)) << "a wrong inverse";
  EXPECT_EQ(MK_PRESENT, read(MARKER_MAGIC, MARKER_CLEAR, ~MARKER_CLEAR, 1)) << "a CRC that does not match";
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
