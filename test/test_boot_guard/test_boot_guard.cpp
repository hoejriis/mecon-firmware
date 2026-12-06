#include <gtest/gtest.h>
#include <string.h>
#include "helpers/BootGuard.h"

using namespace BootGuard;

namespace {

// A boot that dies inside the file-system phase: onBoot, and no fsDone.
Action crashedBoot(Record& r, bool has_extra = true, Policy p = POLICY_ALL) { return onBoot(r, false, has_extra, p); }

// A boot that gets through: onBoot, then fsDone.
Action goodBoot(Record& r, bool has_extra = true, Policy p = POLICY_ALL) {
  Action a = onBoot(r, false, has_extra, p);
  fsDone(r);
  return a;
}

Record garbage(uint8_t fill) {
  Record r;
  memset(&r, fill, sizeof(r));
  return r;
}

}  // namespace

TEST(BootGuard, APowerOnResetStartsClean) {
  Record r = garbage(0xA5);
  EXPECT_EQ(onBoot(r, true, true, POLICY_ALL), ACT_NONE);
  EXPECT_TRUE(valid(r));
  EXPECT_EQ(r.count, 0);
  EXPECT_EQ(r.in_fs, 1);
  EXPECT_EQ(r.last_action, ACT_NONE);
}

TEST(BootGuard, AnInvalidRecordAfterASoftResetStartsClean) {
  for (uint8_t fill : {0x00, 0xFF, 0x5A}) {
    Record r = garbage(fill);
    EXPECT_EQ(onBoot(r, false, true, POLICY_ALL), ACT_NONE) << (int)fill;
    EXPECT_EQ(r.count, 0) << (int)fill;
  }
}

TEST(BootGuard, AnyFieldChangedAfterSealingReadsInvalid) {
  Record r = garbage(0);
  goodBoot(r);
  ASSERT_TRUE(valid(r));
  for (size_t i = 0; i < sizeof(Record); i++) {
    Record x = r;
    reinterpret_cast<uint8_t*>(&x)[i] ^= 0x01;
    EXPECT_FALSE(valid(x)) << "byte " << i;
  }
}

TEST(BootGuard, CrashesInsideThePhaseCountAndFormatExtraThenAll) {
  Record r = garbage(0);
  onBoot(r, true, true, POLICY_ALL);   // the first boot after power-on dies inside the phase
  EXPECT_EQ(crashedBoot(r), ACT_NONE);           // count 1
  EXPECT_EQ(crashedBoot(r), ACT_NONE);           // 2
  EXPECT_EQ(crashedBoot(r), ACT_FORMAT_EXTRA);   // 3
  EXPECT_EQ(r.last_action, ACT_FORMAT_EXTRA);
  EXPECT_EQ(r.last_count, 3);
  EXPECT_EQ(crashedBoot(r), ACT_NONE);           // 4: ExtraFS did not help
  EXPECT_EQ(crashedBoot(r), ACT_FORMAT_ALL);     // 5
  EXPECT_EQ(r.last_action, ACT_FORMAT_ALL);
  EXPECT_EQ(r.last_count, 5);
}

TEST(BootGuard, FormattingAllRepeatsOnlyEveryFifthBoot) {
  Record r = garbage(0);
  onBoot(r, true, true, POLICY_ALL);
  int formats_all = 0, formats_extra = 0;
  for (int i = 1; i <= 20; i++) {
    Action a = crashedBoot(r);
    if (a == ACT_FORMAT_ALL) {
      formats_all++;
      EXPECT_EQ(i % ALL_AFTER, 0) << i;
    }
    if (a == ACT_FORMAT_EXTRA) formats_extra++;
  }
  EXPECT_EQ(formats_all, 4);     // at 5, 10, 15, 20
  EXPECT_EQ(formats_extra, 1);   // at 3 only
}

TEST(BootGuard, AGoodBootClearsTheCountButKeepsTheReport) {
  Record r = garbage(0);
  onBoot(r, true, true, POLICY_ALL);
  crashedBoot(r);
  crashedBoot(r);
  ASSERT_EQ(crashedBoot(r), ACT_FORMAT_EXTRA);
  fsDone(r);   // the boot that formatted ExtraFS got through
  EXPECT_EQ(r.count, 0);
  EXPECT_EQ(r.in_fs, 0);
  EXPECT_EQ(r.last_action, ACT_FORMAT_EXTRA);
  EXPECT_EQ(goodBoot(r), ACT_NONE);
  EXPECT_EQ(r.last_action, ACT_FORMAT_EXTRA);   // still reported
  EXPECT_EQ(onBoot(r, true, true, POLICY_ALL), ACT_NONE);
  EXPECT_EQ(r.last_action, ACT_NONE);           // until a power-on reset
}

TEST(BootGuard, ResetsOutsideThePhaseNeverCount) {
  // Planned reboots, updates and watchdog resets in the loop all happen after fsDone.
  Record r = garbage(0);
  onBoot(r, true, true, POLICY_ALL);
  fsDone(r);
  for (int i = 0; i < 50; i++) EXPECT_EQ(goodBoot(r), ACT_NONE) << i;
  EXPECT_EQ(r.count, 0);
}

TEST(BootGuard, OneGoodBootBetweenCrashesStartsTheCountAgain) {
  Record r = garbage(0);
  onBoot(r, true, true, POLICY_ALL);
  for (int round = 0; round < 10; round++) {
    EXPECT_EQ(crashedBoot(r), ACT_NONE);
    EXPECT_EQ(crashedBoot(r), ACT_NONE);   // count 2: one short of a format
    fsDone(r);                             // this boot got through
  }
  EXPECT_EQ(r.last_action, ACT_NONE);
}

TEST(BootGuard, WithoutExtraFsTheFirstActionIsFormatAll) {
  Record r = garbage(0);
  onBoot(r, true, false, POLICY_ALL);
  for (int i = 1; i < ALL_AFTER; i++) EXPECT_EQ(crashedBoot(r, false), ACT_NONE) << i;
  EXPECT_EQ(crashedBoot(r, false), ACT_FORMAT_ALL);
}

TEST(BootGuard, PoliciesLimitTheAction) {
  Record r = garbage(0);
  onBoot(r, true, true, POLICY_REPORT_ONLY);
  for (int i = 1; i <= 20; i++) EXPECT_EQ(crashedBoot(r, true, POLICY_REPORT_ONLY), ACT_NONE) << i;
  EXPECT_EQ(r.count, 20);   // still counted, for the report

  Record e = garbage(0);
  onBoot(e, true, true, POLICY_EXTRA_ONLY);
  int extra = 0;
  for (int i = 1; i <= 20; i++) {
    Action a = crashedBoot(e, true, POLICY_EXTRA_ONLY);
    EXPECT_NE(a, ACT_FORMAT_ALL) << i;
    if (a == ACT_FORMAT_EXTRA) extra++;
  }
  EXPECT_EQ(extra, 1);
}

TEST(BootGuard, TheCountSaturates) {
  Record r = garbage(0);
  onBoot(r, true, true, POLICY_REPORT_ONLY);
  for (int i = 0; i < 300; i++) crashedBoot(r, true, POLICY_REPORT_ONLY);
  EXPECT_EQ(r.count, 255);
}

TEST(BootGuard, ActionNames) {
  EXPECT_STREQ(actionName(ACT_NONE), "none");
  EXPECT_STREQ(actionName(ACT_FORMAT_EXTRA), "format-extra");
  EXPECT_STREQ(actionName(ACT_FORMAT_ALL), "format-all");
  EXPECT_STREQ(actionName(9), "?");
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
