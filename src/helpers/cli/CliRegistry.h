#pragma once

// The command registry of the command-line engine (docs/CLI.md): which class a command line belongs to.
//
// The registry decides nothing about privilege; it only says what kind of command this is. CliPolicy.h turns
// (caller, posture, class) into allow or refuse. A command nobody registered is C_WRITE: it fails closed for
// every caller that is limited to reads (a flagged contact, Hardened remote admin, a broker that is not flagged
// for management) and runs for the callers that may write.
//
// Upstream commands keep their names, syntax and replies; they are classified here, not changed. Entries are
// matched in order, the first match wins, so a specific entry sits above the generic "get " read.

#include <stdint.h>
#include <string.h>
#include "CliPolicy.h"

namespace Cli {

enum Role : uint8_t {
  ROLE_COMPANION = 1,
  ROLE_REPEATER = 2     // repeater, room server and sensor share one command set
};

enum Match : uint8_t {
  M_EXACT,    // the whole line
  M_PREFIX,   // the line starts with the text
  M_WORD      // the whole line, or the text followed by a space
};

struct Entry {
  const char* text;
  uint8_t match;
  uint8_t roles;        // Role bits
  uint8_t cls;
  uint8_t flags;
  uint8_t what;         // Posture::What recorded when this command is refused (W_NONE: from the reason)
  const char* canned;   // a reply the engine gives for an allowed command (secrets that are write-only)
  const char* msg_hardened;   // reply for R_KEY_HARDENED
  const char* msg_local;      // reply for R_LOCAL_ONLY
};

// What the registry knows about one command line.
struct Resolved {
  uint8_t cls = C_WRITE;
  uint8_t flags = 0;
  uint8_t what = Posture::W_NONE;
  const char* canned = nullptr;
  const char* msg_hardened = nullptr;
  const char* msg_local = nullptr;
};

inline bool matches(const Entry& e, const char* cmd) {
  const size_t n = strlen(e.text);
  switch (e.match) {
    case M_EXACT: return strcmp(cmd, e.text) == 0;
    case M_PREFIX: return memcmp(cmd, e.text, n) == 0;
    case M_WORD: return memcmp(cmd, e.text, n) == 0 && (cmd[n] == 0 || cmd[n] == ' ');
  }
  return false;
}

inline const Entry* entries(size_t& count) {
  static const Entry E[] = {
    // text                    match      roles                          class          flags         what                  canned                        msg_hardened                                        msg_local
    {"get posture",            M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"get audit",              M_WORD,    ROLE_COMPANION | ROLE_REPEATER, C_POSTURE,     0,            Posture::W_AUDIT,     nullptr,                      nullptr,                                            nullptr},
    {"get connectivity.mode",  M_EXACT,   ROLE_COMPANION,                 C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"set connectivity.mode",  M_WORD,    ROLE_COMPANION,                 C_POSTURE,     F_NO_UNLOCK,  Posture::W_CONNMODE,  nullptr,                      nullptr,                                            nullptr},
#ifndef MECON_NO_FAVOURITE_CLI
    // Issue #652: which channels notify the screen and buzzer; changes what the device does as a channel change does, so a write
    {"set channel.favourite",  M_WORD,    ROLE_COMPANION,                 C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
#endif
    {"get prv.key",            M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_SECRET,      0,            Posture::W_KEY_EXPORT, nullptr,                     "ERR: key export is refused in hardened posture",   nullptr},
    {"set prv.key",            M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_SECRET,      F_QUIET,      Posture::W_KEY_IMPORT, nullptr,                     "ERR: key import is refused in hardened posture",   "ERR: prv.key can only be set from the local console"},
    // the guest password is a login credential: read back in clear only at the local console outside Hardened, like the key it sits beside
    {"get guest.password",     M_PREFIX,  ROLE_REPEATER,                  C_SECRET,      0,            Posture::W_NONE,      nullptr,                      "ERR: guest.password cannot be read in hardened posture", "ERR: guest.password can only be read from the local console"},
    {"get wifi.pwd",           M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      "> wifi.pwd is write-only",   nullptr,                                            nullptr},
    {"erase",                  M_EXACT,   ROLE_REPEATER,                  C_DESTRUCTIVE, 0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // Issue #143: replaces the firmware (BLE OTA), so destructive, never the unregistered write default
    {"start ota",              M_PREFIX,  ROLE_REPEATER,                  C_DESTRUCTIVE, 0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // powering off needs someone on site to recover the device: no remote caller, broker or not
    {"poweroff",               M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_DESTRUCTIVE, 0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // a clock that ran ahead, set back: only someone at the cable, since peers then ignore the device's adverts for as long
    {"clock back",             M_WORD,    ROLE_COMPANION,                 C_DESTRUCTIVE, F_CABLE_ONLY, Posture::W_CLOCK_BACK, nullptr,                     nullptr,        nullptr},
#ifdef MECON_BATTERY_TEST_OFFSET
    // a bench build's battery test offset: the role's handler takes it from the USB cable only
    {"battery test offset",    M_WORD,    ROLE_COMPANION | ROLE_REPEATER, C_DESTRUCTIVE, F_CABLE_ONLY, Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // and on the nRF52 boards, whether its protective sleep really enters SYSTEMOFF: the USB cable only, as above
    {"battery test systemoff", M_WORD,    ROLE_COMPANION | ROLE_REPEATER, C_DESTRUCTIVE, F_CABLE_ONLY, Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // and the guard armed in RAM only (never saved), for a bench run on an enrolled board: the USB cable only, as above
    {"battery test arm",       M_WORD,    ROLE_COMPANION | ROLE_REPEATER, C_DESTRUCTIVE, F_CABLE_ONLY, Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
#endif
    {"shutdown",               M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_DESTRUCTIVE, 0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // MeshCore 1.19.0 commands, classified here so none rides the generic "get " read or the unregistered write by accident.
    // The read-only login password: a login credential, read back as the guest password is (the local console, outside Hardened)
    {"get ro.password",        M_EXACT,   ROLE_REPEATER,                  C_SECRET,      0,            Posture::W_NONE,      nullptr,                      "ERR: ro.password cannot be read in hardened posture", "ERR: ro.password can only be read from the local console"},
    {"set ro.password",        M_WORD,    ROLE_REPEATER,                  C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // whether the advert carries a position (upstream's counterpart of `gps advert`); the Companion has advert.location
    {"get advert.loc",         M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"set advert.loc",         M_WORD,    ROLE_REPEATER,                  C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // the Companion's battery ADC calibration, its custom BLE name (from the next BLE start), its buzzer and its screen
    {"set adc.multiplier",     M_WORD,    ROLE_COMPANION,                 C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"set ble.name",           M_WORD,    ROLE_COMPANION,                 C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"set buzzer",             M_WORD,    ROLE_COMPANION,                 C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"set ui.",                M_PREFIX,  ROLE_COMPANION,                 C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // GPS (CommonGpsPrefs, every role with a receiver). The fix and the guard's reference point are a position: private
    {"gps fix",                M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_PRIVATE,     0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps ref",                M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_PRIVATE,     0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // accepting the GPS time can set the clock back, which makes peers ignore the device's adverts: as `clock back`
    {"gps guard accept",       M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_DESTRUCTIVE, F_CABLE_ONLY, Posture::W_CLOCK_BACK, nullptr,                     nullptr,                                            nullptr},
    {"gps period",             M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps firstfix",           M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps fix_stats",          M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps guard",              M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps fence",              M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // `gps diag` stays a write, as before 1.19.0: the gps.get contract leaves its field null for a caller limited to reads
    {"gps diag",               M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_WRITE,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps once",               M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps on",                 M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps off",                M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps period ",            M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps firstfix ",          M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps sync",               M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps guard on",           M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps guard off",          M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps fence ",             M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_WRITE,       0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    // reads
    {"get ",                   M_PREFIX,  ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"ver",                    M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"board",                  M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"clock",                  M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"neighbors",              M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"stats-packets",          M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"stats-radio",            M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"stats-core",             M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"power",                  M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"powersaving",            M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"region",                 M_EXACT,   ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"region get ",            M_PREFIX,  ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"sensor get ",            M_PREFIX,  ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"sensor list",            M_PREFIX,  ROLE_REPEATER,                  C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"gps",                    M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_READ,        0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
    {"reboot",                 M_EXACT,   ROLE_COMPANION | ROLE_REPEATER, C_REBOOT,      0,            Posture::W_NONE,      nullptr,                      nullptr,                                            nullptr},
  };
  count = sizeof(E) / sizeof(E[0]);
  return E;
}

// "set posture ...": raising to hardened is a local-trusted act, everything else (lowering, and any argument that
// is not "hardened") is for a cable. The match is the one the posture handler uses: the words, then spaces.
inline bool isSetPosture(const char* cmd, const char*& arg) {
  if (memcmp(cmd, "set posture", 11) != 0 || (cmd[11] != 0 && cmd[11] != ' ')) return false;
  arg = cmd + 11;
  while (*arg == ' ') arg++;
  return true;
}

// "set mqtt.profile <n> manage ...": the flag that lets a broker manage the device. Only a local caller sets it.
inline bool isMgmtFlag(const char* cmd) {
  static const char P[] = "set mqtt.profile ";
  if (memcmp(cmd, P, sizeof(P) - 1) != 0) return false;
  const char* q = cmd + sizeof(P) - 1;
  if (*q < '0' || *q > '9') return false;
  q++;
  while (*q == ' ') q++;
  return memcmp(q, "manage", 6) == 0 && (q[6] == 0 || q[6] == ' ');
}

inline Resolved resolve(const char* cmd, uint8_t role) {
  Resolved r;
  const char* arg;
  if (isSetPosture(cmd, arg)) {
    r.cls = C_POSTURE;
    r.what = Posture::W_POSTURE;
    r.flags = strcmp(arg, "hardened") != 0 ? F_CABLE_ONLY : F_RAISES;
    return r;
  }
  if (isMgmtFlag(cmd)) {
    r.cls = C_POSTURE;
    r.what = Posture::W_MGMT_FLAG;
    r.flags = F_NO_UNLOCK;
    return r;
  }
  size_t n;
  const Entry* e = entries(n);
  for (size_t i = 0; i < n; i++) {
    if ((e[i].roles & role) && matches(e[i], cmd)) {
      r.cls = e[i].cls;
      r.flags = e[i].flags;
      r.what = e[i].what;
      r.canned = e[i].canned;
      r.msg_hardened = e[i].msg_hardened;
      r.msg_local = e[i].msg_local;
      return r;
    }
  }
  return r;   // C_WRITE
}

inline uint8_t classify(const char* cmd, uint8_t role) { return resolve(cmd, role).cls; }

// Companion frames that are not command lines but carry the same classes: the app's commands that run the CLI,
// move the private key, set the BLE PIN or factory-reset the device, and every other frame that manages the device
// (FR_APP_WRITE: settings, raw transmission, signing with the node key, remote administration; FR_APP_REBOOT).
// Messaging and reads are FR_NONE: not gated. Which native frame is which is the Companion's (MyMesh::frameGate).
enum Frame : uint8_t { FR_NONE = 0, FR_CLI, FR_KEY_EXPORT, FR_KEY_IMPORT, FR_SET_PIN, FR_FACTORY_RESET, FR_APP_WRITE, FR_APP_REBOOT };

inline Resolved resolveFrame(uint8_t f) {
  Resolved r;
  switch (f) {
    case FR_CLI: r.cls = C_READ; r.what = Posture::W_CLI; break;   // may reach the CLI at all; the line is then classified
    case FR_KEY_EXPORT: r.cls = C_SECRET; r.what = Posture::W_KEY_EXPORT; break;
    case FR_KEY_IMPORT: r.cls = C_SECRET; r.what = Posture::W_KEY_IMPORT; break;
    case FR_SET_PIN: r.cls = C_WRITE; r.what = Posture::W_SET_PIN; break;
    case FR_FACTORY_RESET: r.cls = C_DESTRUCTIVE; r.what = Posture::W_FACTORY_RESET; break;
    case FR_APP_WRITE: r.cls = C_WRITE; r.what = Posture::W_APP_FRAME; break;
    case FR_APP_REBOOT: r.cls = C_REBOOT; r.what = Posture::W_APP_FRAME; break;
    default: r.cls = C_DESTRUCTIVE; break;   // unknown frame ids are not gated here; refuse if asked
  }
  return r;
}

}  // namespace Cli
