#include "BleEvents.h"

// Size over speed: a few short entries a second at most, and the nRF52 Companions have little flash left.
#pragma GCC optimize("Os")

namespace BleEvents {

static_assert(Debug::E_BLE_CONNECT + AUTHENTICATED == Debug::E_BLE_AUTHENTICATED &&
              Debug::E_BLE_CONNECT + AUTH_FAILED == Debug::E_BLE_AUTH_FAILED &&
              Debug::E_BLE_CONNECT + DISCONNECT == Debug::E_BLE_DISCONNECT, "drain() counts on Kind's order");

const char* whyName(uint8_t w) {
  static const char* const N[W_COUNT] = {nullptr, "other", "timeout", "peer", "local", "pin", "key-missing", "auth"};
  return N[w < W_COUNT ? w : (uint8_t)W_OTHER];
}
Why hciWhy(uint8_t hci) {
  switch (hci) {
    case 0x08: case 0x22: return W_TIMEOUT;             // supervision, link-layer response
    case 0x13: case 0x14: case 0x15: return W_PEER;     // the central's user, low resources, power off
    case 0x16: return W_LOCAL;                          // this device ended it
    case 0x05: return W_AUTH;                           // authentication failure
    case 0x06: return W_KEY_MISSING;                    // one side forgot the bond
    default: return W_OTHER;
  }
}
Why smWhy(uint8_t sm) {
  switch (sm) {
    case 0x01: case 0x04: return W_PIN;                 // passkey entry failed, confirm value failed: the wrong PIN
    case 0x03: return W_AUTH;                           // the central cannot meet the authentication asked for
    default: return W_OTHER;
  }
}
Why nimbleWhy(int status) {
  switch (status & ~0xff) {
    case 0x200: return hciWhy((uint8_t)status);
    case 0x400: case 0x500: return smWhy((uint8_t)status);   // this side's Security Manager, the peer's
    default: return status == 13 ? W_TIMEOUT : W_OTHER;       // BLE_HS_ETIMEOUT
  }
}
Why nrfWhy(uint8_t status) {
  return status == 0x01 ? W_TIMEOUT : status > 0x80 ? smWhy((uint8_t)(status - 0x80)) : W_OTHER;
}

State& state() {
  static State s;
  return s;
}

static void push(const Note& n) {
  State& s = state();
  const uint8_t put = s.put.load(std::memory_order_relaxed);
  if ((uint8_t)(put - s.got.load(std::memory_order_acquire)) >= SLOTS) {
    s.lost.store((uint8_t)(s.lost.load(std::memory_order_relaxed) + 1), std::memory_order_relaxed);
    return;
  }
  s.n[put % SLOTS] = n;
  s.put.store((uint8_t)(put + 1), std::memory_order_release);
}

void note(Kind k, Why why) { push({k, why, false, 0}); }
void noteCode(Kind k, Why why, int32_t code) { push({k, why, true, code}); }

void drain(uint32_t now) {
  State& s = state();
  const uint32_t gained = (now - s.last_ms) / RATE_MS;
  if (gained) {
    s.tokens = gained >= RATE_BURST - s.tokens ? RATE_BURST : s.tokens + gained;
    s.last_ms += gained * RATE_MS;
  }
  uint8_t got = s.got.load(std::memory_order_relaxed);
  while (got != s.put.load(std::memory_order_acquire)) {
    const Note n = s.n[got % SLOTS];
    s.got.store(++got, std::memory_order_release);
    if (!s.tokens) { s.skipped++; continue; }
    s.tokens--;
    const uint8_t lost = s.lost.load(std::memory_order_relaxed);
    s.skipped += (uint8_t)(lost - s.lost_told);
    s.lost_told = lost;
    Debug::Rec r((Debug::Ev)(Debug::E_BLE_CONNECT + n.kind));   // Kind is in the ring's order
    if (n.has_code) r.code(n.code);
    if (n.kind == AUTH_FAILED || n.kind == DISCONNECT) r.str("name", whyName(n.why));
    if (s.skipped) { r.unum("skipped", s.skipped); s.skipped = 0; }
  }
}

}  // namespace BleEvents
