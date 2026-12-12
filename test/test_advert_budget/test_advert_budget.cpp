#include <gtest/gtest.h>
#include "helpers/AdvertBudget.h"

using namespace mesh;

// About what one advert costs: 1.3 s on SF10/125 (seen on a bench Repeater: 101 s over 78 sends), and about half
// that on the 869.618 MHz, 62.5 kHz, SF8 preset.
static const uint32_t AIR_SF10 = 1300, AIR_SF8 = 650;
static const uint32_t LIMIT_1PCT = 36000, LIMIT_10PCT = 360000;   // duty limit as airtime per hour
static const uint32_t TWO_MIN = 2 * 60 * 1000;

TEST(AdvertBudget, Sf10OnAOnePercentBandStretchesTheTwoMinuteAdvert) {
  // 25% of 36 s is 9 s an hour: at 1.3 s each, at most 6.9 adverts an hour, so about one every 520 s.
  const uint32_t ms = advertIntervalMs(TWO_MIN, AIR_SF10, LIMIT_1PCT);
  EXPECT_EQ(ms, 520000u);
  EXPECT_GT(ms, TWO_MIN);
  // An hour of them stays within the share.
  EXPECT_LE((uint64_t)AIR_SF10 * 3600000ULL / ms, (uint64_t)LIMIT_1PCT * ADVERT_DUTY_SHARE_PCT / 100);
}

TEST(AdvertBudget, Sf8OnATenPercentBandKeepsTheTwoMinuteAdvert) {
  EXPECT_EQ(advertIntervalMs(TWO_MIN, AIR_SF8, LIMIT_10PCT), TWO_MIN);
}

TEST(AdvertBudget, ALongerConfiguredIntervalIsKept) {
  const uint32_t hour = 60 * 60 * 1000;
  EXPECT_EQ(advertIntervalMs(hour, AIR_SF10, LIMIT_1PCT), hour);
  EXPECT_EQ(advertIntervalMs(47 * hour, AIR_SF10, LIMIT_1PCT), 47 * hour);   // the flood advert
}

TEST(AdvertBudget, OffStaysOff) {
  EXPECT_EQ(advertIntervalMs(0, AIR_SF10, LIMIT_1PCT), 0u);
}

TEST(AdvertBudget, NoEstimateYetKeepsTheConfiguredInterval) {
  EXPECT_EQ(advertMinIntervalMs(0, LIMIT_1PCT), 0u);
  EXPECT_EQ(advertIntervalMs(TWO_MIN, 0, LIMIT_1PCT), TWO_MIN);
  EXPECT_EQ(advertIntervalMs(TWO_MIN, AIR_SF10, 0), TWO_MIN);
}

TEST(AdvertBudget, TheMinimumIsRoundedUp) {
  // 1 ms of airtime against a 7 ms share: 3600000 / 7 = 514285.7, so 514286.
  EXPECT_EQ(advertMinIntervalMs(1, 28, 25), 514286u);
}

TEST(AdvertBudget, ATinyLimitAllowsAtMostOneAnHour) {
  EXPECT_EQ(advertMinIntervalMs(AIR_SF10, 3), 3600000u);   // 25% of 3 ms rounds to no share at all
}

TEST(AdvertBudget, AnAdvertOverTheWholeShareSpacesBeyondAnHour) {
  // 30 s of airtime against a 9 s share: one every 12000 s.
  EXPECT_EQ(advertMinIntervalMs(30000, LIMIT_1PCT), 12000000u);
}

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
