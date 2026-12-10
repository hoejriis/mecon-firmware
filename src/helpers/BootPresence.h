#pragma once
// Which files exist, from one listing of the file system at boot, so that boot never looks up a file that is not there.
//
// ESP32 SPIFFS is flat and scans its file table on every lookup, and a lookup that finds nothing scans all of it:
// about 0.9 s per lookup on a Heltec V4's 3.4 MB partition. A steady-state Companion boot made 15 such lookups (the
// .tmp/.new leftovers that AtomicFile::recover() checks for, and data files not yet written), which put
// the_mesh.begin() at 9.8 s. Between begin() and end(), mayExist(path) answers false for a file that was not in the
// listing, and the boot-time lookups (AtomicFile::recover(), AtomicFile::exists()) skip it.
//
// Safe direction: names are compared by their last path part, so a file listed under any directory counts, and an
// unknown answer is always "may exist" (look it up as before): outside begin()..end(), on a platform other than ESP32,
// when the listing failed, or when it held more names than fit. A file written during boot is added with note().
#include <new>
#include <stdint.h>
#include <string.h>
#if defined(ESP32) && defined(ESP_PLATFORM)
#include <freertos/FreeRTOS.h>
#endif

namespace BootPresence {

#if defined(ESP32)
// Each name is kept as a 32-bit hash of its last path part. A board with a few hundred contacts holds well over a
// hundred files (contact buckets, advert blobs), and a table that fills turns the listing off for the whole boot, so
// every leftover check is looked up again. Two names with the same hash only make a lookup happen: the safe direction.
static const int MAX_NAMES = 1024;

struct State {
  uint32_t* hashes = nullptr;
  int count = 0;
  bool active = false;
};

inline State& state() {
  static State s;
  return s;
}

// The listing lasts into the first loop pass, when the advert-saving task on the other core may save a file: every
// read and change of the table is under one lock. The table is freed outside it (no heap call in a critical section).
#if defined(ESP_PLATFORM)
inline portMUX_TYPE& lock() {
  static portMUX_TYPE m = portMUX_INITIALIZER_UNLOCKED;
  return m;
}
struct Guard {
  Guard() { portENTER_CRITICAL(&lock()); }
  ~Guard() { portEXIT_CRITICAL(&lock()); }
};
#else
struct Guard { Guard() {} };   // the simulated board runs one task
#endif

inline const char* baseName(const char* path) {
  const char* slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

inline uint32_t hashOf(const char* path) {   // FNV-1a of the last path part
  uint32_t h = 2166136261u;
  for (const char* p = baseName(path); *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  return h;
}

// Records a name; false when the table is full (the listing is then not trusted).
inline bool note(const char* path) {
  const uint32_t h = hashOf(path);
  Guard g;
  State& s = state();
  if (!s.hashes) return false;
  for (int i = 0; i < s.count; i++) if (s.hashes[i] == h) return true;
  if (s.count >= MAX_NAMES) { s.active = false; return false; }
  s.hashes[s.count++] = h;
  return true;
}

inline bool mayExist(const char* path) {
  const uint32_t h = hashOf(path);
  Guard g;
  State& s = state();
  if (!s.active) return true;
  for (int i = 0; i < s.count; i++) if (s.hashes[i] == h) return true;
  return false;
}

inline void end() {
  uint32_t* gone;
  {
    Guard g;
    State& s = state();
    s.active = false;
    gone = s.hashes;
    s.hashes = nullptr;
    s.count = 0;
  }
  delete[] gone;
}

// Lists the file system once: the root, and one level below it (LittleFS and the simulated board keep the identity in
// /identity/; SPIFFS is flat and lists every file at the root).
template <typename FS_T>
inline void begin(FS_T& fs) {
  end();
  uint32_t* table = new (std::nothrow) uint32_t[MAX_NAMES];
  if (!table) return;
  { Guard g; state().hashes = table; }
  auto root = fs.open("/", "r");
  if (!root || !root.isDirectory()) { end(); return; }
  bool complete = true;
  for (auto f = root.openNextFile(); f && complete; f = root.openNextFile()) {
    if (f.isDirectory()) {
      for (auto g = f.openNextFile(); g && complete; g = f.openNextFile()) complete = note(g.name());
    } else {
      complete = note(f.name());
    }
  }
  if (!complete) { end(); return; }
  Guard g;
  state().active = true;
}

#else
// Elsewhere every file "may exist" and is looked up as before: LittleFS lookups do not scan a flat table.
template <typename FS_T>
inline void begin(FS_T&) { }
inline void end() { }
inline bool note(const char*) { return true; }
inline bool mayExist(const char*) { return true; }
#endif

}  // namespace BootPresence
