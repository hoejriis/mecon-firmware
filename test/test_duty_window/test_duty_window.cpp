#include <gtest/gtest.h>
#include "helpers/DutyWindow.h"

using mesh::DutyWindow;

static const uint32_t TEN = 360000, ONE = 36000;        // an hour's limit at 10 % and at 1 %, in ms
static const uint32_t BAND_10 = 869400, BAND_1 = 868000; // the bands' lower edges, kHz

TEST(DutyWindow, IsSeededOnceAtTheLimit) {
  DutyWindow w;
  w.reset(0);
  w.seed(0, TEN, BAND_10);
  EXPECT_EQ(w.sum(), TEN);
  w.advance(10 * DUTY_BIN_MS);
  const uint32_t aged = w.sum();
  EXPECT_LT(aged, TEN);
  w.seed(10 * DUTY_BIN_MS, TEN, BAND_10);
  EXPECT_EQ(w.sum(), aged);
}

TEST(DutyWindow, WithinABandAnotherLimitKeepsTheAirtime) {
  DutyWindow w;
  w.reset(0);
  w.seed(0, TEN, BAND_10);
  w.record(0, 5000);
  w.seed(1000, TEN / 2, BAND_10);   // the user's own limit
  EXPECT_EQ(w.sum(), TEN + 5000);
}

TEST(DutyWindow, AChangeOfBandReplacesTheBinsAndTheTotal) {
  DutyWindow w;
  w.reset(0);
  w.seed(0, TEN, BAND_10);
  w.record(0, 5000);
  w.seed(1000, ONE, BAND_1);
  EXPECT_EQ(w.sum(), ONE);
  // Every bin holds the new seed: half an hour frees half of it, and the whole hour all of it.
  w.advance(60 * DUTY_BIN_MS);
  EXPECT_NEAR(w.sum(), ONE / 2, ONE / 100);
  w.advance((DUTY_NUM_BINS + 1) * DUTY_BIN_MS);
  EXPECT_EQ(w.sum(), 0U);
}

TEST(DutyWindow, TheNewHourStartsAtTheChangeAfterAnIdleTimeToo) {
  DutyWindow w;
  w.reset(0);
  w.seed(0, TEN, BAND_10);
  const unsigned long later = 3 * DUTY_WINDOW_MS;   // not used in between
  w.seed(later, ONE, BAND_1);
  w.advance(later);
  EXPECT_EQ(w.sum(), ONE);
  w.advance(later + DUTY_WINDOW_MS / 2);
  EXPECT_GT(w.sum(), ONE / 3);
}

TEST(DutyWindow, BackInTheFirstBandTheHourIsSeededAgain) {
  DutyWindow w;
  w.reset(0);
  w.seed(0, TEN, BAND_10);
  w.advance(100 * DUTY_BIN_MS);
  w.seed(100 * DUTY_BIN_MS, ONE, BAND_1);
  w.seed(100 * DUTY_BIN_MS, TEN, BAND_10);
  EXPECT_EQ(w.sum(), TEN);          // never an empty hour through a change there and back
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
