// The nRF52 apply loader as a program (src/helpers/updates/UpdLoaderBoot.h): the Wio Tracker L1 Repeater's loader layout,
// whether main's vectors may be started, and what the program does with Ldr::boot()'s outcome: start main, reset after a
// counted halt, or stay in USB DFU. The hardware side (src/loader/nrf52/loader.cpp) is not run here.
#include <gtest/gtest.h>
#include <string.h>
#include <vector>
#include "helpers/updates/UpdLoaderBoot.h"

using namespace LdrBoot;

// --- The layout ---

TEST(Layout, TheAddressesTheLinkerScriptsAndTheJoinStepUse) {
  EXPECT_EQ(LOADER_START, 0x27000u);
  EXPECT_EQ(LOADER_MAX, 0x2000u);
  EXPECT_EQ(MAIN_START, 0x29000u);
  EXPECT_EQ(MAIN_END, 0xEA000u);
  EXPECT_EQ(MAIN_SIZE / FLASH_PAGE, 193u);
  EXPECT_EQ(RECORD_PAGE, 0xEA000u);
  EXPECT_EQ(FLOOR_PAGE, 0xEB000u);
  EXPECT_EQ(BACKUP_START, 0x100000u);
  EXPECT_LE(BACKUP_START + BACKUP_SIZE, QSPI_SIZE);
}

// --- Main's vectors ---

const uint32_t SP = 0x20040000u;               // the top of RAM, as the framework's startup sets it
const uint32_t PC = MAIN_START + 0x1235u;      // a reset handler in main's text, Thumb

TEST(Vectors, AWholeMainStarts) {
  EXPECT_TRUE(vectorsStartable(SP, PC));
  EXPECT_TRUE(vectorsStartable(APP_RAM_START + 4, PC));
  EXPECT_TRUE(vectorsStartable(SP, (MAIN_START + Ldr::IMG_DESC_OFF) | 1));
  EXPECT_TRUE(vectorsStartable(SP, (MAIN_END - 2) | 1));
}

TEST(Vectors, ErasedMainDoesNotStart) {
  EXPECT_FALSE(vectorsStartable(0xFFFFFFFFu, 0xFFFFFFFFu));
  EXPECT_FALSE(vectorsStartable(0, 0));
}

TEST(Vectors, AStackOutsideTheApplicationsRamDoesNotStart) {
  EXPECT_FALSE(vectorsStartable(APP_RAM_START, PC));        // at the SoftDevice's RAM boundary: nothing below is main's
  EXPECT_FALSE(vectorsStartable(0x20001000u, PC));          // the SoftDevice's RAM
  EXPECT_FALSE(vectorsStartable(RAM_END + 4, PC));          // past the part's RAM
  EXPECT_FALSE(vectorsStartable(SP - 2, PC));               // not word-aligned
}

TEST(Vectors, AResetHandlerOutsideMainDoesNotStart) {
  EXPECT_FALSE(vectorsStartable(SP, PC & ~1u));                       // ARM state: faults on a Cortex-M
  EXPECT_FALSE(vectorsStartable(SP, (LOADER_START + 0x101) | 1));     // into the loader (a main linked at 0x27000)
  EXPECT_FALSE(vectorsStartable(SP, (MAIN_START + 0x41) | 1));        // inside main's own vector table
  EXPECT_FALSE(vectorsStartable(SP, (MAIN_START + Ldr::IMG_DESC_OFF - 2) | 1));
  EXPECT_FALSE(vectorsStartable(SP, MAIN_END | 1));                   // the record page
  EXPECT_FALSE(vectorsStartable(SP, 0xF4001u));                       // the bootloader
}

// --- What the program does with the outcome ---

TEST(Action, MainStartsOnlyWhenItsVectorsAllow) {
  EXPECT_EQ(hwAction({Ldr::BOOT_MAIN, Ldr::NONE}, true), JUMP_MAIN);
  EXPECT_EQ(hwAction({Ldr::BOOT_MAIN, Ldr::TRIAL}, true), JUMP_MAIN);
  EXPECT_EQ(hwAction({Ldr::BOOT_MAIN, Ldr::HALTED}, true), JUMP_MAIN);
  EXPECT_EQ(hwAction({Ldr::BOOT_MAIN, Ldr::NONE}, false), ENTER_DFU);   // a board with only the loader
  EXPECT_EQ(hwAction({Ldr::BOOT_MAIN, Ldr::HALTED}, false), ENTER_DFU);
}

TEST(Action, ACountedHaltResets) {
  for (Ldr::State s : {Ldr::ARMED, Ldr::BACKING_UP, Ldr::PROGRAMMING, Ldr::VERIFYING, Ldr::TRIAL, Ldr::REVERTING}) {
    EXPECT_EQ(hwAction({Ldr::HALT, s}, true), RESET) << s;
    EXPECT_EQ(hwAction({Ldr::HALT, s}, false), RESET) << s;
  }
}

TEST(Action, TheUncountedHaltAndDfuStayInDfu) {
  EXPECT_EQ(hwAction({Ldr::HALT, Ldr::CORRUPT}, true), ENTER_DFU);   // the step limit: no halt entry, so no reset
  EXPECT_EQ(hwAction({Ldr::DFU, Ldr::HALTED}, true), ENTER_DFU);
  EXPECT_EQ(hwAction({Ldr::DFU, Ldr::HALTED}, false), ENTER_DFU);
}

// --- The program's loop over Ldr::boot(), on simulated flash ---

class SimPage : public Dep::FlashPage {
public:
  std::vector<uint8_t> b = std::vector<uint8_t>(Ldr::REC_SIZE, 0xFF);
  size_t size() const override { return b.size(); }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off + n > b.size()) return false;
    memcpy(buf, b.data() + off, n);
    return true;
  }
  bool write(uint32_t off, const void* buf, size_t n) override {
    if (off + n > b.size()) return false;
    for (size_t i = 0; i < n; i++) b[off + i] &= ((const uint8_t*)buf)[i];
    return true;
  }
  bool erase() override {
    memset(b.data(), 0xFF, b.size());
    return true;
  }
};

class SimRegion : public Ldr::Region {
public:
  std::vector<uint8_t> b;
  bool program_fails = false;
  explicit SimRegion(size_t pages) : b(pages * FLASH_PAGE, 0xFF) {}
  size_t size() const override { return b.size(); }
  size_t pageSize() const override { return FLASH_PAGE; }
  bool read(uint32_t off, void* buf, size_t n) override {
    if (off + n > b.size()) return false;
    memcpy(buf, b.data() + off, n);
    return true;
  }
  bool erasePage(uint32_t page) override {
    if ((page + 1) * FLASH_PAGE > b.size()) return false;
    memset(b.data() + page * FLASH_PAGE, 0xFF, FLASH_PAGE);
    return true;
  }
  bool programPage(uint32_t page, const void* buf) override {
    if (program_fails || (page + 1) * FLASH_PAGE > b.size()) return false;
    memcpy(b.data() + page * FLASH_PAGE, buf, FLASH_PAGE);
    return true;
  }
  bool startable() const {
    uint32_t v[2];
    memcpy(v, b.data(), 8);
    return vectorsStartable(v[0], v[1]);
  }
};

// An image whose vectors start: SP, a reset handler in main, then bytes that tell the images apart.
static std::vector<uint8_t> image(size_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; i++) v[i] = (uint8_t)(i * 7 + seed);
  const uint32_t w[2] = {SP, PC};
  memcpy(v.data(), w, 8);
  return v;
}

struct Board {
  SimPage rec;
  SimRegion stage{8}, backup{8}, main{8};
  // Resets until the program does something other than reset; the resets it made on the way.
  Hw run(int* resets) {
    *resets = 0;
    for (int i = 0; i < 20; i++) {
      const Hw h = hwAction(Ldr::boot(rec, stage, backup, main), main.startable());
      if (h != RESET) return h;
      (*resets)++;
    }
    return RESET;
  }
  void stageAndArm(const std::vector<uint8_t>& img) {
    memcpy(stage.b.data(), img.data(), img.size());
    uint8_t sha[32];
    Dep::sha256(img.data(), img.size(), sha);
    ASSERT_TRUE(Ldr::arm(rec, (uint32_t)img.size(), FLASH_PAGE, sha));
  }
};

TEST(Program, NothingArmedStartsMain) {
  Board b;
  const auto old = image(3 * FLASH_PAGE + 100, 1);
  memcpy(b.main.b.data(), old.data(), old.size());
  int resets;
  EXPECT_EQ(b.run(&resets), JUMP_MAIN);
  EXPECT_EQ(resets, 0);
}

TEST(Program, ALoaderOnlyBoardStaysInDfu) {
  Board b;
  int resets;
  EXPECT_EQ(b.run(&resets), ENTER_DFU);
  EXPECT_EQ(resets, 0);
}

TEST(Program, AnApplyStartsTheNewImageOnTrial) {
  Board b;
  const auto old = image(3 * FLASH_PAGE + 100, 1), neu = image(2 * FLASH_PAGE + 52, 2);
  memcpy(b.main.b.data(), old.data(), old.size());
  b.stageAndArm(neu);
  int resets;
  EXPECT_EQ(b.run(&resets), JUMP_MAIN);
  EXPECT_EQ(resets, 0);
  EXPECT_EQ(Ldr::recordState(b.rec), Ldr::TRIAL);
  EXPECT_EQ(memcmp(b.main.b.data(), neu.data(), neu.size()), 0);
}

// A write main's flash refuses every time: the halts are counted, each one resets, and after Ldr::HALT_TRIES the record
// reads HALTED and the program stops resetting. Main's first page was erased before the refused program, so it is not
// whole: USB DFU.
TEST(Program, AHaltThatRecursResetsAtMostHaltTriesThenStaysInDfu) {
  Board b;
  const auto old = image(3 * FLASH_PAGE + 100, 1), neu = image(2 * FLASH_PAGE + 52, 2);
  memcpy(b.main.b.data(), old.data(), old.size());
  b.stageAndArm(neu);
  b.main.program_fails = true;
  int resets;
  EXPECT_EQ(b.run(&resets), ENTER_DFU);
  EXPECT_EQ(resets, (int)Ldr::HALT_TRIES);
  EXPECT_EQ(Ldr::recordState(b.rec), Ldr::HALTED);
}

// A halt where main is still whole (the backup cannot be written: main untouched): the counted resets, then main starts.
TEST(Program, AHaltWithMainWholeResetsAtMostHaltTriesThenStartsMain) {
  Board b;
  const auto old = image(3 * FLASH_PAGE + 100, 1), neu = image(2 * FLASH_PAGE + 52, 2);
  memcpy(b.main.b.data(), old.data(), old.size());
  b.stageAndArm(neu);
  b.backup.program_fails = true;
  int resets;
  EXPECT_EQ(b.run(&resets), JUMP_MAIN);
  EXPECT_EQ(resets, (int)Ldr::HALT_TRIES);
  EXPECT_EQ(Ldr::recordState(b.rec), Ldr::HALTED);
  EXPECT_EQ(memcmp(b.main.b.data(), old.data(), old.size()), 0);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
