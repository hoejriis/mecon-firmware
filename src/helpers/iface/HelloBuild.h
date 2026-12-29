#pragma once
// hello's members that say which build runs and on which board (docs/contract/DEVICE_INTERFACE.md section 4), shared by the
// Companion and the Repeater/Room console:
//   commit         the commit the image was built from, 12 hex characters; left out of a build made without git
//   image_sha256   the SHA-256 of the application image in flash; left out where the device cannot tell
//   mac            the board's own hardware address, over the cable only: it names one board for good, and nobody on a
//                  broker needs it
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "IfaceJson.h"
#include "helpers/MeconVersion.h"
#include "helpers/updates/UpdService.h"
#if defined(ESP32) || defined(NRF52_PLATFORM)
#include <Arduino.h>
#endif

namespace Iface {

// "aa:bb:cc:dd:ee:ff": on an ESP32 the chip's base address, as esptool prints it; on an nRF52 the BLE address the
// SoftDevice takes from the chip (FICR), whether BLE runs or not. False where there is none.
inline bool boardMac(char out[18]) {
  uint8_t b[6];
#if defined(SIM_FREE_HEAP)   // the simulated board: a locally administered address, the same on every node
  static const uint8_t SIM[6] = {0x02, 0x4d, 0x45, 0x43, 0x4f, 0x4e};
  memcpy(b, SIM, 6);
#elif defined(ESP32)
  const uint64_t m = ESP.getEfuseMac();   // the first byte of the address is the lowest
  for (int i = 0; i < 6; i++) b[i] = (uint8_t)(m >> (8 * i));
#elif defined(NRF52_PLATFORM)
  const uint32_t lo = NRF_FICR->DEVICEADDR[0], hi = NRF_FICR->DEVICEADDR[1];
  b[0] = (uint8_t)(hi >> 8) | 0xC0;       // a random static address: its two top bits are set
  b[1] = (uint8_t)hi;
  for (int i = 0; i < 4; i++) b[2 + i] = (uint8_t)(lo >> (24 - 8 * i));
#else
  (void)b; (void)out;
  return false;
#endif
#if defined(SIM_FREE_HEAP) || defined(ESP32) || defined(NRF52_PLATFORM)
  snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", b[0], b[1], b[2], b[3], b[4], b[5]);
  return true;
#endif
}

// The bytes writeHelloBuild() takes at most, each member with its comma: ,"commit":"<12>" ,"image_sha256":"<64>" ,"mac":"<17>"
const size_t HELLO_BUILD_LEN = 24 + 82;
const size_t HELLO_BUILD_MAC_LEN = 26;

// They go on the last page of the capability list, after it, so the pages before are what they were without them: a manager that
// reads only the first page loses no capability to them. True when they do not fit there: one more page then has them alone.
inline bool helloBuildNeedsPage(const JsonWriter& w, size_t room, bool cable) {
  return w.size() + HELLO_BUILD_LEN + (cable ? HELLO_BUILD_MAC_LEN : 0) > room;
}

inline void writeHelloBuild(JsonWriter& w, const Upd::UpdateService& updates, bool cable) {
  if (strcmp(MECON_COMMIT, "unknown") != 0) { w.key("commit"); w.str(MECON_COMMIT); }
  updates.writeImageHash(w);
  char mac[18];
  if (cable && boardMac(mac)) { w.key("mac"); w.str(mac); }
}

}  // namespace Iface
