#pragma once
// The GPS detection at boot, without holding up boot. A serial receiver is detected by hearing it speak; the boot used
// to wait up to GPS_DETECT_TIMEOUT_MS for that inside sensors.begin(), so a board with the GPS pins but no receiver
// fitted lost the whole wait before its UI, its radio loop and its first USB answer. Now begin() opens the window and
// loop() polls it: heard data settles it as found, the deadline passing settles it as not found, with the same
// deadline as before. No dependencies, so the native tests use it as it is.
#include <stdint.h>

#ifndef GPS_DETECT_TIMEOUT_MS
  #define GPS_DETECT_TIMEOUT_MS 5000
#endif

struct GpsDetectWindow {
  enum State : uint8_t { DETECT_IDLE, DETECT_PENDING, DETECT_FOUND, DETECT_NONE };

  State state = DETECT_IDLE;
  uint32_t deadline = 0;

  void start(uint32_t now_ms, uint32_t timeout_ms = GPS_DETECT_TIMEOUT_MS) {
    state = DETECT_PENDING;
    deadline = now_ms + timeout_ms;
  }

  bool pending() const { return state == DETECT_PENDING; }

  // One look: heard is whether the receiver has sent anything. Data heard at the deadline still counts as found,
  // as it did in the blocking wait. Once settled, the answer no longer changes.
  State poll(uint32_t now_ms, bool heard) {
    if (state != DETECT_PENDING) return state;
    if (heard) state = DETECT_FOUND;
    else if ((int32_t)(now_ms - deadline) >= 0) state = DETECT_NONE;
    return state;
  }
};
