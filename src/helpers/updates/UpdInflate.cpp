#include "UpdInflate.h"

#ifdef UPD_LORA
#include <string.h>
#include "helpers/iface/LoraBulk.h"

namespace Upd {

bool PieceInflater::begin(uint32_t image_size, uint32_t transfer_size, uint32_t piece, uint32_t frame) {
  state_ = INF_BAD;
  size_ = image_size;
  frames_ = Iface::bulkFramesTotal(transfer_size);
  pieces_ = pieces(image_size);
  if (image_size == 0 || pieces_ > INFLATE_PIECES_MAX || piece >= pieces_ || frame >= frames_) return false;
  // Every piece takes a frame at least, so piece k never starts before frame k, and the pieces after it need one frame each.
  if (frame < piece || frames_ - frame < pieces_ - piece) return false;
  written_ = piece * INFLATE_PIECE;
  startPiece(piece, frame);
  state_ = INF_OK;
  return true;
}

void PieceInflater::startPiece(uint32_t piece, uint32_t frame) {
  tinfl_init(&r_);
  memset(ring_, 0, sizeof(ring_));
  ofs_ = 0;
  piece_ = piece;
  piece_frame_ = frame;
  expect_ = frame;
  piece_len_ = size_ - piece * INFLATE_PIECE < INFLATE_PIECE ? size_ - piece * INFLATE_PIECE : INFLATE_PIECE;
  piece_out_ = 0;
  ended_ = false;
}

InflateResult PieceInflater::feed(uint32_t index, const uint8_t* data, size_t len) {
  if (state_ != INF_OK) return state_;
  if (index != expect_ || index >= frames_) return bad();
  if (ended_) {   // the piece before ended in an earlier frame: this frame starts the next one
    if (piece_ + 1 >= pieces_) return bad();   // nothing follows the last piece
    startPiece(piece_ + 1, index);
  }
  expect_ = index + 1;
  size_t pos = 0;
  while (pos < len) {
    if (ended_) {   // the stream ended inside this frame: the rest of the frame is zero bytes, up to the next piece
      for (; pos < len; pos++)
        if (data[pos]) return bad();
      break;
    }
    size_t in = len - pos, out = INFLATE_WINDOW - ofs_;
    const tinfl_status st = tinfl_decompress(&r_, data + pos, &in, ring_, ring_ + ofs_, &out, TINFL_FLAG_HAS_MORE_INPUT);
    pos += in;
    if (out) {
      if (out > piece_len_ - piece_out_) return bad();   // more than the piece holds
      if (!sink_.write(sink_.ctx, written_, ring_ + ofs_, out)) { state_ = INF_WRITE; return INF_WRITE; }
      ofs_ = (ofs_ + out) & (INFLATE_WINDOW - 1);
      piece_out_ += (uint32_t)out;
      written_ += (uint32_t)out;
    }
    if (st < TINFL_STATUS_DONE) return bad();
    if (st == TINFL_STATUS_DONE) {
      if (piece_out_ != piece_len_) return bad();   // a piece that ends short
      ended_ = true;
      continue;
    }
    if (st == TINFL_STATUS_NEEDS_MORE_INPUT) {
      if (pos < len) return bad();
      break;
    }
    if (!in && !out) return bad();   // HAS_MORE_OUTPUT that made no progress: never, but never loop on it
  }
  // The transfer's last frame: the last piece's stream has ended with the image's last byte.
  if (index + 1 == frames_ && !complete()) return bad();
  return INF_OK;
}

}  // namespace Upd

#endif  // UPD_LORA
