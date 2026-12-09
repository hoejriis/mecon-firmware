// The nRF52 stage writer (src/helpers/updates/UpdStage.h): whole-page programming, each page erased when the write
// reaches it, the ragged end padded with 0xFF, a resume at a page boundary or inside a programmed page (read back and
// programmed again whole) keeping the image's bytes before it, a power cut at
// every erase and program, and an abandon that erases the first page at once and the rest a page at a time.
#include <gtest/gtest.h>
#include <string.h>
#include <vector>
#include "helpers/updates/UpdStage.h"

using Upd::StageWriter;

namespace {

const size_t PS = 256;   // a small page keeps the sweeps quick; the logic does not depend on the size

// A flash that programs only an erased page (as NOR flash: a program can only clear bits, so programming a page twice
// between erases corrupts it, and the fake refuses it), counts every erase and program, and can cut the power at the
// n-th of them: that operation does not happen and every later one fails, until power comes back.
class Flash : public Ldr::Region {
public:
  std::vector<uint8_t> b;
  std::vector<bool> erased;
  int ops = 0, cut_at = -1, erases = 0, programs = 0;
  bool dead = false;
  explicit Flash(size_t pages, uint8_t fill = 0xA5) : b(pages * PS, fill), erased(pages, false) {}
  size_t size() const override { return b.size(); }
  size_t pageSize() const override { return PS; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (dead || off + n > b.size()) return false;
    memcpy(buf, b.data() + off, n);
    return true;
  }
  bool erasePage(uint32_t page) override {
    if (!step() || (page + 1) * PS > b.size()) return false;
    memset(b.data() + page * PS, 0xFF, PS);
    erased[page] = true;
    erases++;
    return true;
  }
  bool programPage(uint32_t page, const void* buf) override {
    if (!step() || (page + 1) * PS > b.size() || !erased[page]) return false;
    memcpy(b.data() + page * PS, buf, PS);
    erased[page] = false;
    programs++;
    return true;
  }
  void powerOn() { dead = false; cut_at = -1; }

private:
  bool step() {
    if (dead) return false;
    if (ops++ == cut_at) { dead = true; return false; }
    return true;
  }
};

std::vector<uint8_t> image(size_t n, uint32_t seed = 7) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; v[i] = (uint8_t)(seed >> 16); }
  return v;
}

// Writes img[from..] in chunks of `chunk` bytes (a varying size when 0).
bool writeAll(StageWriter& w, const std::vector<uint8_t>& img, size_t from, size_t chunk) {
  size_t k = 0;
  for (size_t off = from; off < img.size();) {
    size_t n = chunk ? chunk : 1 + (k++ * 37) % 300;
    if (n > img.size() - off) n = img.size() - off;
    if (!w.write((uint32_t)off, img.data() + off, n)) return false;
    off += n;
  }
  return true;
}

// The stage holds the image, its ragged last page padded with 0xFF.
void expectStaged(const Flash& f, uint32_t base, const std::vector<uint8_t>& img) {
  const size_t pages = (img.size() + PS - 1) / PS;
  ASSERT_EQ(0, memcmp(f.b.data() + base * PS, img.data(), img.size()));
  for (size_t i = img.size(); i < pages * PS; i++) ASSERT_EQ(0xFF, f.b[base * PS + i]) << "pad byte " << i;
}

}  // namespace

TEST(UpdStage, WritesWholePagesAndPadsTheRaggedEnd) {
  for (size_t n : {(size_t)1, PS - 1, PS, PS + 1, 5 * PS + 77, 8 * PS}) {
    for (size_t chunk : {(size_t)0, (size_t)1, PS, 3 * PS + 5}) {
      Flash f(10);
      uint8_t buf[PS];
      StageWriter w(f, 1, 8, buf);
      auto img = image(n, (uint32_t)(n + chunk));
      ASSERT_TRUE(w.open((uint32_t)n));
      ASSERT_TRUE(writeAll(w, img, 0, chunk));
      ASSERT_TRUE(w.finish()) << n << " " << chunk;
      expectStaged(f, 1, img);
      const int pages = (int)((n + PS - 1) / PS);
      EXPECT_EQ(pages, f.erases);     // each page erased once,
      EXPECT_EQ(pages, f.programs);   // and programmed once, whole
      EXPECT_EQ(0xA5, f.b[0]);        // the page before the stage is not touched
      if (pages < 8) EXPECT_EQ(0xA5, f.b[(1 + pages) * PS]) << "a page past the image was erased";
    }
  }
}

TEST(UpdStage, ErasesAPageOnlyWhenTheWriteReachesIt) {
  Flash f(8);
  uint8_t buf[PS];
  StageWriter w(f, 0, 8, buf);
  auto img = image(5 * PS);
  ASSERT_TRUE(w.open((uint32_t)img.size()));
  ASSERT_TRUE(w.write(0, img.data(), PS + PS / 2));
  EXPECT_EQ(1, f.erases);                 // the first page, full, is erased and programmed
  EXPECT_EQ(0xA5, f.b[PS]);               // the second is still collecting in RAM: not erased yet
  EXPECT_EQ(0xA5, f.b[4 * PS]);
}

TEST(UpdStage, RefusesWritesOutOfOrderOrPastTheImage) {
  Flash f(8);
  uint8_t buf[PS];
  StageWriter w(f, 0, 4, buf);
  auto img = image(2 * PS);
  EXPECT_FALSE(w.open(0));
  EXPECT_FALSE(w.open(4 * PS + 1));       // more than the stage holds
  EXPECT_TRUE(w.open(4 * PS));            // exactly the stage fits
  ASSERT_TRUE(w.open((uint32_t)img.size()));
  EXPECT_FALSE(w.write(1, img.data(), 10));           // not at the bytes written so far
  ASSERT_TRUE(w.write(0, img.data(), 10));
  EXPECT_FALSE(w.write(0, img.data(), 10));           // a repeat
  EXPECT_FALSE(w.write(10, img.data(), 2 * PS));      // past the image
  EXPECT_FALSE(w.finish());                           // bytes missing
  StageWriter closed(f, 0, 4, buf);
  EXPECT_FALSE(closed.write(0, img.data(), 1));       // never opened
}

TEST(UpdStage, ReadsBackFromFlashAndFromThePageCollecting) {
  Flash f(8);
  uint8_t buf[PS];
  StageWriter w(f, 2, 4, buf);
  auto img = image(3 * PS);
  ASSERT_TRUE(w.open((uint32_t)img.size()));
  ASSERT_TRUE(w.write(0, img.data(), PS + 40));
  std::vector<uint8_t> got(PS + 40);
  ASSERT_TRUE(w.read(0, got.data(), got.size()));     // one page from flash, 40 bytes from RAM
  EXPECT_EQ(0, memcmp(got.data(), img.data(), got.size()));
  ASSERT_TRUE(w.read(PS - 10, got.data(), 30));       // across the boundary
  EXPECT_EQ(0, memcmp(got.data(), img.data() + PS - 10, 30));
  EXPECT_FALSE(w.read(PS, got.data(), 41));           // past what was written
}

TEST(UpdStage, ResumesAtAPageBoundaryKeepingThePagesBefore) {
  auto img = image(7 * PS + 13);
  for (uint32_t at_page = 0; at_page < 7; at_page++) {
    Flash f(10);
    uint8_t buf[PS];
    {
      StageWriter w(f, 1, 8, buf);
      ASSERT_TRUE(w.open((uint32_t)img.size()));
      ASSERT_TRUE(w.write(0, img.data(), at_page * PS + PS / 3));   // a page and a third past the boundary: then a reboot
    }
    StageWriter again(f, 1, 8, buf);                               // a new boot: the RAM page is gone
    ASSERT_TRUE(again.resume((uint32_t)img.size(), at_page * PS));
    const int erases_before = f.erases;
    ASSERT_TRUE(writeAll(again, img, at_page * PS, 0));
    ASSERT_TRUE(again.finish());
    expectStaged(f, 1, img);
    EXPECT_EQ(8 - (int)at_page, f.erases - erases_before);   // only the pages from the boundary on are erased again
  }
}

TEST(UpdStage, ResumesInsideAProgrammedPageByReadingItBack) {
  // A raw LoRa transfer keeps its resume point at a frame (115 bytes), at or below programmed(): inside a page.
  auto img = image(7 * PS + 13);
  for (uint32_t at = 1; at < 5 * PS; at += 115) {
    Flash f(10);
    uint8_t buf[PS];
    {
      StageWriter w(f, 1, 8, buf);
      ASSERT_TRUE(w.open((uint32_t)img.size()));
      ASSERT_TRUE(w.write(0, img.data(), 5 * PS + 7));   // five pages programmed, then a reboot
      ASSERT_GE(w.programmed(), at);
    }
    memset(buf, 0x5A, sizeof(buf));                     // a new boot: the RAM page is gone
    StageWriter again(f, 1, 8, buf);
    ASSERT_TRUE(again.resume((uint32_t)img.size(), at)) << at;
    EXPECT_EQ(at, again.written());
    EXPECT_EQ(at - at % PS, again.programmed());
    std::vector<uint8_t> got(at % PS + 1);
    if (at % PS) ASSERT_TRUE(again.read(at - at % PS, got.data(), at % PS));   // the page's first bytes, read back into RAM
    EXPECT_EQ(0, memcmp(got.data(), img.data() + at - at % PS, at % PS));
    const int erases_before = f.erases;
    ASSERT_TRUE(writeAll(again, img, at, 0));
    ASSERT_TRUE(again.finish());
    expectStaged(f, 1, img);
    EXPECT_EQ(8 - (int)(at / PS), f.erases - erases_before);   // the page holding `at` is erased and programmed again, whole
  }
}

TEST(UpdStage, AResumeInsideAPageThatCannotBeReadBackFails) {
  Flash f(8);
  uint8_t buf[PS];
  StageWriter w(f, 0, 4, buf);
  f.dead = true;
  EXPECT_FALSE(w.resume(3 * PS, PS + 1));
  EXPECT_FALSE(w.write(PS + 1, buf, 1));   // not open
  f.dead = false;
  EXPECT_TRUE(w.resume(3 * PS, PS + 1));
}

TEST(UpdStage, AbandonAfterAResumeInsideAPageErasesThatPageToo) {
  Flash f(8);
  uint8_t buf[PS];
  auto img = image(4 * PS);
  {
    StageWriter w(f, 0, 4, buf);
    ASSERT_TRUE(w.open((uint32_t)img.size()));
    ASSERT_TRUE(w.write(0, img.data(), 3 * PS));
  }
  StageWriter w(f, 0, 4, buf);
  ASSERT_TRUE(w.resume((uint32_t)img.size(), 2 * PS + 5));
  const int erases = f.erases;
  w.abandon();
  while (w.eraseStep()) {}
  EXPECT_EQ(erases + 3, f.erases);   // pages 0, 1 and 2, the one the resume read back
  for (size_t i = 0; i < 3 * PS; i++) ASSERT_EQ(0xFF, f.b[i]);
}

TEST(UpdStage, RefusesAResumePastTheImage) {
  Flash f(8);
  uint8_t buf[PS];
  StageWriter w(f, 0, 4, buf);
  EXPECT_FALSE(w.resume(3 * PS, 3 * PS));   // nothing left to write
  EXPECT_FALSE(w.resume(5 * PS, 0));        // more than the stage holds
  EXPECT_FALSE(w.resume(0, 0));
  EXPECT_TRUE(w.resume(3 * PS, 2 * PS));
}

// A power cut at every erase and program: the write stops and reports it; after the power returns, a resume at what it
// had programmed or inside its last programmed page, or a new open, stages the image exactly.
TEST(UpdStage, APowerCutAtEveryOperationLeavesAResumableStage) {
  auto img = image(6 * PS + 100);
  const int total_ops = 2 * 7;
  for (int cut = 0; cut < total_ops; cut++) {
    for (int restart = 0; restart < 3; restart++) {
      Flash f(9);
      uint8_t buf[PS];
      uint32_t kept;
      {
        StageWriter w(f, 1, 8, buf);
        ASSERT_TRUE(w.open((uint32_t)img.size()));
        f.cut_at = cut;
        bool ok = writeAll(w, img, 0, 0) && w.finish();
        ASSERT_FALSE(ok) << "cut " << cut;
        kept = w.programmed();
        f.powerOn();   // the flash works again: only the writer being closed can refuse now
        EXPECT_FALSE(w.write(w.written(), img.data(), 1)) << "a failed write must close the writer";
        EXPECT_FALSE(w.finish()) << "a failed write must close the writer";
      }
      // Every page before `kept` is the image's, whole.
      ASSERT_EQ(0, memcmp(f.b.data() + PS, img.data(), kept));
      StageWriter w(f, 1, 8, buf);
      // restart 0: at what was programmed; 1: from the start; 2: inside the last programmed page, as a raw transfer's frame
      const uint32_t from = restart == 1 ? 0 : restart == 2 && kept > 37 ? kept - 37 : kept;
      if (from == 0) ASSERT_TRUE(w.open((uint32_t)img.size()));
      else ASSERT_TRUE(w.resume((uint32_t)img.size(), from));
      ASSERT_TRUE(writeAll(w, img, from, 0));
      ASSERT_TRUE(w.finish());
      expectStaged(f, 1, img);
    }
  }
}

TEST(UpdStage, AbandonErasesTheFirstPageAtOnceAndTheRestStepwise) {
  Flash f(10);
  uint8_t buf[PS];
  StageWriter w(f, 1, 8, buf);
  auto img = image(5 * PS);
  ASSERT_TRUE(w.open((uint32_t)img.size()));
  ASSERT_TRUE(w.write(0, img.data(), 4 * PS + 9));   // four pages programmed
  const int erases = f.erases;
  w.abandon();
  EXPECT_EQ(erases + 1, f.erases);
  for (size_t i = 0; i < PS; i++) ASSERT_EQ(0xFF, f.b[PS + i]);   // the first page holds no image now
  int steps = 0;
  while (w.eraseStep()) steps++;
  EXPECT_EQ(erases + 4, f.erases);                    // the four programmed pages, and no more
  EXPECT_EQ(2, steps);
  EXPECT_FALSE(w.eraseStep());
  EXPECT_EQ(0xA5, f.b[6 * PS]);                       // a page the write never reached
  EXPECT_FALSE(w.write(w.written(), img.data(), 1));  // closed
}

TEST(UpdStage, AbandonBeforeAnyPageStillErasesTheFirst) {
  Flash f(4);
  uint8_t buf[PS];
  StageWriter w(f, 0, 4, buf);
  ASSERT_TRUE(w.open(3 * PS));
  w.abandon();
  EXPECT_EQ(1, f.erases);
  EXPECT_FALSE(w.eraseStep());
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
