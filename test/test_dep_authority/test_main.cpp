// Authority sets and DAK rotation (Deployment authority contract v1, sections 4 and 9.3), against the public
// vectors and against sets this test signs itself with the vectors' test seeds.
#include <gtest/gtest.h>
#include <string.h>
#include <string>
#include <vector>
#include "ed_25519.h"
#include "helpers/deployment/DepAuthority.h"
#include "../test_deployment_vectors/vectors.h"

using namespace Dep;

static std::vector<uint8_t> hex(const char* s) {
  std::vector<uint8_t> out(strlen(s) / 2);
  EXPECT_TRUE(hexToBytes(s, strlen(s), out.data(), out.size()));
  return out;
}

// The signed text is the signed bytes after "<domain>\0".
static std::string textOf(const char* signed_hex) {
  auto b = hex(signed_hex);
  size_t z = 0;
  while (b[z]) z++;
  return std::string(b.begin() + z + 1, b.end());
}

static std::vector<uint8_t> sigOf(const char* b64) {
  std::vector<uint8_t> s(SIG_LEN);
  EXPECT_TRUE(base64ToSig(b64, strlen(b64), s.data()));
  return s;
}

static std::vector<uint8_t> signWith(const char* seed_hex, const char* domain, const std::string& text) {
  uint8_t pub[32], prv[64];
  ed25519_create_keypair(pub, prv, hex(seed_hex).data());
  std::string m = std::string(domain) + '\0' + text;
  std::vector<uint8_t> sig(64);
  ed25519_sign(sig.data(), (const uint8_t*)m.data(), m.size(), pub, prv);
  return sig;
}

struct Fx : ::testing::Test {
  std::vector<uint8_t> dak1 = hex(PUB_DAK_EPOCH_1), dak2 = hex(PUB_DAK_EPOCH_2), dep = hex(DEPLOYMENT_ID);
  AuthoritySet out;
  SetContext first(const std::vector<uint8_t>& dak, uint32_t epoch) {
    SetContext c = { dak.data(), dep.data(), epoch, false, 0 };
    return c;
  }
  Err accept(const std::string& text, const std::vector<uint8_t>& sig, const SetContext& c) {
    return acceptSet(text.data(), text.size(), sig.data(), c, &out);
  }
  // A set with the given body fields, signed by DAK 1.
  std::string setText(const std::string& members, uint32_t rev = 1, uint32_t epoch = 1,
                      const std::string& revoked = "[]", const char* dep_hex = DEPLOYMENT_ID) {
    return std::string("{\"v\":1,\"deployment_id\":\"") + dep_hex + "\",\"authority_epoch\":" +
           std::to_string(epoch) + ",\"authority_revision\":" + std::to_string(rev) +
           ",\"issued_at\":1,\"members\":" + members + ",\"revoked\":" + revoked + "}";
  }
  std::string member(const char* id, const char* pub, uint32_t admitted) {
    return std::string("{\"instance_id\":\"") + id + "\",\"public_key\":\"" + pub +
           "\",\"admitted_revision\":" + std::to_string(admitted) + "}";
  }
  Err signedSet(const std::string& text, const SetContext& c) {
    return accept(text, signWith(SEED_DAK_EPOCH_1, "MECON-AUTHSET-v1", text), c);
  }
};

TEST_F(Fx, Rev1VectorIsAcceptedOnAFirstProvisioning) {
  ASSERT_EQ(OK, accept(textOf(AUTHORITY_SET_REV1_SIGNED_HEX), sigOf(AUTHORITY_SET_REV1_SIG), first(dak1, 1)));
  EXPECT_EQ(1u, out.authority_revision);
  EXPECT_EQ(1, out.n_members);
  EXPECT_EQ(hex(PUB_INSTANCE_A), std::vector<uint8_t>(out.members[0].public_key, out.members[0].public_key + 32));
}

TEST_F(Fx, RotationThenRev2) {
  RootState st;
  memcpy(st.dak, dak1.data(), 32);
  st.authority_epoch = 1;
  std::string rot = textOf(ROTATION_1_TO_2_SIGNED_HEX);
  ASSERT_EQ(OK, applyRotation(rot.data(), rot.size(), sigOf(ROTATION_1_TO_2_SIG).data(), dep.data(), &st));
  EXPECT_EQ(2u, st.authority_epoch);
  EXPECT_EQ(0, memcmp(st.dak, dak2.data(), 32));
  // The same statement again: from_epoch no longer matches, and the new key did not sign it.
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY,
            applyRotation(rot.data(), rot.size(), sigOf(ROTATION_1_TO_2_SIG).data(), dep.data(), &st));

  std::vector<uint8_t> root(st.dak, st.dak + 32);
  SetContext c = { root.data(), dep.data(), 2, true, 1 };
  ASSERT_EQ(OK, accept(textOf(AUTHORITY_SET_REV2_SIGNED_HEX), sigOf(AUTHORITY_SET_REV2_SIG), c));
  EXPECT_EQ(2, out.n_members);
  EXPECT_EQ(2u, out.members[1].admitted_revision);
}

TEST_F(Fx, Rev2WithoutTheRotationIsABadSignature) {
  SetContext c = { dak1.data(), dep.data(), 1, true, 1 };
  EXPECT_EQ(BAD_AUTHORITY_SIGNATURE,
            accept(textOf(AUTHORITY_SET_REV2_SIGNED_HEX), sigOf(AUTHORITY_SET_REV2_SIG), c));
}

TEST_F(Fx, OneChangedByteBreaksTheSignature) {
  std::string t = textOf(AUTHORITY_SET_REV1_SIGNED_HEX);
  t[t.find("\"authority_revision\":1") + 21] = '2';
  EXPECT_EQ(BAD_AUTHORITY_SIGNATURE, accept(t, sigOf(AUTHORITY_SET_REV1_SIG), first(dak1, 1)));
}

TEST_F(Fx, RevisionRules) {
  std::string t = textOf(AUTHORITY_SET_REV1_SIGNED_HEX);
  auto sig = sigOf(AUTHORITY_SET_REV1_SIG);
  SetContext same = { dak1.data(), dep.data(), 1, true, 1 };
  EXPECT_EQ(DUPLICATE, accept(t, sig, same));
  SetContext newer = { dak1.data(), dep.data(), 1, true, 2 };
  EXPECT_EQ(STALE_REVISION, accept(t, sig, newer));
}

// Contract section 5 steps 3 and 4 have their own codes, not bad_authority_set.
TEST_F(Fx, WrongEpochOrDeploymentHaveTheirOwnCodes) {
  std::string t = textOf(AUTHORITY_SET_REV1_SIGNED_HEX);
  auto sig = sigOf(AUTHORITY_SET_REV1_SIG);
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, accept(t, sig, first(dak1, 2)));
  std::vector<uint8_t> other = dep;
  other[0] ^= 1;
  SetContext c = { dak1.data(), other.data(), 1, false, 0 };
  EXPECT_EQ(WRONG_DEPLOYMENT, accept(t, sig, c));
}

TEST_F(Fx, AnEpochThatCouldNeverRotateIsRefused) {
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]", 1, 0), first(dak1, 0)));
  EXPECT_EQ(BAD_AUTHORITY_SET,
            signedSet(setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]", 1, MAX_EPOCH + 1), first(dak1, MAX_EPOCH + 1)));
}

TEST_F(Fx, MembershipShapeRules) {
  auto a = [&](uint32_t adm) { return member("0123456789abcdef0123456789abcdef", PUB_INSTANCE_A, adm); };
  auto b = member("fedcba9876543210fedcba9876543210", PUB_INSTANCE_B, 1);
  EXPECT_EQ(OK, signedSet(setText("[" + a(1) + "," + b + "]"), first(dak1, 1)));
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText("[]"), first(dak1, 1)));                    // no members
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText("[" + a(1) + "," + a(1) + "]"), first(dak1, 1)));  // duplicate
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText("[" + a(2) + "]"), first(dak1, 1)));        // admitted ahead
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText("[" + a(1) + "]", 1, 1,
                                                 "[\"0123456789abcdef0123456789abcdef\"]"),
                                         first(dak1, 1)));                                 // member and revoked
  std::string nine;
  for (int i = 0; i < 9; i++) {
    char id[33];
    snprintf(id, sizeof(id), "%032x", i + 1);
    nine += (i ? "," : "") + member(id, PUB_INSTANCE_A, 1);
  }
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText("[" + nine + "]"), first(dak1, 1)));        // over 8
}

TEST_F(Fx, AFullSetParses) {
  std::string members, revoked;
  for (int i = 0; i < MAX_MEMBERS; i++) {
    char id[33];
    snprintf(id, sizeof(id), "%02x%030x", (unsigned)(i + 1), 0u);   // ids differ in their first byte (a job names its issuer by the first 6)
    // A distinct real key per member: members may not share one.
    uint8_t seed[32] = {0}, pub[32], prv[64];
    seed[0] = (uint8_t)(i + 1);
    ed25519_create_keypair(pub, prv, seed);
    char pub_hex[65];
    for (int k = 0; k < 32; k++) snprintf(pub_hex + 2 * k, 3, "%02x", pub[k]);
    members += (i ? "," : "") + member(id, pub_hex, 1);
  }
  for (int i = 0; i < MAX_REVOKED; i++) {
    char id[33];
    snprintf(id, sizeof(id), "%032x", 1000 + i);
    revoked += std::string(i ? "," : "") + "\"" + id + "\"";
  }
  ASSERT_EQ(OK, signedSet(setText("[" + members + "]", 1, 1, "[" + revoked + "]"), first(dak1, 1)));
  EXPECT_EQ(MAX_MEMBERS, out.n_members);
  EXPECT_EQ(MAX_REVOKED, out.n_revoked);
  uint8_t id[16];
  ASSERT_TRUE(hexToBytes("000000000000000000000000000003e8", 32, id, 16));
  EXPECT_TRUE(out.isRevoked(id));
}

TEST_F(Fx, Base64IsStrict) {
  uint8_t s[64];
  std::string good = AUTHORITY_SET_REV1_SIG;
  EXPECT_TRUE(base64ToSig(good.data(), good.size(), s));
  EXPECT_FALSE(base64ToSig(good.data(), good.size() - 1, s));
  std::string pad = good;
  pad[87] = 'A';
  EXPECT_FALSE(base64ToSig(pad.data(), pad.size(), s));
  // Non-zero leftover bits: a second spelling of the same signature must not decode.
  std::string alt = good;
  int v = (int)(strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", alt[85]) -
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
  alt[85] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[v ^ 1];
  EXPECT_FALSE(base64ToSig(alt.data(), alt.size(), s));
}

TEST_F(Fx, RotationToAnotherDeploymentIsRefused) {
  std::string rot = "{\"v\":1,\"deployment_id\":\"00000000000000000000000000000000\",\"from_epoch\":1,"
                    "\"to_epoch\":2,\"new_public_key\":\"" + std::string(PUB_DAK_EPOCH_2) + "\",\"issued_at\":1}";
  auto sig = signWith(SEED_DAK_EPOCH_1, "MECON-DAKROT-v1", rot);
  RootState st;
  memcpy(st.dak, dak1.data(), 32);
  st.authority_epoch = 1;
  EXPECT_EQ(WRONG_DEPLOYMENT, applyRotation(rot.data(), rot.size(), sig.data(), dep.data(), &st));
  EXPECT_EQ(1u, st.authority_epoch);
  // An epoch skip, correctly signed.
  std::string skip = "{\"v\":1,\"deployment_id\":\"" + std::string(DEPLOYMENT_ID) +
                     "\",\"from_epoch\":1,\"to_epoch\":3,\"new_public_key\":\"" + PUB_DAK_EPOCH_2 + "\"}";
  auto sig2 = signWith(SEED_DAK_EPOCH_1, "MECON-DAKROT-v1", skip);
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, applyRotation(skip.data(), skip.size(), sig2.data(), dep.data(), &st));
}

// Two members sharing one public key: refused, as the unsigned issuer field could then move a command between their
// replay windows.
TEST_F(Fx, DuplicateMemberKeysAreRefused) {
  std::string two = "[" + member("0123456789abcdef0123456789abcdef", PUB_INSTANCE_A, 1) + "," +
                    member("fedcba9876543210fedcba9876543210", PUB_INSTANCE_A, 1) + "]";
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText(two), first(dak1, 1)));
}

// The job identity carries the first 6 bytes of the id: two members sharing them would answer for each other.
TEST_F(Fx, MembersMustDifferInTheFirstSixBytesOfTheirId) {
  std::string same = "[" + member("0123456789abcdef0123456789abcdef", PUB_INSTANCE_A, 1) + "," +
                     member("0123456789abfedcba9876543210fedc", PUB_INSTANCE_B, 1) + "]";
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText(same), first(dak1, 1)));
  std::string sixth = "[" + member("0123456789abcdef0123456789abcdef", PUB_INSTANCE_A, 1) + "," +
                      member("0123456789accdef0123456789abcdef", PUB_INSTANCE_B, 1) + "]";
  EXPECT_EQ(OK, signedSet(setText(sixth), first(dak1, 1))) << "the sixth byte differs, and the rest does not matter";
}

TEST(WeakKeys, SmallOrderPointsAreRefusedRealKeysPass) {
  uint8_t identity[32] = {1};   // y = 1: the neutral element
  uint8_t order4[32] = {0};     // y = 0: a point of order 4
  EXPECT_TRUE(weakKey(identity));
  EXPECT_TRUE(weakKey(order4));
  std::vector<uint8_t> real = hex(PUB_DAK_EPOCH_1);
  EXPECT_FALSE(weakKey(real.data()));
  EXPECT_FALSE(weakKey(hex(PUB_INSTANCE_B).data()));
}

TEST_F(Fx, AWeakMemberKeyIsRefused) {
  std::string weak(64, '0');   // all-zero key: order 4
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText("[" + member("0123456789abcdef0123456789abcdef", weak.c_str(), 1) + "]"),
                                         first(dak1, 1)));
}

TEST_F(Fx, ARotationToAWeakKeyIsRefused) {
  std::string weak = "01" + std::string(62, '0');   // the identity point
  std::string rot = "{\"v\":1,\"deployment_id\":\"" + std::string(DEPLOYMENT_ID) +
                    "\",\"from_epoch\":1,\"to_epoch\":2,\"new_public_key\":\"" + weak + "\"}";
  auto sig = signWith(SEED_DAK_EPOCH_1, "MECON-DAKROT-v1", rot);
  RootState st;
  memcpy(st.dak, dak1.data(), 32);
  st.authority_epoch = 1;
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, applyRotation(rot.data(), rot.size(), sig.data(), dep.data(), &st));
  EXPECT_EQ(1u, st.authority_epoch);
}

// ---- every check of a set and of a rotation on its own (Issue #205)

// setText with one field's text replaced: the signature still holds, so only the field's own check can refuse it.
static std::string with(std::string text, const std::string& from, const std::string& to) {
  const size_t at = text.find(from);
  EXPECT_NE(std::string::npos, at) << from;
  return at == std::string::npos ? text : text.replace(at, from.size(), to);
}

// count members with distinct ids and distinct real keys, the ids counting down.
static std::string distinctMembers(int count) {
  std::string out;
  for (int i = 0; i < count; i++) {
    uint8_t seed[32] = {0}, pub[32], prv[64];
    seed[0] = (uint8_t)(i + 1);
    ed25519_create_keypair(pub, prv, seed);
    char m[200], pub_hex[65];
    for (int k = 0; k < 32; k++) snprintf(pub_hex + 2 * k, 3, "%02x", pub[k]);
    snprintf(m, sizeof(m), "%s{\"instance_id\":\"%02x%030x\",\"public_key\":\"%s\",\"admitted_revision\":1}", i ? "," : "",
             (unsigned)(count - i), 0u, pub_hex);
    out += m;
  }
  return out;
}

TEST_F(Fx, EveryNumberOfASetIsChecked) {
  const SetContext c = first(dak1, 1);
  const std::string good = setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]");
  ASSERT_EQ(OK, signedSet(good, c));
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(with(good, "\"v\":1", "\"v\":2"), c));
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(with(good, "\"authority_revision\":1", "\"authority_revision\":0"), c));
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(with(good, "\"admitted_revision\":1", "\"admitted_revision\":0"), c));
  // issued_at is informational: absent or any u32 is fine, anything else is malformed.
  EXPECT_EQ(OK, signedSet(with(good, "\"issued_at\":1,", ""), c));
  EXPECT_EQ(OK, signedSet(with(good, "\"issued_at\":1", "\"issued_at\":0"), c));
  EXPECT_EQ(OK, signedSet(with(good, "\"issued_at\":1", "\"issued_at\":4294967295"), c));
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(with(good, "\"issued_at\":1", "\"issued_at\":4294967296"), c));
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(with(good, "\"issued_at\":1", "\"issued_at\":\"1\""), c));
}

// out still holds the set before: a field that is missing may not be read from there.
TEST_F(Fx, AMissingFieldIsNotTakenFromTheSetBefore) {
  const SetContext c = first(dak1, 1);
  const std::string good = setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]");
  for (const char* field : { "\"v\":", "\"deployment_id\":", "\"authority_epoch\":", "\"authority_revision\":", "\"members\":",
                             "\"instance_id\":", "\"public_key\":", "\"admitted_revision\":" }) {
    ASSERT_EQ(OK, signedSet(good, c));
    std::string other = field;
    other[1] = 'X';
    EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(with(good, field, other), c)) << field;
  }
}

TEST_F(Fx, TheLargestEpochIsAccepted) {
  EXPECT_EQ(OK, signedSet(setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]", 1, MAX_EPOCH), first(dak1, MAX_EPOCH)));
}

// Nine members and seventeen revoked ids with nothing else wrong: one more than there is room for.
TEST_F(Fx, OneMemberOrRevokedIdTooManyIsRefusedAndNotStored) {
  const SetContext c = first(dak1, 1);
  EXPECT_EQ(OK, signedSet(setText("[" + distinctMembers(MAX_MEMBERS) + "]"), c));
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText("[" + distinctMembers(MAX_MEMBERS + 1) + "]"), c));
  std::string revoked;
  for (int i = 0; i < MAX_REVOKED + 1; i++) {
    char id[36];
    snprintf(id, sizeof(id), "%s\"%032x\"", i ? "," : "", 1000 + i);
    revoked += id;
  }
  struct { AuthoritySet set; uint8_t after[2 * ID_LEN]; } room;
  memset(&room, 0xEE, sizeof(room));
  const std::string text = setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]", 1, 1, "[" + revoked + "]");
  EXPECT_EQ(BAD_AUTHORITY_SET, acceptSet(text.data(), text.size(), signWith(SEED_DAK_EPOCH_1, "MECON-AUTHSET-v1", text).data(), c,
                                         &room.set));
  for (uint8_t b : room.after) EXPECT_EQ(0xEE, b);
}

TEST_F(Fx, RevokedIsAnArrayOrAbsent) {
  const SetContext c = first(dak1, 1);
  const std::string one = "[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]";
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(setText(one, 1, 1, "{}"), c));
  out.n_revoked = 7;
  ASSERT_EQ(OK, signedSet(with(setText(one), ",\"revoked\":[]", ""), c));
  EXPECT_EQ(0, out.n_revoked);
}

TEST_F(Fx, TheLengthOfASetIsCheckedBeforeItsSignature) {
  const SetContext c = first(dak1, 1);
  const std::vector<uint8_t> no_sig(SIG_LEN, 0);
  EXPECT_EQ(BAD_AUTHORITY_SET, acceptSet(nullptr, 5, no_sig.data(), c, &out));
  EXPECT_EQ(BAD_AUTHORITY_SET, accept("", no_sig, c));
  EXPECT_EQ(BAD_AUTHORITY_SIGNATURE, accept("{", no_sig, c));
  std::string text = setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]");
  text.resize(MAX_SET_TEXT, ' ');
  EXPECT_EQ(OK, signedSet(text, c));
  EXPECT_EQ(BAD_AUTHORITY_SET, signedSet(text + " ", c));
}

TEST(AuthoritySetLookup, FindsWhatIsThereAndNothingPastTheCount) {
  AuthoritySet s;
  memset(&s, 0, sizeof(s));
  s.n_members = s.n_revoked = 2;
  for (int i = 0; i < 3; i++) {   // the third of each is what a longer set before it left behind
    memset(s.members[i].instance_id, 0x10 * (i + 1), ID_LEN);
    memset(s.revoked[i], 0x11 * (i + 5), ID_LEN);
  }
  EXPECT_EQ(0, s.memberIndex(s.members[0].instance_id));
  EXPECT_EQ(1, s.memberIndex(s.members[1].instance_id));
  EXPECT_EQ(-1, s.memberIndex(s.members[2].instance_id));
  EXPECT_TRUE(s.isRevoked(s.revoked[0]));
  EXPECT_TRUE(s.isRevoked(s.revoked[1]));
  EXPECT_FALSE(s.isRevoked(s.revoked[2]));
  uint8_t next[ID_LEN];
  memcpy(next, s.revoked[0], ID_LEN);
  next[ID_LEN - 1]--;
  EXPECT_FALSE(s.isRevoked(next));
  s.n_revoked = 0;
  EXPECT_FALSE(s.isRevoked(s.revoked[0]));
}

TEST(WireEncodings, HexTakesBothCasesAndNothingElse) {
  uint8_t b[4] = {0};
  ASSERT_TRUE(hexToBytes("09afAF1e", 8, b, 4));
  const uint8_t want[4] = { 0x09, 0xaf, 0xaf, 0x1e };
  EXPECT_EQ(0, memcmp(want, b, 4));
  EXPECT_FALSE(hexToBytes(nullptr, 8, b, 4));
  EXPECT_FALSE(hexToBytes("09afAF1e", 6, b, 4));
  EXPECT_FALSE(hexToBytes("09afAF1e", 8, b, 3));
  for (char c : { '/', ':', '@', 'G', 'Z', '`', 'g', 'z', ' ' }) {   // the characters next to each range, and some further off
    const char high[3] = { c, '0', 0 }, low[3] = { '0', c, 0 };
    EXPECT_FALSE(hexToBytes(high, 2, b, 1)) << c;
    EXPECT_FALSE(hexToBytes(low, 2, b, 1)) << c;
  }
}

TEST(WireEncodings, Base64TakesOnlyItsAlphabetAndBothPads) {
  uint8_t s[SIG_LEN];
  const std::string good = AUTHORITY_SET_REV1_SIG;
  EXPECT_FALSE(base64ToSig(nullptr, 88, s));
  for (char c : { '*', ',', '.', ':', '@', '[', '`', '{', '=' }) {
    std::string bad = good;
    bad[40] = c;
    EXPECT_FALSE(base64ToSig(bad.data(), bad.size(), s)) << c;
  }
  std::string one_pad = good;
  one_pad[86] = 'A';
  EXPECT_FALSE(base64ToSig(one_pad.data(), one_pad.size(), s));
}

TEST(WeakKeys, AKeyOffTheCurveAndAPointOfOrderEightAreRefused) {
  const uint8_t off_curve[32] = {2};   // no x for y = 2
  EXPECT_TRUE(weakKey(off_curve));
  EXPECT_TRUE(weakKey(hex("26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05").data()));
}

struct Rotation : Fx {
  RootState st;
  static std::string text(uint32_t from, uint32_t to, const char* v = "1") {
    return std::string("{\"v\":") + v + ",\"deployment_id\":\"" + DEPLOYMENT_ID + "\",\"from_epoch\":" + std::to_string(from) +
           ",\"to_epoch\":" + std::to_string(to) + ",\"new_public_key\":\"" + PUB_DAK_EPOCH_2 + "\"}";
  }
  Err apply(const std::string& t, uint32_t epoch = 1, const char* seed = SEED_DAK_EPOCH_1) {
    memcpy(st.dak, dak1.data(), KEY_LEN);
    st.authority_epoch = epoch;
    const Err e = applyRotation(t.data(), t.size(), signWith(seed, "MECON-DAKROT-v1", t).data(), dep.data(), &st);
    EXPECT_EQ(0, memcmp(st.dak, (e == OK ? dak2 : dak1).data(), KEY_LEN));   // the trust root moves on OK and only then
    if (e != OK) EXPECT_EQ(epoch, st.authority_epoch);
    return e;
  }
};

// The statement is right in every field: only the stored key's signature makes it a rotation.
TEST_F(Rotation, OnlyTheStoredKeySignsOne) {
  EXPECT_EQ(OK, apply(text(1, 2)));
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, apply(text(1, 2), 1, SEED_DAK_EPOCH_2));   // the new key cannot bring itself in
}

TEST_F(Rotation, StartsAtTheStoredEpochAndEndsAtTheLargest) {
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, apply(text(5, 6)));
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, apply(text(1, 2), 2));
  EXPECT_EQ(OK, apply(text(MAX_EPOCH - 1, MAX_EPOCH), MAX_EPOCH - 1));
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, apply(text(MAX_EPOCH, MAX_EPOCH + 1), MAX_EPOCH));
}

TEST_F(Rotation, VersionAndLengthAreChecked) {
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, apply(text(1, 2, "2")));
  std::string t = text(1, 2);
  t.resize(1024, ' ');
  EXPECT_EQ(OK, apply(t));
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, apply(t + " "));
  const std::vector<uint8_t> no_sig(SIG_LEN, 0);
  EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, applyRotation(nullptr, 5, no_sig.data(), dep.data(), &st));
}

#ifdef __GLIBC__
// The heap is small on a board: with no memory for the signed bytes or for the parsed text nothing is accepted, and what
// was taken is given back.
static int s_allocations_before_failure = -1;   // -1: none fails
static long s_live = 0;
extern "C" void* __libc_malloc(size_t);
extern "C" void __libc_free(void*);
extern "C" void* malloc(size_t n) {
  if (s_allocations_before_failure >= 0 && s_allocations_before_failure-- == 0) return nullptr;
  s_live++;
  return __libc_malloc(n);
}
extern "C" void free(void* p) {
  if (p) s_live--;
  __libc_free(p);
}

TEST_F(Rotation, WithoutMemoryNothingIsAccepted) {
  const std::string set = setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]"), rot = text(1, 2);
  const std::vector<uint8_t> set_sig = signWith(SEED_DAK_EPOCH_1, "MECON-AUTHSET-v1", set);
  const std::vector<uint8_t> rot_sig = signWith(SEED_DAK_EPOCH_1, "MECON-DAKROT-v1", rot);
  const SetContext c = first(dak1, 1);
  memcpy(st.dak, dak1.data(), KEY_LEN);
  st.authority_epoch = 1;
  const Err set_err[2] = { BAD_AUTHORITY_SIGNATURE, BAD_AUTHORITY_SET };   // the signed bytes, then the parsed text
  for (int k = 0; k < 2; k++) {
    s_allocations_before_failure = k;
    const Err e = acceptSet(set.data(), set.size(), set_sig.data(), c, &out);
    s_allocations_before_failure = k;
    const Err r = applyRotation(rot.data(), rot.size(), rot_sig.data(), dep.data(), &st);
    s_allocations_before_failure = -1;
    EXPECT_EQ(set_err[k], e) << k;
    EXPECT_EQ(UNTRUSTED_AUTHORITY_KEY, r) << k;
    EXPECT_EQ(1u, st.authority_epoch) << k;
  }
}

TEST_F(Rotation, WhatACheckAllocatesIsFreed) {
  const std::string set = setText("[" + member(INSTANCE_IDS_A, PUB_INSTANCE_A, 1) + "]"), rot = text(1, 2);
  const std::vector<uint8_t> set_sig = signWith(SEED_DAK_EPOCH_1, "MECON-AUTHSET-v1", set);
  const std::vector<uint8_t> rot_sig = signWith(SEED_DAK_EPOCH_1, "MECON-DAKROT-v1", rot);
  const SetContext c = first(dak1, 1);
  memcpy(st.dak, dak1.data(), KEY_LEN);
  st.authority_epoch = 1;
  const long before = s_live;
  const Err e = acceptSet(set.data(), set.size(), set_sig.data(), c, &out);
  const Err r = applyRotation(rot.data(), rot.size(), rot_sig.data(), dep.data(), &st);
  const long after = s_live;
  EXPECT_EQ(OK, e);
  EXPECT_EQ(OK, r);
  EXPECT_EQ(before, after);
}
#endif

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
