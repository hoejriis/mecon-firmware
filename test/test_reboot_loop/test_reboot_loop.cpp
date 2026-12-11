#include <gtest/gtest.h>
#include <string.h>
#include "helpers/RebootLoop.h"
#include "helpers/wifi/WifiCore.h"

using namespace RebootLoop;

namespace {

const uint32_t MIN = 60UL * 1000UL;
const uint32_t BASE = 10 * MIN;   // the Wi-Fi reboot net's own wait (WifiTiming::reboot_after_ms)

Record garbage(uint8_t fill) {
  Record r;
  memset(&r, fill, sizeof(r));
  return r;
}

Record fresh() {
  Record r = garbage(0);
  onBoot(r, true);
  return r;
}

// A software reset after `n` watchdog reboots in a row, each preceded by its boot.
Record afterReboots(int n) {
  Record r = fresh();
  for (int i = 0; i < n; i++) {
    onBoot(r, false);
    noteReboot(r, R_WIFI);
  }
  onBoot(r, false);
  return r;
}

}  // namespace

TEST(RebootLoop, APowerOnResetStartsClean) {
  Record r = garbage(0xA5);
  onBoot(r, true);
  EXPECT_TRUE(valid(r));
  EXPECT_EQ(r.count, 0);
  EXPECT_EQ(r.last, R_NONE);
}

TEST(RebootLoop, ARecordLeftByAnythingElseIsCleared) {
  Record r = garbage(0x5C);
  onBoot(r, false);
  EXPECT_TRUE(valid(r));
  EXPECT_EQ(r.count, 0);
}

TEST(RebootLoop, ACountSurvivesASoftwareReset) {
  Record r = afterReboots(2);
  EXPECT_TRUE(valid(r));
  EXPECT_EQ(r.count, 2);
  EXPECT_EQ(r.last, R_WIFI);
}

TEST(RebootLoop, APowerOnResetEndsTheRun) {
  Record r = afterReboots(5);
  onBoot(r, true);
  EXPECT_EQ(r.count, 0);
  EXPECT_EQ(waitMs(r, BASE), BASE);
}

TEST(RebootLoop, AFlippedCountReadsAsInvalid) {
  Record r = afterReboots(4);
  r.count = 1;   // a half-written record
  EXPECT_FALSE(valid(r));
  onBoot(r, false);
  EXPECT_EQ(r.count, 0);
}

TEST(RebootLoop, TheFirstThreeRebootsWaitOnlyTheWatchdogsOwnTime) {
  for (int n = 0; n < FREE; n++) EXPECT_EQ(waitMs(afterReboots(n), BASE), BASE) << n;
}

TEST(RebootLoop, EachRebootAfterThatWaitsTwiceAsLong) {
  EXPECT_EQ(waitMs(afterReboots(3), BASE), 20 * MIN);
  EXPECT_EQ(waitMs(afterReboots(4), BASE), 40 * MIN);
  EXPECT_EQ(waitMs(afterReboots(5), BASE), 80 * MIN);
  EXPECT_EQ(waitMs(afterReboots(6), BASE), 160 * MIN);
  EXPECT_EQ(waitMs(afterReboots(7), BASE), 320 * MIN);
}

TEST(RebootLoop, TheWaitStopsGrowingAtSixHours) {
  EXPECT_EQ(waitMs(afterReboots(8), BASE), WAIT_MAX_MS);
  EXPECT_EQ(waitMs(afterReboots(40), BASE), WAIT_MAX_MS);
  EXPECT_EQ(waitMs(afterReboots(300), BASE), WAIT_MAX_MS);   // the count saturates, the wait does not wrap
  EXPECT_EQ(afterReboots(300).count, 255);
}

TEST(RebootLoop, ALongerOwnWaitIsNeverShortened) {
  EXPECT_EQ(waitMs(afterReboots(10), 7 * 3600UL * 1000UL), 7 * 3600UL * 1000UL);
}

TEST(RebootLoop, AnInvalidRecordNeverLengthensTheWait) {
  EXPECT_EQ(waitMs(garbage(0xFF), BASE), BASE);
}

TEST(RebootLoop, AHealthyPeriodEndsTheRun) {
  Record r = afterReboots(6);
  noteHealthy(r);
  EXPECT_TRUE(valid(r));
  EXPECT_EQ(r.count, 0);
  EXPECT_EQ(waitMs(r, BASE), BASE);
  onBoot(r, false);   // and it stays ended across the next reset
  EXPECT_EQ(r.count, 0);
}

TEST(RebootLoop, AHealthyPeriodOnAnInvalidRecordLeavesAValidOne) {
  Record r = garbage(0x33);
  noteHealthy(r);
  EXPECT_TRUE(valid(r));
  EXPECT_EQ(r.count, 0);
}

TEST(RebootLoop, ARebootOnAnInvalidRecordCountsFromOne) {
  Record r = garbage(0x77);
  noteReboot(r, R_WIFI);
  EXPECT_TRUE(valid(r));
  EXPECT_EQ(r.count, 1);
}

TEST(RebootLoop, ReasonsHaveNames) {
  EXPECT_STREQ(reasonName(R_NONE), "none");
  EXPECT_STREQ(reasonName(R_WIFI), "wifi");
}

// The constants the docs state (docs/WIFI.md, "Reboot loops").
TEST(RebootLoop, TheDocumentedConstants) {
  EXPECT_EQ(FREE, 3);
  EXPECT_EQ(WAIT_MAX_MS, 6UL * 3600UL * 1000UL);
  EXPECT_EQ(HEALTHY_MS, 30UL * 60UL * 1000UL);
  EXPECT_EQ(WifiTiming().reboot_after_ms, BASE);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
