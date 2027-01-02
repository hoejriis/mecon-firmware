#pragma once
// The BLE link's events on their way to the debug ring (DebugRing.h, docs/contract/DEBUG.md section 5).
//
// A BLE stack calls back on its own task and the ring is written from the main loop only, so a callback leaves a note
// here and the loop writes it down: note() never waits, never allocates and never touches the ring. One task notes (the
// stack's callback task) and one drains (the loop), so two counters are the whole synchronisation.
//
// Anyone in radio range can connect and fail to pair, as often as they like, and each try is two or three events. So the
// loop writes at most RATE_BURST of them at once and one more every RATE_MS, and leaves the rest out: a neighbour cannot
// push the Wi-Fi and update history out of the ring. What was left out, or found no room here, is counted in `skipped`
// of the next BLE event.
//
// A note holds the event, the stack's raw code and a reason; never a PIN, a key or the central's address.
#include <atomic>
#include <stdint.h>
#include "DebugRing.h"

namespace BleEvents {

enum Kind : uint8_t { CONNECT, AUTHENTICATED, AUTH_FAILED, DISCONNECT };
enum Why : uint8_t { W_NONE, W_OTHER, W_TIMEOUT, W_PEER, W_LOCAL, W_PIN, W_KEY_MISSING, W_AUTH, W_COUNT };

const char* whyName(uint8_t w);
// A disconnect reason, or an encryption that failed, as the Bluetooth controller error code both stacks pass on.
Why hciWhy(uint8_t hci);
// A pairing that failed, as the Security Manager's reason code.
Why smWhy(uint8_t sm);
// NimBLE's status: an error's base says which layer gave it (host/ble_hs.h).
Why nimbleWhy(int status);
// The nRF52 SoftDevice's BLE_GAP_SEC_STATUS_*: 0x01 a timeout, 0x80 plus the Security Manager's code otherwise.
Why nrfWhy(uint8_t status);

struct Note {
  uint8_t kind, why;
  bool has_code;
  int32_t code;
};

const uint8_t SLOTS = 8;                // a power of two: the counters wrap
const uint32_t RATE_BURST = 12;
const uint32_t RATE_MS = 5000;

struct State {
  Note n[SLOTS];
  std::atomic<uint8_t> put{0}, got{0};  // put: the callback task's; got: the loop's
  std::atomic<uint8_t> lost{0};         // notes that found no slot, up to 255 (the callback task's)
  uint8_t lost_told = 0;                // the rest is the loop's
  uint32_t skipped = 0;
  uint32_t tokens = RATE_BURST, last_ms = 0;
};
State& state();   // for the native test

// From the stack's callback task.
void note(Kind k, Why why = W_NONE);
void noteCode(Kind k, Why why, int32_t code);
// From the main loop, every pass: the notes so far, into the ring.
void drain(uint32_t now);

}  // namespace BleEvents
