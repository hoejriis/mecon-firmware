#pragma once
// The stage writer of the nRF52 apply path (docs/contract/LORA_UPDATES.md sections 8 and 12): the running image writes an
// update's image, in order, into the stage, an area of external flash the loader later copies from. Logic only, over the
// loader's Region (UpdLoader.h), so the native tests drive it with a fake flash that cuts power at any erase or program.
//
// The rules, the ones the loader's copies keep:
//   - Whole pages only. Bytes collect in a RAM buffer of one page; a page is erased and then programmed whole, in one call,
//     once the buffer fills (or at finish(), for the image's ragged last page, padded with 0xFF, the erased value). Nothing
//     is ever programmed twice between two erases, and nothing is programmed in part.
//   - Erased when reached. A page is erased just before it is programmed, never up front, so an abandoned or cut write
//     leaves the rest of the stage as it was, and a write holds the loop for one page at a time.
//   - What a cut keeps. The pages programmed before the cut are whole; the page being collected was in RAM and is lost.
//     resume() takes up a write at any offset at or below what was programmed: the page holding it is read back into RAM
//     up to `offset` and programmed again, whole, once it fills. A deflate LoRa transfer resumes at the start of a 64 KB
//     piece (UpdInflate.h), a whole number of pages; a raw one at a frame, which a stage board keeps at or below
//     programmed() (UpdService.cpp, loraKeep).
//   - Whether the bytes are right is decided elsewhere: the service hashes the stage against the manifest's digest
//     (read()), and the loader hashes it again against its record before it copies anything.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "UpdLoader.h"

namespace Upd {

class StageWriter {
public:
  // `buf` is one page of RAM (region.pageSize() bytes), owned by the caller. `base_page` and `pages` are the stage's place
  // in the region: an image may fill at most `pages` pages.
  StageWriter(Ldr::Region& region, uint32_t base_page, uint32_t pages, uint8_t* buf)
      : _r(region), _base(base_page), _pages(pages), _buf(buf) {}

  uint32_t capacity() const { return _pages * (uint32_t)_r.pageSize(); }

  // Starts a write of an image of `size` bytes, abandoning any other. Nothing is erased yet.
  bool open(uint32_t size) {
    _open = false;
    if (size == 0 || size > capacity() || _r.pageSize() == 0) return false;
    _size = size;
    _done = 0;
    _fill = 0;
    _open = true;
    _hi = 0;
    return true;
  }

  // Takes up a cut write of an image of `size` bytes at `offset`, keeping the image's bytes before it. The pages wholly
  // before `offset` are kept as they are. When `offset` is inside a page, that page must be one this write programmed whole
  // before the cut (the caller keeps a resume point at or below programmed()): its bytes before `offset` are read back into
  // the page buffer, and the page is erased and programmed again, whole, once the buffer fills. A page that starts at
  // `offset` may hold anything; it is erased before it is programmed.
  bool resume(uint32_t size, uint32_t offset) {
    _open = false;
    const uint32_t ps = (uint32_t)_r.pageSize();
    if (size == 0 || size > capacity() || ps == 0 || offset >= size) return false;
    const uint32_t start = offset - offset % ps;
    if (offset != start && !_r.read(_base * ps + start, _buf, offset - start)) return false;
    _size = size;
    _done = start;
    _fill = offset - start;
    _open = true;
    _hi = start / ps + (offset != start ? 1 : 0);   // the page holding `offset` was programmed: abandon() erases it too
    return true;
  }

  // Appends `n` bytes at `offset`, which must be the bytes written so far. A full page is erased and programmed at once.
  bool write(uint32_t offset, const uint8_t* p, size_t n) {
    if (!_open || offset != _done + _fill || n > _size - offset) return false;
    const size_t ps = _r.pageSize();
    while (n) {
      size_t k = ps - _fill;
      if (k > n) k = n;
      memcpy(_buf + _fill, p, k);
      _fill += k;
      p += k;
      n -= k;
      if (_fill == ps && !flushPage()) return false;
    }
    return true;
  }

  // Reads back `n` bytes at `offset` of what was written: the programmed pages from flash, the page collecting from RAM.
  bool read(uint32_t offset, uint8_t* p, size_t n) {
    if (!_open || offset > _done + _fill || n > _done + _fill - offset) return false;
    if (offset < _done) {
      size_t k = _done - offset;
      if (k > n) k = n;
      if (!_r.read(_base * (uint32_t)_r.pageSize() + offset, p, k)) return false;
      offset += k;
      p += k;
      n -= k;
    }
    if (n) memcpy(p, _buf + (offset - _done), n);
    return true;
  }

  // The write is complete: the ragged last page is padded with 0xFF and programmed. False if bytes are missing or the
  // flash refused; the stage then holds no complete image.
  bool finish() {
    if (!_open || _done + _fill != _size) return false;
    if (_fill) {
      memset(_buf + _fill, 0xFF, _r.pageSize() - _fill);
      if (!flushPage()) return false;
    }
    _open = false;
    return true;
  }

  // Abandons the write: erases the stage's first page now, so it holds no image the loader's record could name, and leaves
  // the rest to eraseStep(), one page a call (erasing it all at once would hold the loop).
  void abandon() {
    _open = false;
    _fill = 0;
    _erase_next = 0;
    _erase_to = _hi > 0 ? _hi : 1;
    eraseStep();
  }
  // Erases the next page an abandoned write programmed; false once none is left.
  bool eraseStep() {
    if (_erase_next >= _erase_to) return false;
    _r.erasePage(_base + _erase_next);
    _erase_next++;
    return _erase_next < _erase_to;
  }

  uint32_t written() const { return _done + _fill; }   // bytes accepted so far
  uint32_t programmed() const { return _done; }        // bytes in whole programmed pages

private:
  bool flushPage() {
    const uint32_t ps = (uint32_t)_r.pageSize();
    const uint32_t page = _done / ps;
    if (page >= _pages || !_r.erasePage(_base + page) || !_r.programPage(_base + page, _buf)) {
      _open = false;
      return false;
    }
    _done += ps;
    if (_done > _size) _done = _size;   // the padded last page
    _fill = 0;
    if (page + 1 > _hi) _hi = page + 1;
    return true;
  }

  Ldr::Region& _r;
  uint32_t _base, _pages;
  uint8_t* _buf;
  uint32_t _size = 0, _done = 0;
  size_t _fill = 0;
  bool _open = false;
  uint32_t _hi = 0;                       // pages programmed by this write, for abandon()
  uint32_t _erase_next = 0, _erase_to = 0;
};

}  // namespace Upd
