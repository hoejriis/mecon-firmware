#pragma once
// The security floor kept in one flash page outside every file system (docs/contract/UPDATES.md section 4), for the
// nRF52, which has no key-value store: the page the bootloader keeps across a serial DFU, below the provisioned marker's.
// Header-only and platform-free, so the native tests drive it through a simulated page.
//
// The page is a log of 16-byte slots, written from the start. Three kinds of slot:
//   - a floor:   {magic "FLR1", floor, ~floor, crc32 of the first 12 bytes}. The last floor slot is the floor;
//   - a hold:    {magic "HLD1", tag (8 bytes), crc32}: the floor may not rise while the image the tag names runs;
//   - a release: {magic "REL1", tag (8 bytes), crc32}: the hold before it is over.
// The last hold or release decides whether a hold is on. Reading fails closed:
//   - an erased page (every byte 0xFF) is a floor of 0 and no hold: nothing stored yet;
//   - valid slots followed only by erased ones give the last floor slot's floor and the last hold or release;
//   - anything else (a torn write, another firmware's data over the page) cannot be read, and no install passes. A torn
//     hold or release is such a slot: the page reads as held, never as released (floorPageHeldFor()).
// A raise appends a slot only when it raises; when the page is full (fewer than FLOOR_RESERVE erased slots would be left)
// it is erased and the slot goes to the start. A power cut during that erase leaves the page erased, a floor of 0, until
// the next boot raises it to the running image's compiled version again: the same exposure the ESP32 has between a
// factory reset's NVS erase and its re-raise.
//
// The hold (the nRF52 apply loader, LORA_UPDATES.md section 12). An apply that ends without a confirm leaves an image
// running that was never confirmed on the loader path, and the erased record it leaves reads like a USB install. The
// running image therefore writes a hold naming itself before it touches the record (Ldr::clear()), and the floor does not
// rise while that image runs, across any number of resets. Two things end it:
//   - a confirm on the loader path (Ldr::confirm() writes the release);
//   - a USB install: a running image that the hold does not name came by USB (any image the loader applies is either
//     confirmed, which releases, or ends unconfirmed, which holds again in its own name). Its first raise writes the
//     release.
// "This image" is a tag: the first 8 bytes of the SHA-256 of the running image as it lies in flash, which the running
// image computes itself (SelfImage) and asks for only when a hold is on or is to be written. The same function computes
// the tag at the hold and at every later check, so it never has to equal a manifest's or a record's digest.
// A hold is never written by erasing the page: an erase loses the floor for a moment, and with a hold to follow, the
// floor would stay lost while the hold lasts. Raises and releases leave FLOOR_RESERVE erased slots (they compact
// otherwise), so a hold always has room, and so has a second hold for another image after it. A further hold over a full
// page is refused, and the apply's record stays (holding the floor) until a USB install.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "helpers/deployment/DepMarkerPage.h"

namespace Upd {

const uint32_t FLOOR_MAGIC = 0x31524C46u;     // "FLR1"
const uint32_t HOLD_MAGIC = 0x31444C48u;      // "HLD1"
const uint32_t RELEASE_MAGIC = 0x314C4552u;   // "REL1"
const size_t FLOOR_SLOT = 16;
const size_t FLOOR_RESERVE = 2;   // erased slots a raise or a release leaves for holds; it compacts otherwise

// The running image's tag: the first 8 bytes of its SHA-256.
struct ImageTag {
  uint32_t w[2];
};
inline ImageTag imageTag(const uint8_t sha256[32]) {
  ImageTag t;
  memcpy(t.w, sha256, sizeof(t.w));
  return t;
}
inline bool tagEqual(const ImageTag& a, const ImageTag& b) { return a.w[0] == b.w[0] && a.w[1] == b.w[1]; }

// How the running image names itself. tag(): false when it cannot hash itself, which the callers take as held.
class SelfImage {
public:
  virtual ~SelfImage() {}
  virtual bool tag(ImageTag* out) = 0;
};

enum FloorSlotKind { SLOT_INVALID, SLOT_FLOOR, SLOT_HOLD, SLOT_RELEASE };

inline FloorSlotKind floorSlotKind(const uint8_t s[FLOOR_SLOT], uint32_t w[4]) {
  memcpy(w, s, 4 * sizeof(uint32_t));
  const bool crc_ok = w[3] == Dep::markerCrc32(s, 12);
  if (w[0] == FLOOR_MAGIC) return (w[2] == ~w[1] && crc_ok) ? SLOT_FLOOR : SLOT_INVALID;
  if (w[0] == HOLD_MAGIC && crc_ok) return SLOT_HOLD;
  if (w[0] == RELEASE_MAGIC && crc_ok) return SLOT_RELEASE;
  return SLOT_INVALID;   // a torn slot of any kind, or not ours
}

inline bool floorSlotValid(const uint8_t s[FLOOR_SLOT], uint32_t* floor) {
  uint32_t w[4];
  if (floorSlotKind(s, w) != SLOT_FLOOR) return false;
  *floor = w[1];
  return true;
}

struct FloorScan {
  bool readable;   // false: content this cannot read (fail closed)
  uint32_t floor;  // the last floor slot's, 0 when there is none
  size_t next;     // the first erased slot after the valid ones; size() when full
  bool held;       // the last hold or release is a hold
  ImageTag tag;    // the image it names
};

inline FloorScan floorPageScan(Dep::FlashPage& p) {
  FloorScan r = {true, 0, 0, false, {{0, 0}}};
  uint8_t s[FLOOR_SLOT];
  size_t off = 0;
  for (; off + FLOOR_SLOT <= p.size(); off += FLOOR_SLOT) {   // the valid slots
    if (!p.read((uint32_t)off, s, sizeof(s))) { r.readable = false; return r; }
    uint32_t w[4];
    const FloorSlotKind k = floorSlotKind(s, w);
    if (k == SLOT_INVALID) break;
    if (k == SLOT_FLOOR) r.floor = w[1];
    else {
      r.held = k == SLOT_HOLD;
      r.tag.w[0] = w[1];
      r.tag.w[1] = w[2];
    }
  }
  r.next = off;
  for (; off + FLOOR_SLOT <= p.size(); off += FLOOR_SLOT) {   // then only erased ones
    if (!p.read((uint32_t)off, s, sizeof(s)) || !Dep::markerSlotErased(s)) { r.readable = false; return r; }
  }
  return r;
}

// false: the page cannot be read. An erased page is a floor of 0.
inline bool floorPageRead(Dep::FlashPage& p, uint32_t* out) {
  const FloorScan s = floorPageScan(p);
  *out = s.readable ? s.floor : 0;
  return s.readable;
}

inline bool floorPageAppend(Dep::FlashPage& p, size_t at, uint32_t magic, uint32_t a, uint32_t b) {
  uint32_t w[4] = {magic, a, b, 0};
  w[3] = Dep::markerCrc32(reinterpret_cast<const uint8_t*>(w), 12);
  return p.write((uint32_t)at, w, sizeof(w));
}

// Erases the page and writes the floor back to its start (nothing when it is 0). A power cut in between leaves a floor
// of 0 and no hold: only a raise or a release compacts, never a hold.
inline bool floorPageCompact(Dep::FlashPage& p, uint32_t floor) {
  if (!p.erase()) return false;
  return floor == 0 || floorPageAppend(p, 0, FLOOR_MAGIC, floor, ~floor);
}

// Is the floor held for the running image? false when that cannot be told: the page cannot be read (a torn hold or
// release included) or a hold is on and the image cannot name itself; *held is then true. The image is asked for its
// tag only when a hold is on.
inline bool floorPageHeldFor(Dep::FlashPage& p, SelfImage& self, bool* held) {
  const FloorScan s = floorPageScan(p);
  if (!s.readable) { *held = true; return false; }
  if (!s.held) { *held = false; return true; }
  ImageTag t;
  if (!self.tag(&t)) { *held = true; return false; }
  *held = tagEqual(t, s.tag);
  return true;
}

// Room for n more slots after s.next.
inline bool floorPageRoom(Dep::FlashPage& p, const FloorScan& s, size_t n) { return s.next + n * FLOOR_SLOT <= p.size(); }

// Writes a hold naming the running image; true once the page reads back held for it (already so: nothing written).
// Called while a record still holds the floor (Ldr::clear(), before it writes the record), so a power cut during the
// write leaves the record to hold the floor and the hold is written again at the next clear. Never erases the page: a
// page with no slot left is refused.
inline bool floorPageHold(Dep::FlashPage& p, SelfImage& self) {
  const FloorScan s = floorPageScan(p);
  if (!s.readable) return false;
  ImageTag t;
  if (!self.tag(&t)) return false;
  if (s.held && tagEqual(s.tag, t)) return true;
  if (!floorPageRoom(p, s, 1)) return false;
  if (!floorPageAppend(p, s.next, HOLD_MAGIC, t.w[0], t.w[1])) return false;
  bool held = false;
  return floorPageHeldFor(p, self, &held) && held;
}

// Ends a hold; true once the page reads back with none (none on: nothing written). Where the release would leave fewer
// than FLOOR_RESERVE erased slots the page is compacted instead, which ends the hold too; a power cut in that erase
// leaves a floor of 0 until the raise that follows a release.
inline bool floorPageRelease(Dep::FlashPage& p) {
  FloorScan s = floorPageScan(p);
  if (!s.readable) return false;
  if (!s.held) return true;
  if (!floorPageRoom(p, s, 1 + FLOOR_RESERVE)) {
    if (!floorPageCompact(p, s.floor)) return false;
  } else if (!floorPageAppend(p, s.next, RELEASE_MAGIC, s.tag.w[0], s.tag.w[1])) {
    return false;
  }
  s = floorPageScan(p);
  return s.readable && !s.held;
}

// Stores max(stored, v); true once the page reads back at least v. A page that cannot be read is left as it is, and so
// is a page with a hold on: without the running image's tag, whose hold it is cannot be told (floorPageRaiseAs()). This
// is what the builds without the loader call; they never write a hold.
inline bool floorPageRaise(Dep::FlashPage& p, uint32_t v) {
  FloorScan s = floorPageScan(p);
  if (!s.readable) return false;
  if (s.floor >= v) return true;
  if (s.held) return false;
  if (!floorPageRoom(p, s, 1 + FLOOR_RESERVE)) {
    if (!p.erase()) return false;
    s.next = 0;
  }
  if (!floorPageAppend(p, s.next, FLOOR_MAGIC, v, ~v)) return false;
  uint32_t now;
  return floorPageRead(p, &now) && now >= v;
}

// The raise for the running image: while a hold is on, the floor rises only for an image the hold does not name (a USB
// install), whose raise writes the release first. Held for this image, or unable to tell: true only when no raise is
// needed.
inline bool floorPageRaiseAs(Dep::FlashPage& p, uint32_t v, SelfImage& self) {
  const FloorScan s = floorPageScan(p);
  if (!s.readable) return false;
  if (s.held) {
    ImageTag t;
    if (!self.tag(&t)) return s.floor >= v;                          // cannot tell whose: no raise
    if (tagEqual(t, s.tag)) return s.floor >= v;                     // held for this image: no raise
    if (!floorPageRelease(p)) return false;                          // another image runs: it came by USB
  }
  return floorPageRaise(p, v);
}

// Recovery of a page that cannot be read (a torn slot of any kind, or bytes not ours), for the signed
// update.floor.recover (UPDATES.md section 4). A page that reads cleanly is never touched, held or not, so a signature
// cannot drop a hold from a healthy page. Every slot is looked at, not only the clean prefix: the floor written is the
// highest of the running image's compiled version and every floor slot that still verifies anywhere on the page. Holds
// are dropped. The page is erased and that one floor slot written and read back. A power cut between the erase and the
// write leaves an erased page, a floor of 0 (readable), which the next boot raises to the compiled version: that ends at
// the compiled version, not at the highest slot found.
enum FloorRecoverOutcome { FLOOR_RECOVERED, FLOOR_PAGE_READABLE, FLOOR_RECOVER_IO };

struct FloorRecovery {
  uint32_t floor;         // the floor written
  bool from_slot;         // a verifying slot set it, above the compiled version; else the compiled version did
  bool slot_found;        // a floor slot still verified somewhere on the page
  uint32_t slot_max;      // the highest of those (0 when none)
  bool holds_dropped;     // the last verifying hold or release was a hold, or a torn slot carried the hold magic
  uint32_t torn_slots;    // slots that neither verify nor are erased
};

inline FloorRecoverOutcome floorPageRecover(Dep::FlashPage& p, uint32_t compiled, FloorRecovery* r) {
  *r = FloorRecovery{0, false, false, 0, false, 0};
  if (floorPageScan(p).readable) return FLOOR_PAGE_READABLE;
  bool last_is_hold = false, torn_hold = false;
  uint8_t s[FLOOR_SLOT];
  for (size_t off = 0; off + FLOOR_SLOT <= p.size(); off += FLOOR_SLOT) {
    if (!p.read((uint32_t)off, s, sizeof(s))) { r->torn_slots++; continue; }
    uint32_t w[4];
    const FloorSlotKind k = floorSlotKind(s, w);
    if (k == SLOT_FLOOR) {
      if (!r->slot_found || w[1] > r->slot_max) r->slot_max = w[1];
      r->slot_found = true;
    } else if (k == SLOT_HOLD || k == SLOT_RELEASE) {
      last_is_hold = k == SLOT_HOLD;
    } else if (!Dep::markerSlotErased(s)) {
      r->torn_slots++;
      if (w[0] == HOLD_MAGIC) torn_hold = true;
    }
  }
  r->holds_dropped = last_is_hold || torn_hold;
  r->from_slot = r->slot_found && r->slot_max > compiled;
  r->floor = r->from_slot ? r->slot_max : compiled;
  if (!floorPageCompact(p, r->floor)) return FLOOR_RECOVER_IO;
  const FloorScan after = floorPageScan(p);
  return (after.readable && !after.held && after.floor >= r->floor) ? FLOOR_RECOVERED : FLOOR_RECOVER_IO;
}

}  // namespace Upd
