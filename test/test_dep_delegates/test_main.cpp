#include <gtest/gtest.h>
#include <string.h>
#include <string>
#include <vector>
#include "helpers/deployment/DepContinuity.h"
#include "helpers/deployment/DepDelegates.h"
#include "helpers/deployment/DepHmac.h"

using namespace Dep;

static const uint8_t KEY[DLG_KEY] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                                     17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
static const uint8_t NONCE[DLG_NONCE] = {0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
                                         0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF};

static std::vector<uint8_t> records(size_t n) {
  std::vector<uint8_t> p(n * DLG_REC);
  for (size_t i = 0; i < p.size(); i++) p[i] = (uint8_t)(i * 29 + 5);
  return p;
}

TEST(DepDelegates, TheRecordsComeBackWholeAndAreNotStoredInTheClear) {
  for (size_t n = 1; n <= DLG_SLOTS; n++) {
    const auto p = records(n);
    uint8_t sealed[DLG_SEALED_MAX], out[DLG_PLAIN_MAX];
    const size_t len = dlgSeal(KEY, NONCE, p.data(), p.size(), sealed, sizeof(sealed));
    ASSERT_EQ(DLG_HDR + p.size() + DLG_TAG, len) << n;
    size_t m = 0;
    ASSERT_TRUE(dlgOpen(KEY, sealed, len, out, sizeof(out), &m)) << n;
    EXPECT_EQ(p.size(), m);
    EXPECT_EQ(0, memcmp(p.data(), out, m));
    EXPECT_NE(0, memcmp(p.data(), sealed + DLG_HDR, p.size())) << "not stored in the clear";
  }
}

TEST(DepDelegates, AnyChangedByteIsRefusedAndNothingIsWritten) {
  const auto p = records(2);
  uint8_t sealed[DLG_SEALED_MAX];
  const size_t len = dlgSeal(KEY, NONCE, p.data(), p.size(), sealed, sizeof(sealed));
  for (size_t i = 0; i < len; i++) {
    uint8_t t[DLG_SEALED_MAX], out[DLG_PLAIN_MAX];
    memcpy(t, sealed, len);
    t[i] ^= 0x01;
    memset(out, 0xEE, sizeof(out));
    size_t m = 0;
    EXPECT_FALSE(dlgOpen(KEY, t, len, out, sizeof(out), &m)) << i;
    for (size_t j = 0; j < sizeof(out); j++) ASSERT_EQ(0xEE, out[j]) << i;
  }
}

TEST(DepDelegates, AnotherKeyAnotherLengthAndATruncationAreRefused) {
  const auto p = records(1);
  uint8_t sealed[DLG_SEALED_MAX], out[DLG_PLAIN_MAX];
  const size_t len = dlgSeal(KEY, NONCE, p.data(), p.size(), sealed, sizeof(sealed));
  uint8_t other[DLG_KEY];
  memcpy(other, KEY, sizeof(other));
  other[0] ^= 1;
  size_t m = 0;
  EXPECT_FALSE(dlgOpen(other, sealed, len, out, sizeof(out), &m));
  EXPECT_FALSE(dlgOpen(KEY, sealed, len - 1, out, sizeof(out), &m));
  EXPECT_FALSE(dlgOpen(KEY, sealed, len, out, p.size() - 1, &m)) << "a destination too small";
}

TEST(DepDelegates, AFileCutShortOrWithBytesAddedIsRefused) {
  const auto p = records(2);
  uint8_t sealed[DLG_SEALED_MAX + 1], out[DLG_PLAIN_MAX];
  const size_t len = dlgSeal(KEY, NONCE, p.data(), p.size(), sealed, DLG_SEALED_MAX);
  ASSERT_GT(len, 0u);
  size_t m = 0;
  EXPECT_TRUE(dlgOpen(KEY, sealed, len, out, sizeof(out), &m));
  EXPECT_FALSE(dlgOpen(KEY, sealed, len - 1, out, sizeof(out), &m)) << "cut: the tag would be read past the end";
  sealed[len] = 0;
  EXPECT_FALSE(dlgOpen(KEY, sealed, len + 1, out, sizeof(out), &m)) << "a byte added";
}

TEST(DepDelegates, OnlyWholeRecordsUpToTheLimitAreSealed) {
  const auto p = records(DLG_SLOTS + 1);
  uint8_t sealed[DLG_SEALED_MAX + DLG_REC];
  EXPECT_EQ(0u, dlgSeal(KEY, NONCE, p.data(), DLG_SLOTS * DLG_REC + DLG_REC, sealed, sizeof(sealed))) << "a fifth";
  EXPECT_EQ(0u, dlgSeal(KEY, NONCE, p.data(), DLG_REC - 1, sealed, sizeof(sealed))) << "a part of one";
  EXPECT_EQ(0u, dlgSeal(KEY, NONCE, p.data(), 0, sealed, sizeof(sealed))) << "none";
  EXPECT_EQ(0u, dlgSeal(KEY, NONCE, p.data(), DLG_REC, sealed, DLG_HDR + DLG_REC + DLG_TAG - 1)) << "no room";
}

TEST(DepDelegates, TheContinuityPackagesBytesNeverOpenAsTheTableAndTheOtherWayRound) {
  const auto p = records(1);
  uint8_t sealed[DLG_SEALED_MAX], out[DLG_PLAIN_MAX];
  const size_t len = dlgSeal(KEY, NONCE, p.data(), p.size(), sealed, sizeof(sealed));
  uint8_t pkg[CONT_MAX];
  size_t m = 0;
  uint32_t gen = 0;
  EXPECT_FALSE(contOpen(KEY, sealed, len, pkg, sizeof(pkg), &m, &gen));
  uint8_t cs[CONT_SEALED_MAX];
  const size_t cl = contSeal(KEY, NONCE, 1, p.data(), p.size(), cs, sizeof(cs));
  ASSERT_GT(cl, 0u);
  EXPECT_FALSE(dlgOpen(KEY, cs, cl, out, sizeof(out), &m));
}

static std::string hexOf(const uint8_t* b, size_t n) {
  static const char H[] = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) { s += H[b[i] >> 4]; s += H[b[i] & 15]; }
  return s;
}

// The tag a holder of the key would put on body: a file with a good tag and a header the seal never writes.
static std::vector<uint8_t> tagged(std::vector<uint8_t> body) {
  static const char LABEL[] = "mecon delegates mac v1";
  uint8_t k_mac[32], tag[32];
  hmacSha256(KEY, sizeof(KEY), reinterpret_cast<const uint8_t*>(LABEL), strlen(LABEL), k_mac);
  hmacSha256(k_mac, 32, body.data(), body.size(), tag);
  body.insert(body.end(), tag, tag + 32);
  return body;
}

// The stored table must open after an update, so the format is fixed: the tag covers every other byte. The value is
// computed with another HMAC implementation.
TEST(DepDelegates, TheStoredFormatIsFixed) {
  const auto p = records(DLG_SLOTS);
  uint8_t sealed[DLG_SEALED_MAX];
  const size_t len = dlgSeal(KEY, NONCE, p.data(), p.size(), sealed, sizeof(sealed));
  ASSERT_EQ(DLG_HDR + p.size() + DLG_TAG, len);
  EXPECT_EQ("4d4447318401", hexOf(sealed, 6));   // magic, then the length, low byte first
  EXPECT_EQ("d56c2db8d5b3c4c9d0c1337673e86bbedc963572dbdaacfd72a1da99b9798d99", hexOf(sealed + len - DLG_TAG, DLG_TAG));
}

TEST(DepDelegates, AFreshNonceGivesOtherBytes) {
  const auto p = records(1);
  uint8_t a[DLG_SEALED_MAX], b[DLG_SEALED_MAX], nonce2[DLG_NONCE];
  memcpy(nonce2, NONCE, sizeof(nonce2));
  nonce2[DLG_NONCE - 1] ^= 1;
  ASSERT_GT(dlgSeal(KEY, NONCE, p.data(), p.size(), a, sizeof(a)), 0u);
  ASSERT_GT(dlgSeal(KEY, nonce2, p.data(), p.size(), b, sizeof(b)), 0u);
  EXPECT_NE(0, memcmp(a + DLG_HDR, b + DLG_HDR, p.size())) << "one key stream for two tables gives both away";
}

TEST(DepDelegates, NothingIsWrittenPastTheRecords) {
  const auto p = records(1);
  uint8_t sealed[DLG_SEALED_MAX], out[DLG_PLAIN_MAX];
  const size_t len = dlgSeal(KEY, NONCE, p.data(), p.size(), sealed, sizeof(sealed));
  memset(out, 0xEE, sizeof(out));
  size_t m = 0;
  ASSERT_TRUE(dlgOpen(KEY, sealed, len, out, p.size(), &m));
  for (size_t i = p.size(); i < sizeof(out); i++) ASSERT_EQ(0xEE, out[i]) << i;
}

TEST(DepDelegates, AGoodTagDoesNotCoverForAWrongHeader) {
  const auto file = [](const char* magic, size_t m) {
    std::vector<uint8_t> b(magic, magic + 4);
    b.insert(b.end(), {(uint8_t)m, (uint8_t)(m >> 8)});
    b.insert(b.end(), NONCE, NONCE + DLG_NONCE);
    b.resize(DLG_HDR + m, 0x5a);
    return tagged(b);
  };
  uint8_t out[DLG_PLAIN_MAX + DLG_REC];
  size_t m = 0;
  const auto good = file("MDG1", 2 * DLG_REC), other = file("MDG2", 2 * DLG_REC), part = file("MDG1", 2 * DLG_REC - 1),
             big = file("MDG1", DLG_PLAIN_MAX + DLG_REC);
  EXPECT_TRUE(dlgOpen(KEY, good.data(), good.size(), out, sizeof(out), &m)) << "the control";
  EXPECT_FALSE(dlgOpen(KEY, other.data(), other.size(), out, sizeof(out), &m)) << "another format's magic";
  EXPECT_FALSE(dlgOpen(KEY, part.data(), part.size(), out, sizeof(out), &m)) << "a part of a record";
  EXPECT_FALSE(dlgOpen(KEY, big.data(), big.size(), out, sizeof(out), &m)) << "a fifth record";
}

TEST(DepDelegates, NoInputIsRefused) {
  uint8_t sealed[DLG_SEALED_MAX], out[DLG_PLAIN_MAX];
  size_t m = 0;
  EXPECT_EQ(0u, dlgSeal(KEY, NONCE, nullptr, DLG_REC, sealed, sizeof(sealed)));
  EXPECT_FALSE(dlgOpen(KEY, nullptr, DLG_HDR + DLG_REC + DLG_TAG, out, sizeof(out), &m));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
