#pragma once
// A loader board's slots (UPDATES.md sections 6 and 7 on the nRF52 apply loader, LORA_UPDATES.md "The nRF52 apply
// loader"): the update service's two-slot flow joined to the loader record (UpdLoader.h). Platform-free: the nRF52
// (UpdSlot.cpp, UPD_LOADER), the simulated board ("<dir>.loader-board") and the native tests each give it the record
// page, the stage, the backup, main and the floor page.
//
// The two slots, by identity:
//   1  the image main held before the apply: what runs whenever the record is not on trial or confirmed
//   2  the staged image: what runs on trial, and once confirmed until the record is ended
// The running image is read from the record once a boot (refresh()): main holds the staged image only once the loader
// has verified it there and started it on trial.
//
// The service's calls, on a loader board:
//   activate()      arms the record over the stage the service wrote and verified; the reboot then runs the loader
//   setBoot(1)      on trial: the deadline (the loader reverts at the next reset); armed and not yet booted: the arm is
//                   ended (a cancel before the reboot), so the next boot starts main untouched
//   state()         pending while on trial, else valid
//   markValid()     the confirm: Ldr::confirm, which also releases a floor hold. The service never calls it for the
//                   start-up checks on a loader board (confirmOnly()), since the loader's trial lasts until the confirm
//   settle()        ends a record that is over (Ldr::clear, with the floor hold when it never confirmed); never a trial
//   open()          a new transfer: ends a record that is over first, then needs the record erased (Ldr::stageFree)
//   raiseFloor(v)   the floor rises only through the record (Ldr::raiseFloor): after the confirm, or for a USB install
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "UpdLoader.h"
#include "UpdFloorPage.h"
#include "helpers/deployment/DepHmac.h"

namespace Upd {

// A self-described image (Ldr::selfDescribed): its descriptor's length, and the trailer after it, are the image.
inline bool describedLength(Ldr::Region& g, uint32_t* total) {
  uint32_t len = 0;
  uint8_t t[Ldr::IMG_TRAILER_LEN];
  if (!Ldr::describedTrailer(g, &len, t)) return false;
  *total = len + Ldr::IMG_TRAILER_LEN;
  return true;
}

class LoaderBoard {
public:
  // `buf`: scratch of at least one page, for the hashes (the stage writer's page buffer on the nRF52).
  LoaderBoard(Dep::FlashPage& rec, Ldr::Region& stage, Ldr::Region& backup, Ldr::Region& main, Dep::FlashPage& floor,
              uint8_t* buf, size_t bufsize)
      : _rec(rec), _stage(stage), _backup(backup), _main(main), _floor(floor), _buf(buf), _bufsize(bufsize) {}

  // Once a boot, after the loader: which slot runs.
  void refresh() {
    const Ldr::State s = Ldr::recordState(_rec);
    _running = (s == Ldr::TRIAL || s == Ldr::CONFIRMED) ? 2 : 1;
  }

  uint32_t running() const { return _running; }
  uint32_t written() const { return _running == 1 ? 2 : 1; }
  uint32_t booting() {
    const Ldr::State s = Ldr::recordState(_rec);
    if (s == Ldr::ARMED) return 2;
    if (s == Ldr::TRIAL) {
      Ldr::Record r;
      Ldr::recordRead(_rec, &r);
      return r.mark[Ldr::M_DEADLINE] ? 1 : 2;
    }
    return _running;
  }
  bool pending() { return Ldr::recordState(_rec) == Ldr::TRIAL; }

  // A new transfer into the stage: a record that is over is ended first (never a trial), and the stage is written only
  // over an erased record.
  bool open() {
    if (!settle()) return false;
    return Ldr::stageFree(_rec);
  }

  // The stage holds a verified image of `size` bytes: armed over its SHA-256, read back from the stage itself.
  bool activate(uint32_t size) {
    if (_running != 1 || !size || size > _stage.size() || size > _main.size()) return false;
    uint8_t sha[32];
    if (!Ldr::regionSha(_stage, size, sha, _buf, _bufsize)) return false;
    return Ldr::arm(_rec, size, (uint32_t)_stage.pageSize(), sha) && Ldr::recordState(_rec) == Ldr::ARMED;
  }

  bool setBoot(uint32_t id) {
    if (id != 1 && id != 2) return false;
    const Ldr::State s = Ldr::recordState(_rec);
    if (id == 2) return s == Ldr::ARMED || (s == Ldr::TRIAL && booting() == 2);   // nothing to change: it boots already
    if (s == Ldr::TRIAL) return Ldr::signalDeadline(_rec);                          // the loader reverts at the next reset
    if (s == Ldr::ARMED) return settle();                                           // a cancel before the reboot
    return _running == 1;
  }

  bool confirm() { return Ldr::confirm(_rec, _floor); }

  bool settle() {
    if (Ldr::recordState(_rec) == Ldr::NONE) return true;
    SelfMain self(*this);
    if (!Ldr::clear(_rec, _stage, _backup, _boot, _floor, self)) return false;
    refresh();   // ended: what runs is main's image, slot 1 for the next apply
    return true;
  }

  bool raiseFloor(uint32_t v) {
    SelfMain self(*this);
    return Ldr::raiseFloor(_rec, _boot, _floor, self, v);
  }

  // SHA-256 of the running image: main's self-described image, trailer included, as the manifest names it.
  bool runningHash(uint8_t out[32]) {
    uint32_t total = 0;
    if (!describedLength(_main, &total) || total > _main.size()) return false;
    return Ldr::regionSha(_main, total, out, _buf, _bufsize);
  }

  bool imageDescribed(Ldr::Region& g, uint32_t size) {
    uint32_t total = 0;
    return describedLength(g, &total) && total == size;
  }

private:
  class SelfMain : public SelfImage {
  public:
    explicit SelfMain(LoaderBoard& b) : _b(b) {}
    bool tag(ImageTag* out) override {
      uint8_t sha[32];
      if (!_b.runningHash(sha)) return false;
      *out = imageTag(sha);
      return true;
    }

  private:
    LoaderBoard& _b;
  };

  Dep::FlashPage& _rec;
  Ldr::Region& _stage;
  Ldr::Region& _backup;
  Ldr::Region& _main;
  Dep::FlashPage& _floor;
  uint8_t* _buf;
  size_t _bufsize;
  Ldr::Boot _boot;
  uint32_t _running = 1;
};

}  // namespace Upd
