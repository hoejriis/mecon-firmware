#pragma once
// The names of the reset reasons ESP-IDF 5 added (esp_reset_reason_t 11 to 15), by number: an older SDK does not name
// them, and a native test can read them. The earlier ones are named in ESP32Board.h. Null for any other reason.
inline const char* espLateResetName(int reason) {
  switch (reason) {
    case 11: return "USB peripheral reset";
    case 12: return "JTAG reset";
    case 13: return "eFuse error reset";
    case 14: return "Power glitch reset";
    case 15: return "CPU lockup reset";
    default: return nullptr;
  }
}
