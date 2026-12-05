#pragma once
// What the Companion's screen (this directory) asks the Companion role that runs it. The screen reaches the mesh through
// BaseChatMesh, as upstream's does; these are the facts of this firmware's Companion that BaseChatMesh does not carry: the
// front page's last reception and the connectivity mode. examples/companion_radio/main.cpp defines them.
#include <stdint.h>

namespace CompanionHost {

bool lastRx(uint32_t* ms);   // when a LoRa packet was last received (millis); false before the first
#ifdef ENABLE_CONNMODE
uint8_t connectivityMode();   // ConnMode::BLE or ConnMode::WIFI: the mode the device booted into
bool requestConnectivityMode(uint8_t want, uint8_t caller);   // the device button's switch (saves, then restarts)
#endif

}  // namespace CompanionHost
