#include "RebootLoop.h"

#if defined(ESP_PLATFORM)   // the real ESP-IDF: the simulator defines ESP32 without it
#include <esp_attr.h>
#include <esp_system.h>
static RTC_NOINIT_ATTR RebootLoop::Record g_reboot_loop;   // survives a software reset, not a power cut
static bool powerOn() { return esp_reset_reason() == ESP_RST_POWERON; }
#else
static RebootLoop::Record g_reboot_loop;
static bool powerOn() { return true; }
#endif

namespace RebootLoop {
Record& record() {
  static bool checked = false;
  if (!checked) {
    checked = true;
    onBoot(g_reboot_loop, powerOn());
  }
  return g_reboot_loop;
}
}  // namespace RebootLoop
