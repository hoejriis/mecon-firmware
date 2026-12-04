#pragma once
// A deflate transfer over LoRa, inflated as its frames are written (docs/contract/LORA_UPDATES.md section 6).
//
// The transfer is the image cut into pieces of 64 KB (the last may be shorter), each compressed as its own raw deflate stream
// (RFC 1951, no zlib or gzip wrapper) whose back-references reach at most 4,096 bytes. Each piece starts at the start of a frame:
// after a piece's stream, the rest of its frame is zero bytes. So a write can start again at the first frame of any piece, with
// a fresh inflater and the image's offset at 64 KB times the piece's number, which is what a resume after a pause or a reboot
// does (section 7): the piece being written when the transfer stopped is sent and written again.
//
// The inflater is tinfl (miniz), in the chip's ROM on ESP32 and the copy in UpdTinfl.cpp elsewhere, writing through a 4 KB ring.
// Frames come in order (LoraTransfer writes only frame `next`). A stream that does not inflate, a piece that inflates to more or
// fewer bytes than it should, a non-zero byte after a piece's stream, a frame after the last piece and a last frame that leaves
// the image short are all refused (INF_BAD), and the transfer fails. The digest of the inflated image is still what decides.
#include <stddef.h>
#include <stdint.h>
#include "UpdFeatures.h"

#ifdef UPD_LORA
#if defined(ESP_PLATFORM)
#include "esp_idf_version.h"
#if ESP_IDF_VERSION_MAJOR >= 5
#include "miniz.h"
#else
#include "rom/miniz.h"
#endif
#else
#include "UpdTinfl.h"
#endif

namespace Upd {

const uint32_t INFLATE_PIECE = 64u * 1024;   // image bytes in one piece
const size_t INFLATE_WINDOW = 4096;          // the farthest a back-reference reaches, and the size of the output ring
const uint32_t INFLATE_PIECES_MAX = 256;     // a 16 MB image, the most a manifest names

struct InflateSink {
  void* ctx;
  bool (*write)(void* ctx, uint32_t offset, const uint8_t* data, size_t len);   // inflated bytes at `offset` of the image
};

enum InflateResult : uint8_t {
  INF_OK,
  INF_BAD,     // the transfer is not a deflate transfer of this image
  INF_WRITE,   // the sink could not write
};

class PieceInflater {
 public:
  explicit PieceInflater(const InflateSink& sink) : sink_(sink) {}

  // Starts at the first frame of piece `piece`, which is frame `frame` of the transfer: (0, 0) for a new transfer, or the
  // point kept for a resume. False when the sizes or the point are out of range.
  bool begin(uint32_t image_size, uint32_t transfer_size, uint32_t piece, uint32_t frame);
  // The bytes of frame `index`, which must be the next frame. Once it returns other than INF_OK, it always does.
  InflateResult feed(uint32_t index, const uint8_t* data, size_t len);

  bool complete() const { return ended_ && piece_ + 1 == pieces_; }
  // Where a write may start again: the first frame of the piece being inflated and that piece's number, or, once a piece's
  // stream has ended, those of the next piece. Every image byte before the piece's start is in the slot.
  uint32_t restartFrame() const { return ended_ ? expect_ : piece_frame_; }
  uint32_t restartPiece() const { return ended_ && piece_ + 1 < pieces_ ? piece_ + 1 : piece_; }
  uint32_t written() const { return written_; }
  static uint32_t pieces(uint32_t image_size) { return (image_size + INFLATE_PIECE - 1) / INFLATE_PIECE; }

 private:
  void startPiece(uint32_t piece, uint32_t frame);
  InflateResult bad() { state_ = INF_BAD; return INF_BAD; }

  InflateSink sink_;
  tinfl_decompressor r_;
  uint8_t ring_[INFLATE_WINDOW];
  uint32_t size_ = 0, frames_ = 0, pieces_ = 0;
  uint32_t piece_ = 0, piece_frame_ = 0, piece_len_ = 0, piece_out_ = 0;
  uint32_t expect_ = 0, written_ = 0;
  size_t ofs_ = 0;
  bool ended_ = false;   // the current piece's stream has ended
  InflateResult state_ = INF_BAD;
};

}  // namespace Upd

#endif  // UPD_LORA
