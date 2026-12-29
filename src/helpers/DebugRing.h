#pragma once
// The debug ring (docs/contract/DEBUG.md section 3): what the connectivity, update and boot code did, as it happened,
// kept whether or not anyone listens. The `debug` stream and `debug.list` read it; nothing else does.
//
// - Writing never waits and never allocates: an entry is filled in place in its slot and sealed with a check word.
//   Entries are written from the main loop only (the Wi-Fi task's events reach the ring through WifiController::loop,
//   a BLE stack's through BleEvents.h).
// - The store lives in RAM a soft reset, a watchdog reset or a crash leaves alone (an ESP32's .noinit, an nRF52's
//   .noinit section). At the first use of a boot the last BEFORE entries of the boot before are moved to their own slots
//   and the ring starts again; a power-on reset clears them instead. An entry whose check word does not match (a reset
//   while it was written, RAM that was never written) is not shown.
// - An entry holds names as numbers (its event), never pointers: the boot before may have run other firmware.
// - What an entry may hold is in DEBUG.md section 2. A producer passes only those facts: never a passphrase, a password,
//   a token, a key, a client id, a signed URL or message text. The secret search test holds every producer to it.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

namespace Debug {

// Every event the firmware can write, with its subsystem and name (DEBUG.md section 5). New events go at the end: the
// number is what the boot before's entries hold.
enum Ev : uint8_t {
  E_BOOT_RESET = 0,
  E_WIFI_SCAN,
  E_WIFI_JOIN,
  E_WIFI_JOINED,
  E_WIFI_DROP,
  E_WIFI_BACKOFF,
  E_BLE_CONNECT,
  E_BLE_AUTHENTICATED,
  E_BLE_AUTH_FAILED,
  E_BLE_DISCONNECT,
  E_PROVISION_STARTED,
  E_PROVISION_COMPLETED,
  E_PROVISION_FAILED,
  E_CONFIG_WRITE,
  E_MQTT_CONNECT,
  E_TLS_RESULT,
  E_MQTT_SESSION,
  E_MQTT_DROP,
  E_UPDATE_RECEIVED,
  E_UPDATE_DOWNLOADING,
  E_UPDATE_VERIFIED,
  E_UPDATE_APPLIED,
  E_UPDATE_FAILED,
  E_MSG_TX,
  E_MSG_RX,
  E_MSG_ACK,
  E_MSG_DROP,
  E_MSG_HOLD,
  E_COUNT
};
struct EvDef {
  const char* sub;
  const char* ev;
  bool has_code;   // the event carries the platform's raw code (null when the platform gave none)
};
inline const EvDef& evDef(uint8_t e) {
  static const EvDef T[E_COUNT] = {
    {"boot", "reset", true},
    {"wifi", "scan", false},
    {"wifi", "join", false},
    {"wifi", "joined", false},
    {"wifi", "drop", true},
    {"wifi", "backoff", false},
    {"ble", "connect", false},
    {"ble", "authenticated", false},
    {"ble", "auth-failed", true},
    {"ble", "disconnect", true},
    {"provision", "started", false},
    {"provision", "completed", false},
    {"provision", "failed", false},
    {"config", "write", false},
    {"mqtt", "connect", false},
    {"tls", "result", true},
    {"mqtt", "session", true},
    {"mqtt", "drop", true},
    {"update", "received", false},
    {"update", "downloading", false},
    {"update", "verified", false},
    {"update", "applied", false},
    {"update", "failed", false},
    {"msg", "tx", false},
    {"msg", "rx", false},
    {"msg", "ack", false},
    {"msg", "drop", false},
    {"msg", "hold", false},
  };
  return T[e < E_COUNT ? e : 0];
}

#if defined(NRF52_PLATFORM)
const unsigned CAPACITY = 32;   // entries of this boot
const unsigned BEFORE = 8;      // entries kept from the boot before
#else
const unsigned CAPACITY = 64;
const unsigned BEFORE = 16;
#endif
const size_t FIELDS = 76;       // the event's own members, as JSON text

const uint8_t F_SET = 1;        // the slot holds an entry
const uint8_t F_CODE = 2;       // code was given
const uint8_t F_CUT = 4;        // a member did not fit and was left out

struct Entry {                  // 96 bytes
  uint32_t seq;                 // counts per boot from 0
  uint32_t up_ms;
  uint32_t ts;                  // Unix seconds; 0 while the clock was not set
  int32_t code;                 // the platform's code; on an event without one, how many were left out before it
  uint8_t ev;
  uint8_t flags;
  uint16_t check;
  char f[FIELDS];               // `"key":value,...`, NUL-terminated, already JSON
};
static_assert(sizeof(Entry) == 96, "a debug entry is 96 bytes (DEBUG.md section 3)");

struct Store {
  uint32_t magic;
  uint32_t written;             // entries written this boot; the next one's seq
  uint32_t before_n;            // entries of the boot before in `before`, oldest first
  Entry cur[CAPACITY];
  Entry before[BEFORE];
};
const uint32_t MAGIC = 0x44424731;   // "DBG1"

inline uint16_t checkOf(const Entry& e) {
  // Over every byte but the check word itself: a slot half written when the board reset does not match.
  const uint8_t* p = reinterpret_cast<const uint8_t*>(&e);
  uint32_t a = 0x5a5a, b = 0;
  for (size_t i = 0; i < sizeof(Entry); i++) {
    if (i == offsetof(Entry, check) || i == offsetof(Entry, check) + 1) continue;
    a = (a + p[i]) % 65521;
    b = (b + a) % 65521;
  }
  return (uint16_t)(a ^ (b << 3) ^ (b >> 5));
}
inline bool valid(const Entry& e) {
  return (e.flags & F_SET) && e.ev < E_COUNT && e.check == checkOf(e) && memchr(e.f, 0, FIELDS) != nullptr;
}

// The clock for `ts`: Unix seconds, 0 while it is not set. Registered by the role's main; none: every ts is null.
typedef uint32_t (*ClockFn)(void* user);
ClockFn& clockFn();
void*& clockUser();
uint32_t upMs();   // millis()

// The store and its boot capture. `keep_before`: whether the reset that started this boot leaves RAM as it was (false
// after a power-on reset or a power cut). Called once, at the first use of the boot.
Store& store();
void capture(Store& s, bool keep_before);
// The platform's answer for this boot (DebugRing.cpp). An allowlist: only the resets known to leave RAM alone keep it.
bool resetKeepsRam();
// ESP32, by esp_reset_reason_t's number (checked against the SDK's names in DebugRing.cpp): a software reset, a panic and
// the watchdogs keep RAM. A power-on, a brownout, a wake from deep sleep (its DRAM was off), the reset pin, SDIO, an
// unknown reason or one a later SDK adds do not.
inline bool espResetKeepsRam(int r) { return r == 3 || r == 4 || r == 5 || r == 6 || r == 7; }
// nRF52, by RESETREAS: the reset pin, the watchdog, a soft reset and a CPU lockup keep RAM. None set (a power-on or a
// supply dip), or a wake from System OFF or any other source set beside them, does not.
const uint32_t NRF_KEEPS_RAM = 0x0000000Fu;   // RESETPIN, DOG, SREQ, LOCKUP
inline bool nrfResetKeepsRam(uint32_t resetreas) { return resetreas != 0 && (resetreas & ~NRF_KEEPS_RAM) == 0; }
// For the native tests: start a boot on this store as the firmware would (the store survives, as RAM does).
void bootForTests(bool keep_before);

// One entry being written: claims the next slot, takes members, seals the slot when it goes out of scope.
class Rec {
public:
  explicit Rec(Ev e);
  ~Rec();
  // On an event that carries no code (EvDef::has_code), the number is written as `skipped`: outside the fields, which a
  // message entry fills.
  Rec& code(int32_t c) { _e->code = c; _e->flags |= F_CODE; return *this; }
  Rec& num(const char* k, int32_t v) { char b[12]; snprintf(b, sizeof(b), "%ld", (long)v); return member(k, b); }
  Rec& unum(const char* k, uint32_t v) { char b[12]; snprintf(b, sizeof(b), "%lu", (unsigned long)v); return member(k, b); }
  Rec& boolean(const char* k, bool v) { return member(k, v ? "true" : "false"); }
  Rec& null(const char* k) { return member(k, "null"); }
  Rec& str(const char* k, const char* v);         // null when v is null
  Rec& list(const char* k, const class List& l);  // an array built with List; its cut marks the entry cut
  Rec(const Rec&) = delete;
  Rec& operator=(const Rec&) = delete;
private:
  Rec& member(const char* k, const char* value);
  Entry* _e;
  size_t _n = 0;
};

// What a reader sees.
inline uint32_t written() { return store().written; }
// The entry of this boot with this seq, or null when it was overwritten or does not hold.
const Entry* at(uint32_t seq);
inline uint32_t oldest() { const uint32_t w = written(); return w > CAPACITY ? w - CAPACITY : 0; }
inline uint32_t beforeCount() { return store().before_n; }
inline const Entry* beforeAt(uint32_t i) { return i < store().before_n ? &store().before[i] : nullptr; }

// An entry as its JSON object: {"seq","up_ms","ts","sub","ev"[,"code"],<members>[,"cut":true][,"history":true]}.
// Returns the length written, or -1 when it does not fit (FORMAT_MAX always does).
const size_t FORMAT_MAX = 232;
int format(char* out, size_t cap, const Entry& e, bool history);

// A JSON array of short values for a member, built in place: `[{"profile":0,"rssi":-61,"channel":6},...]`. A value
// that would not fit is left out and cut() says so; the entry is then marked cut too.
class List {
public:
  List(char* out, size_t cap) : _o(out), _cap(cap) { if (cap > 2) { _o[0] = '['; _o[1] = ']'; _o[2] = 0; _n = 1; } }
  bool add(const char* item);   // one value, already JSON
  bool cut() const { return _cut; }
  const char* str() const { return _o; }
private:
  char* _o;
  size_t _cap, _n = 0;
  bool _cut = false;
  int _count = 0;
};

}  // namespace Debug
