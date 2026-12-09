#include <gtest/gtest.h>
#include "helpers/sensors/GpsDetectWindow.h"

// The boot's GPS detection, settled from loop() (src/helpers/sensors/GpsDetectWindow.h).

TEST(GpsDetectWindow, NothingIsPendingBeforeItStarts) {
  GpsDetectWindow w;
  EXPECT_FALSE(w.pending());
  EXPECT_EQ(w.poll(0, true), GpsDetectWindow::DETECT_IDLE);   // a look before start settles nothing
  EXPECT_FALSE(w.pending());
}

TEST(GpsDetectWindow, SilenceKeepsItPendingUntilTheDeadline) {
  GpsDetectWindow w;
  w.start(1000);
  EXPECT_TRUE(w.pending());
  EXPECT_EQ(w.poll(1000, false), GpsDetectWindow::DETECT_PENDING);
  EXPECT_EQ(w.poll(1000 + GPS_DETECT_TIMEOUT_MS - 1, false), GpsDetectWindow::DETECT_PENDING);
  EXPECT_EQ(w.poll(1000 + GPS_DETECT_TIMEOUT_MS, false), GpsDetectWindow::DETECT_NONE);
  EXPECT_FALSE(w.pending());
}

TEST(GpsDetectWindow, TheDefaultDeadlineIsTheOldWait) {
  EXPECT_EQ(GPS_DETECT_TIMEOUT_MS, 5000);
  GpsDetectWindow w;
  w.start(0);
  EXPECT_EQ(w.poll(4999, false), GpsDetectWindow::DETECT_PENDING);
  EXPECT_EQ(w.poll(5000, false), GpsDetectWindow::DETECT_NONE);
}

TEST(GpsDetectWindow, DataHeardSettlesItAsFound) {
  GpsDetectWindow w;
  w.start(1000);
  EXPECT_EQ(w.poll(1200, false), GpsDetectWindow::DETECT_PENDING);
  EXPECT_EQ(w.poll(1300, true), GpsDetectWindow::DETECT_FOUND);
  EXPECT_FALSE(w.pending());
}

TEST(GpsDetectWindow, DataHeardAtTheDeadlineStillCounts) {
  GpsDetectWindow w;
  w.start(1000);
  EXPECT_EQ(w.poll(1000 + GPS_DETECT_TIMEOUT_MS, true), GpsDetectWindow::DETECT_FOUND);
}

TEST(GpsDetectWindow, DataHeardLateStillCountsIfTheLoopWasLate) {
  // A loop pass that came long after the deadline: data waiting then was there by the deadline too, as the blocking
  // wait would have seen it.
  GpsDetectWindow w;
  w.start(1000);
  EXPECT_EQ(w.poll(1000 + 3 * GPS_DETECT_TIMEOUT_MS, true), GpsDetectWindow::DETECT_FOUND);
}

TEST(GpsDetectWindow, ASettledAnswerNoLongerChanges) {
  GpsDetectWindow none;
  none.start(0, 100);
  EXPECT_EQ(none.poll(100, false), GpsDetectWindow::DETECT_NONE);
  EXPECT_EQ(none.poll(200, true), GpsDetectWindow::DETECT_NONE);   // a receiver speaking later is not a boot detection

  GpsDetectWindow found;
  found.start(0, 100);
  EXPECT_EQ(found.poll(10, true), GpsDetectWindow::DETECT_FOUND);
  EXPECT_EQ(found.poll(500, false), GpsDetectWindow::DETECT_FOUND);
}

TEST(GpsDetectWindow, TheDeadlineHoldsAcrossTheMillisWrap) {
  GpsDetectWindow w;
  const uint32_t start = 0xFFFFFFFFu - 1000;   // the deadline falls after millis() wraps
  w.start(start);
  EXPECT_EQ(w.poll(start + 500, false), GpsDetectWindow::DETECT_PENDING);
  EXPECT_EQ(w.poll(3000, false), GpsDetectWindow::DETECT_PENDING);   // wrapped, 3,999 ms in
  EXPECT_EQ(w.poll(start + GPS_DETECT_TIMEOUT_MS, false), GpsDetectWindow::DETECT_NONE);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
