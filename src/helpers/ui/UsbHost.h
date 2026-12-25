#pragma once
// Whether a host is on the USB cable, for the front page's "Connected via USB" (FrontPage.h). Pure, so the native tests run it.
//
// What the board can measure: the time since the console last received a byte, and, on a USB CDC port whose core reports it
// (the nRF52 Adafruit core: `Serial` converts to the host's DTR line), whether a host has the port open. A host that
// opened the port and polls rarely (the mecon Connector re-checks every 10 minutes) is quiet for far longer than a minute,
// so the line state decides when there is one: open means held, closed means gone. Without a line signal (a UART or a
// core that does not report it) only the quiet time is left, with a window of the Connector's cadence plus margin.
// Either way a host that has not spoken since boot is never claimed.
#include <stdint.h>

namespace UsbHost {

static const uint32_t QUIET_WINDOW_MS = 15UL * 60UL * 1000UL;   // 10 min cadence + 5 min margin

// seen: a console byte arrived since boot; last_ms: millis() of the latest one; now_ms: millis().
// line_known: this port reports the host's open/closed line; line_open: its state, when known.
inline bool present(bool seen, uint32_t last_ms, uint32_t now_ms, bool line_known, bool line_open) {
  if (!seen) return false;
  if (line_known) return line_open;
  return (uint32_t)(now_ms - last_ms) < QUIET_WINDOW_MS;
}

}  // namespace UsbHost
