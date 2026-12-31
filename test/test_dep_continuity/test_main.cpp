#include <gtest/gtest.h>
#include <string.h>
#include <string>
#include <vector>
#include "helpers/deployment/DepContinuity.h"
#include "helpers/deployment/DepHmac.h"

using namespace Dep;

static const uint8_t KEY[CONT_KEY] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                                      17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
static const uint8_t NONCE[CONT_NONCE] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
                                          0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};

static std::vector<uint8_t> pkg(size_t n) {
  std::vector<uint8_t> p(n);
  for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(i * 31 + 7);
  return p;
}

TEST(DepContinuity, APackageComesBackWholeWithItsGeneration) {
  for (size_t n : {(size_t)1, (size_t)31, (size_t)32, (size_t)33, (size_t)500, CONT_MAX}) {
    const auto p = pkg(n);
    uint8_t sealed[CONT_SEALED_MAX], out[CONT_MAX];
    const size_t len = contSeal(KEY, NONCE, 41, p.data(), n, sealed, sizeof(sealed));
    ASSERT_EQ(CONT_HDR + n + CONT_TAG, len) << n;
    size_t m = 0;
    uint32_t gen = 0;
    ASSERT_TRUE(contOpen(KEY, sealed, len, out, sizeof(out), &m, &gen)) << n;
    EXPECT_EQ(n, m);
    EXPECT_EQ(41u, gen);
    EXPECT_EQ(0, memcmp(p.data(), out, n));
    EXPECT_NE(0, memcmp(p.data(), sealed + CONT_HDR, n)) << "not stored in the clear";
  }
}

TEST(DepContinuity, AnyChangedByteIsRefusedAndNothingIsWritten) {
  const auto p = pkg(100);
  uint8_t sealed[CONT_SEALED_MAX];
  const size_t len = contSeal(KEY, NONCE, 7, p.data(), p.size(), sealed, sizeof(sealed));
  for (size_t i = 0; i < len; i++) {
    uint8_t t[CONT_SEALED_MAX], out[CONT_MAX];
    memcpy(t, sealed, len);
    t[i] ^= 0x01;
    memset(out, 0xEE, sizeof(out));
    size_t m = 99;
    uint32_t gen = 99;
    EXPECT_FALSE(contOpen(KEY, t, len, out, sizeof(out), &m, &gen)) << "byte " << i;
    EXPECT_EQ(0xEE, out[0]) << "byte " << i;
    EXPECT_EQ(99u, m);
  }
}

TEST(DepContinuity, AnotherKeyOpensNothing) {
  const auto p = pkg(64);
  uint8_t sealed[CONT_SEALED_MAX], out[CONT_MAX];
  const size_t len = contSeal(KEY, NONCE, 1, p.data(), p.size(), sealed, sizeof(sealed));
  uint8_t other[CONT_KEY];
  memcpy(other, KEY, sizeof(other));
  other[31] ^= 0x80;
  size_t m;
  uint32_t gen;
  EXPECT_FALSE(contOpen(other, sealed, len, out, sizeof(out), &m, &gen));
}

TEST(DepContinuity, AFreshNonceGivesOtherBytesAndTheBoundsHold) {
  const auto p = pkg(64);
  uint8_t a[CONT_SEALED_MAX], b[CONT_SEALED_MAX], out[CONT_MAX];
  uint8_t nonce2[CONT_NONCE];
  memcpy(nonce2, NONCE, sizeof(nonce2));
  nonce2[0] ^= 1;
  const size_t la = contSeal(KEY, NONCE, 1, p.data(), p.size(), a, sizeof(a));
  const size_t lb = contSeal(KEY, nonce2, 1, p.data(), p.size(), b, sizeof(b));
  ASSERT_EQ(la, lb);
  EXPECT_NE(0, memcmp(a + CONT_HDR, b + CONT_HDR, p.size())) << "the nonce changes the ciphertext";
  const auto big = pkg(CONT_MAX + 1);
  EXPECT_EQ(0u, contSeal(KEY, NONCE, 1, big.data(), big.size(), a, sizeof(a))) << "one byte past the bound";
  EXPECT_EQ(0u, contSeal(KEY, NONCE, 1, p.data(), 0, a, sizeof(a))) << "an empty package";
  EXPECT_EQ(0u, contSeal(KEY, NONCE, 1, p.data(), p.size(), a, CONT_HDR + p.size() + CONT_TAG - 1)) << "cap too small";
  size_t m;
  uint32_t gen;
  EXPECT_FALSE(contOpen(KEY, a, la - 1, out, sizeof(out), &m, &gen)) << "a cut file";
  EXPECT_FALSE(contOpen(KEY, a, la, out, p.size() - 1, &m, &gen)) << "an out buffer too small";
}

static std::string hexOf(const uint8_t* b, size_t n) {
  static const char H[] = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) { s += H[b[i] >> 4]; s += H[b[i] & 15]; }
  return s;
}

// The tag a holder of the key would put on body: a file with a good tag and a header the seal never writes.
static std::vector<uint8_t> tagged(std::vector<uint8_t> body) {
  static const char LABEL[] = "mecon continuity mac v1";
  uint8_t k_mac[32], tag[32];
  hmacSha256(KEY, sizeof(KEY), reinterpret_cast<const uint8_t*>(LABEL), strlen(LABEL), k_mac);
  hmacSha256(k_mac, 32, body.data(), body.size(), tag);
  body.insert(body.end(), tag, tag + 32);
  return body;
}

// A stored package must open after an update, so the format is fixed: the tag covers every other byte. The value is
// computed with another HMAC implementation.
TEST(DepContinuity, TheStoredFormatIsFixed) {
  const auto p = pkg(300);
  uint8_t sealed[CONT_SEALED_MAX], out[CONT_MAX];
  const size_t len = contSeal(KEY, NONCE, 0x87654321u, p.data(), p.size(), sealed, sizeof(sealed));
  ASSERT_EQ(CONT_HDR + p.size() + CONT_TAG, len);
  EXPECT_EQ("4d43433121436587" "2c01", hexOf(sealed, 10));   // magic, generation and length, low byte first
  EXPECT_EQ("d6a9da63e1bf6d3499f2cbcf1f29d3b4800b38490ce88c5ad092833cbf33db71", hexOf(sealed + len - CONT_TAG, CONT_TAG));
  size_t m = 0;
  uint32_t gen = 0;
  ASSERT_TRUE(contOpen(KEY, sealed, len, out, sizeof(out), &m, &gen));
  EXPECT_EQ(0x87654321u, gen);
}

TEST(DepContinuity, NothingIsWrittenPastThePackage) {
  const auto p = pkg(33);
  uint8_t sealed[CONT_SEALED_MAX], out[CONT_MAX];
  const size_t len = contSeal(KEY, NONCE, 1, p.data(), p.size(), sealed, sizeof(sealed));
  memset(out, 0xEE, sizeof(out));
  size_t m = 0;
  uint32_t gen = 0;
  ASSERT_TRUE(contOpen(KEY, sealed, len, out, p.size(), &m, &gen));
  for (size_t i = p.size(); i < sizeof(out); i++) ASSERT_EQ(0xEE, out[i]) << i;
}

TEST(DepContinuity, AGoodTagDoesNotCoverForAWrongHeader) {
  const auto file = [](const char* magic, size_t m) {
    std::vector<uint8_t> b(magic, magic + 4);
    b.insert(b.end(), {1, 0, 0, 0, (uint8_t)m, (uint8_t)(m >> 8)});
    b.insert(b.end(), NONCE, NONCE + CONT_NONCE);
    b.resize(CONT_HDR + m, 0x5a);
    return tagged(b);
  };
  uint8_t out[CONT_MAX + 8];
  size_t m = 0;
  uint32_t gen = 0;
  const auto good = file("MCC1", CONT_MAX), other = file("MCC2", CONT_MAX), big = file("MCC1", CONT_MAX + 1);
  EXPECT_TRUE(contOpen(KEY, good.data(), good.size(), out, sizeof(out), &m, &gen)) << "the control";
  EXPECT_FALSE(contOpen(KEY, other.data(), other.size(), out, sizeof(out), &m, &gen)) << "another format's magic";
  EXPECT_FALSE(contOpen(KEY, big.data(), big.size(), out, sizeof(out), &m, &gen)) << "one byte past the bound";
}

TEST(DepContinuity, NoInputAndAPackagePastTheBoundAreRefused) {
  uint8_t sealed[CONT_SEALED_MAX + 8], out[CONT_MAX];
  size_t m = 0;
  uint32_t gen = 0;
  EXPECT_EQ(0u, contSeal(KEY, NONCE, 1, nullptr, 10, sealed, sizeof(sealed)));
  EXPECT_FALSE(contOpen(KEY, nullptr, CONT_HDR + 10 + CONT_TAG, out, sizeof(out), &m, &gen));
  const auto big = pkg(CONT_MAX + 1);
  EXPECT_EQ(0u, contSeal(KEY, NONCE, 1, big.data(), big.size(), sealed, sizeof(sealed))) << "there is room for it";
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
