// A deflate transfer over LoRa inflated as its frames are written (src/helpers/updates/UpdInflate.h, docs/contract/
// LORA_UPDATES.md sections 6 and 7), against the deflate transfer in test/fixtures/lora_updates_v1.json, which
// tools/lora_ota_manager.py writes and tools/mecon_lora_bulk.py inflates the same way: the image inflates byte for byte,
// a resume starts again at a piece's first frame and writes the same bytes again, and a stream that is not a deflate
// transfer of the image is refused (a corrupt or truncated stream, a piece too long or too short, padding that is not zero,
// a frame after the last piece, a frame out of order). The manifest that names it is parsed and verified here too.
#include <gtest/gtest.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "helpers/deployment/DepHmac.h"
#include "helpers/deployment/DepVerify.h"
#include "helpers/iface/LoraBulk.h"
#include "helpers/updates/UpdB64.h"
#include "helpers/updates/UpdInflate.h"
#include "helpers/updates/UpdManifest.h"

using namespace Upd;

namespace {

std::string fixture() {
  FILE* f = fopen("test/fixtures/lora_updates_v1.json", "rb");
  if (!f) return "";
  std::string s;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
  fclose(f);
  return s;
}

std::vector<uint8_t> hex(const std::string& s) {
  std::vector<uint8_t> out;
  auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back((uint8_t)(nib(s[i]) << 4 | nib(s[i + 1])));
  return out;
}

std::string str(const std::string& j, const char* key, size_t from) {
  const std::string k = std::string("\"") + key + "\": \"";
  size_t a = j.find(k, from);
  if (a == std::string::npos) return "";
  a += k.size();
  std::string out;
  for (; a < j.size() && j[a] != '"'; a++) {
    if (j[a] == '\\' && a + 1 < j.size()) a++;
    out += j[a];
  }
  return out;
}

long num(const std::string& j, const char* key, size_t from) {
  const std::string k = std::string("\"") + key + "\": ";
  const size_t a = j.find(k, from);
  return a == std::string::npos ? -1 : atol(j.c_str() + a + k.size());
}

std::vector<long> nums(const std::string& j, const char* key, size_t from) {
  std::vector<long> out;
  size_t a = j.find(std::string("\"") + key + "\": [", from);
  if (a == std::string::npos) return out;
  a = j.find('[', a) + 1;
  const size_t e = j.find(']', a);
  while (a < e) {
    while (a < e && (j[a] < '0' || j[a] > '9')) a++;
    if (a >= e) break;
    out.push_back(atol(j.c_str() + a));
    while (a < e && j[a] >= '0' && j[a] <= '9') a++;
  }
  return out;
}

// The slot: every write in order, at the offset it names.
struct Slot {
  std::vector<uint8_t> bytes;
  std::vector<uint32_t> offsets;
  bool fail = false;
  static bool write(void* ctx, uint32_t offset, const uint8_t* p, size_t n) {
    Slot* s = static_cast<Slot*>(ctx);
    if (s->fail) return false;
    if (offset != s->bytes.size()) return false;   // sequential, as the ESP32's slot and the simulated one are
    s->offsets.push_back(offset);
    s->bytes.insert(s->bytes.end(), p, p + n);
    return true;
  }
};

class Deflate : public ::testing::Test {
 protected:
  void SetUp() override {
    j = fixture();
    ASSERT_FALSE(j.empty()) << "test/fixtures/lora_updates_v1.json";
    at = j.find("\"deflate\": {");
    ASSERT_NE(std::string::npos, at);
    size = (uint32_t)num(j, "size", j.find("\"image\": {", at));
    transfer = hex(str(j, "transfer_hex", at));
    ASSERT_EQ((long)transfer.size(), num(j, "transfer_size", at));
    total = Iface::bulkFramesTotal((uint32_t)transfer.size());
    ASSERT_EQ((long)total, num(j, "frames_total", at));
    starts = nums(j, "piece_first_frames", at);
    ASSERT_EQ(3u, starts.size());
    ASSERT_EQ((long)INFLATE_PIECE, num(j, "piece_bytes", at));
    ASSERT_EQ((long)INFLATE_WINDOW, num(j, "window_bytes", at));
    image.resize(size);
    for (uint32_t i = 0; i < size; i++) {
      const uint32_t x = i % 1531;
      image[i] = (uint8_t)(31 * x * x + 7 * x);
    }
  }

  // Frames [from, to) of `t` into `inf`; the first result that is not INF_OK, and the frame it came at.
  InflateResult run(PieceInflater& inf, const std::vector<uint8_t>& t, uint32_t from, uint32_t to, uint32_t* stop = nullptr) {
    for (uint32_t i = from; i < to; i++) {
      const size_t n = Iface::bulkFrameDataLen((uint32_t)t.size(), i);
      const InflateResult r = inf.feed(i, t.data() + i * Iface::BULK_DATA, n);
      if (r != INF_OK) {
        if (stop) *stop = i;
        return r;
      }
    }
    return INF_OK;
  }

  // The whole of `t` from frame 0 as an image of `image_size` bytes.
  InflateResult whole(const std::vector<uint8_t>& t, uint32_t image_size, Slot* slot, uint32_t* stop = nullptr) {
    PieceInflater inf(InflateSink{slot, Slot::write});
    if (!inf.begin(image_size, (uint32_t)t.size(), 0, 0)) return INF_BAD;
    return run(inf, t, 0, Iface::bulkFramesTotal((uint32_t)t.size()), stop);
  }

  std::string j;
  size_t at = 0;
  uint32_t size = 0, total = 0;
  std::vector<uint8_t> transfer, image;
  std::vector<long> starts;
};

}  // namespace

TEST_F(Deflate, TheTransferInflatesToTheImageAndEachPieceStartsAFrame) {
  Slot slot;
  PieceInflater inf(InflateSink{&slot, Slot::write});
  ASSERT_TRUE(inf.begin(size, (uint32_t)transfer.size(), 0, 0));
  std::vector<long> restarts = {0};
  for (uint32_t i = 0; i < total; i++) {
    ASSERT_EQ(INF_OK, inf.feed(i, transfer.data() + i * Iface::BULK_DATA, Iface::bulkFrameDataLen((uint32_t)transfer.size(), i))) << i;
    if ((long)inf.restartFrame() != restarts.back()) restarts.push_back(inf.restartFrame());
    // Every byte before the restart point is in the slot: a resume from it loses nothing.
    EXPECT_GE(slot.bytes.size(), (size_t)inf.restartPiece() * INFLATE_PIECE) << i;
  }
  EXPECT_TRUE(inf.complete());
  EXPECT_EQ(size, inf.written());
  EXPECT_TRUE(slot.bytes == image) << "the image as it runs, byte for byte";
  // The restart point moves to each piece's first frame as the piece before it ends, and to the end with the last.
  EXPECT_EQ((std::vector<long>{starts[0], starts[1], starts[2], (long)total}), restarts);
  // Every write followed the one before it: the slot is written in order, as the ESP32's sequential write needs.
  for (size_t k = 1; k < slot.offsets.size(); k++) EXPECT_GT(slot.offsets[k], slot.offsets[k - 1]);
}

TEST_F(Deflate, AResumeStartsAgainAtTheKeptPieceAndWritesTheSameBytes) {
  // Cut in the middle of the second piece, as a pause or a reboot cuts it: the point kept is that piece's first frame.
  Slot first;
  PieceInflater a(InflateSink{&first, Slot::write});
  ASSERT_TRUE(a.begin(size, (uint32_t)transfer.size(), 0, 0));
  ASSERT_EQ(INF_OK, run(a, transfer, 0, (uint32_t)starts[1] + 3));
  EXPECT_EQ((uint32_t)starts[1], a.restartFrame());
  EXPECT_EQ(1u, a.restartPiece());
  ASSERT_GT(first.bytes.size(), (size_t)INFLATE_PIECE) << "the cut came after some of the second piece was written";

  // The slot keeps what lies before the piece (the simulated slot cuts the rest off, an ESP32 erases its sectors again).
  Slot second;
  second.bytes.assign(first.bytes.begin(), first.bytes.begin() + INFLATE_PIECE);
  PieceInflater b(InflateSink{&second, Slot::write});
  ASSERT_TRUE(b.begin(size, (uint32_t)transfer.size(), a.restartPiece(), a.restartFrame()));
  ASSERT_EQ(INF_OK, run(b, transfer, a.restartFrame(), total));
  EXPECT_TRUE(b.complete());
  EXPECT_TRUE(second.bytes == image);
  EXPECT_TRUE(std::equal(first.bytes.begin(), first.bytes.end(), second.bytes.begin())) << "the bytes written again are the same";
  EXPECT_EQ((uint32_t)INFLATE_PIECE, second.offsets.front()) << "the resumed write starts at the piece's first image byte";
}

TEST_F(Deflate, AResumeAnywhereButAPiecesFirstFrameNeverMakesTheImage) {
  // The kept point must be a piece's start: from any other frame the stream is read from its middle.
  for (uint32_t f = (uint32_t)starts[1] + 1; f < (uint32_t)starts[2]; f++) {
    Slot slot;
    slot.bytes.assign(image.begin(), image.begin() + INFLATE_PIECE);
    PieceInflater b(InflateSink{&slot, Slot::write});
    ASSERT_TRUE(b.begin(size, (uint32_t)transfer.size(), 1, f));
    const InflateResult r = run(b, transfer, f, total);
    EXPECT_TRUE(r == INF_BAD || slot.bytes != image) << "from frame " << f;
    EXPECT_NE(INF_OK, r) << "refused, not only left for the digest, from frame " << f;
  }
  // The right frame with the wrong piece: the bytes land at the wrong place.
  Slot slot;
  PieceInflater b(InflateSink{&slot, Slot::write});
  slot.bytes.assign(image.begin(), image.begin() + 2 * INFLATE_PIECE);
  ASSERT_TRUE(b.begin(size, (uint32_t)transfer.size(), 2, (uint32_t)starts[1]));
  EXPECT_EQ(INF_BAD, run(b, transfer, (uint32_t)starts[1], total)) << "piece 1's 64 KB is more than the last piece holds";
}

TEST_F(Deflate, BeginRefusesAPointOutOfRange) {
  Slot slot;
  PieceInflater inf(InflateSink{&slot, Slot::write});
  const uint32_t t = (uint32_t)transfer.size();
  EXPECT_FALSE(inf.begin(size, t, 3, (uint32_t)starts[2])) << "there are three pieces";
  EXPECT_FALSE(inf.begin(size, t, 2, 1)) << "piece 2 cannot start before frame 2";
  EXPECT_FALSE(inf.begin(size, t, 0, total)) << "a frame past the end";
  EXPECT_FALSE(inf.begin(size, t, 1, total - 1)) << "pieces 1 and 2 need a frame each";
  EXPECT_FALSE(inf.begin(0, t, 0, 0));
  EXPECT_FALSE(inf.begin(size, 230, 0, 0)) << "two frames cannot hold three pieces";
  EXPECT_FALSE(inf.begin(257u * INFLATE_PIECE, 1u << 24, 0, 0)) << "more pieces than a 16 MB image has";
  EXPECT_TRUE(inf.begin(size, t, 2, (uint32_t)starts[2]));
}

TEST_F(Deflate, ACorruptStreamIsRefused) {
  // A reserved block type (11) at the start of the second piece: no deflate stream starts so.
  std::vector<uint8_t> t = transfer;
  t[starts[1] * Iface::BULK_DATA] |= 0x06;
  Slot slot;
  uint32_t stop = 0;
  EXPECT_EQ(INF_BAD, whole(t, size, &slot, &stop));
  EXPECT_EQ((uint32_t)starts[1], stop);
  EXPECT_EQ((size_t)INFLATE_PIECE, slot.bytes.size()) << "nothing of the corrupt piece is written";

  // Any one byte changed: the inflater refuses it, or it writes exactly the image's size, so the digest of what was written
  // decides (a change in the bits after a stream's end changes nothing, and the image is the right one).
  int refused = 0, wrong = 0, same = 0;
  for (size_t k = 0; k < t.size(); k += 7) {
    std::vector<uint8_t> c = transfer;
    c[k] ^= 0x5A;
    Slot s;
    const InflateResult r = whole(c, size, &s);
    if (r == INF_BAD) refused++;
    else if (s.bytes != image) wrong++;
    else same++;
    EXPECT_TRUE(r == INF_BAD || s.bytes.size() == size) << "byte " << k;
  }
  EXPECT_GT(refused, wrong + same) << "most changes are refused before the digest";
  printf("changed bytes: %d refused by the inflater, %d left to the digest, %d inflating to the same image\n", refused, wrong, same);
}

TEST_F(Deflate, PaddingThatIsNotZeroIsRefused) {
  std::vector<uint8_t> t = transfer;
  const size_t last_of_piece0 = starts[1] * Iface::BULK_DATA - 1;
  ASSERT_EQ(0, t[last_of_piece0]) << "the first piece's stream ends before its frame does";
  t[last_of_piece0] = 1;
  Slot slot;
  uint32_t stop = 0;
  EXPECT_EQ(INF_BAD, whole(t, size, &slot, &stop));
  EXPECT_EQ((uint32_t)starts[1] - 1, stop);
}

TEST_F(Deflate, ATruncatedStreamIsRefusedAtTheLastFrame) {
  for (size_t cut : {1u, 2u, 40u, 200u}) {
    std::vector<uint8_t> t(transfer.begin(), transfer.end() - cut);
    Slot slot;
    uint32_t stop = 0;
    EXPECT_EQ(INF_BAD, whole(t, size, &slot, &stop)) << cut;
    EXPECT_EQ(Iface::bulkFramesTotal((uint32_t)t.size()) - 1, stop) << cut;
  }
}

TEST_F(Deflate, APieceThatInflatesTooFarOrStopsShortIsRefused) {
  Slot a, b, c;
  EXPECT_EQ(INF_BAD, whole(transfer, size - 1, &a)) << "the last piece holds one byte less than its stream makes";
  EXPECT_LE(a.bytes.size(), (size_t)size - 1) << "never a byte past the piece";
  EXPECT_EQ(INF_BAD, whole(transfer, size + 1, &b)) << "the last piece's stream ends a byte short";
  EXPECT_EQ(INF_BAD, whole(transfer, size + INFLATE_PIECE, &c)) << "a fourth piece the transfer does not have";
}

TEST_F(Deflate, AFrameAfterTheLastPieceIsRefused) {
  std::vector<uint8_t> t = transfer;
  t.resize(Iface::bulkFramesTotal((uint32_t)t.size()) * Iface::BULK_DATA + Iface::BULK_DATA, 0);
  Slot slot;
  uint32_t stop = 0;
  EXPECT_EQ(INF_BAD, whole(t, size, &slot, &stop));
  EXPECT_EQ(total, stop) << "the frame after the one the last piece ends in";
  EXPECT_TRUE(slot.bytes == image);
}

TEST_F(Deflate, FramesComeInOrderAndAFailedWriteStopsTheInflater) {
  Slot slot;
  PieceInflater inf(InflateSink{&slot, Slot::write});
  ASSERT_TRUE(inf.begin(size, (uint32_t)transfer.size(), 0, 0));
  EXPECT_EQ(INF_BAD, inf.feed(1, transfer.data() + Iface::BULK_DATA, Iface::BULK_DATA)) << "frame 1 before frame 0";
  EXPECT_EQ(INF_BAD, inf.feed(0, transfer.data(), Iface::BULK_DATA)) << "and it stays refused";

  Slot broken;
  broken.fail = true;
  PieceInflater w(InflateSink{&broken, Slot::write});
  ASSERT_TRUE(w.begin(size, (uint32_t)transfer.size(), 0, 0));
  EXPECT_EQ(INF_WRITE, w.feed(0, transfer.data(), Iface::BULK_DATA));
  broken.fail = false;
  EXPECT_EQ(INF_WRITE, w.feed(1, transfer.data() + Iface::BULK_DATA, Iface::BULK_DATA));
}

TEST_F(Deflate, TheManifestNamesTheTransferAndItsSignatureVerifies) {
  const size_t mf = j.find("\"manifest\": {", at);
  const std::string text = str(j, "text", mf);
  Manifest m;
  ASSERT_TRUE(parseManifest(text.c_str(), text.size(), &m));
  EXPECT_EQ(ENC_DEFLATE, m.encoding);
  EXPECT_EQ(size, m.image_size);
  EXPECT_EQ((uint32_t)transfer.size(), m.transfer_size);
  uint8_t sig[SIG_LEN];
  const std::string s = str(j, "sig_b64", mf);
  ASSERT_EQ((long)SIG_LEN, base64Decode(s.data(), s.size(), sig, sizeof(sig)));
  const std::vector<uint8_t> key = hex(str(j, "release_public_key", 0));
  ASSERT_EQ(32u, key.size());
  EXPECT_TRUE(verifyManifest(text.c_str(), text.size(), sig, key.data()));
  uint8_t h[32];
  Dep::sha256(image.data(), image.size(), h);
  EXPECT_EQ(0, memcmp(h, m.image_sha256, 32)) << "the digest is over the inflated image, the one that runs";
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
