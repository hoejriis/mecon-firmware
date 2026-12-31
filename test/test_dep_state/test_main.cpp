// Loading the Deployment state from its two copies, and the status.deployment object.
#include <gtest/gtest.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <string>
#include <vector>
#include "helpers/deployment/DepMarker.h"
#include "helpers/deployment/DepState.h"
#include "../test_deployment_vectors/vectors.h"

using namespace Dep;

// The n-th allocation from now that may fail (new (std::nothrow)) does: 0 is none.
static int g_fail_new = 0;
// The loaded states given back, and how many of them still held a run of SECRET bytes.
static const uint8_t SECRET = 0xC7;
static int g_freed = 0, g_leaked = 0;
void* operator new(size_t n) {
  if (void* p = malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void* operator new(size_t n, const std::nothrow_t&) noexcept {
  return g_fail_new > 0 && --g_fail_new == 0 ? nullptr : malloc(n ? n : 1);
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t n) noexcept {
  if (p && n == sizeof(DepState)) {
    g_freed++;
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0, run = 0; i < n; i++)
      if ((run = b[i] == SECRET ? run + 1 : 0) == UNLOCK_LEN) { g_leaked++; break; }
  }
  free(p);
}

static std::vector<uint8_t> hex(const char* s) {
  std::vector<uint8_t> out(strlen(s) / 2);
  EXPECT_TRUE(hexToBytes(s, strlen(s), out.data(), out.size()));
  return out;
}

static std::string textOf(const char* signed_hex) {
  auto b = hex(signed_hex);
  size_t z = 0;
  while (b[z]) z++;
  return std::string(b.begin() + z + 1, b.end());
}

struct Fx : ::testing::Test {
  std::string set1 = textOf(AUTHORITY_SET_REV1_SIGNED_HEX);

  Record rec(uint32_t prov = 1) {
    Record r;
    memset(&r, 0, sizeof(r));
    r.contract_version = 1;
    hexToBytes(DEPLOYMENT_ID, 32, r.deployment_id, ID_LEN);
    strcpy(r.deployment_name, "Example mesh");
    hexToBytes(PUB_DAK_EPOCH_1, 64, r.dak, KEY_LEN);
    r.authority_epoch = 1;
    r.authority_revision = 1;
    r.provision_revision = prov;
    r.sync_key_generation = 4;
    base64ToSig(AUTHORITY_SET_REV1_SIG, 88, r.set_sig);
    r.set_len = (uint16_t)set1.size();
    r.n_adm = 1;
    hexToBytes(INSTANCE_IDS_A, 32, r.adm[0].instance_id, ID_LEN);
    r.adm[0].admitted_revision = 1;
    return r;
  }
  std::vector<uint8_t> frame(const Record& r, uint32_t gen) {
    std::vector<uint8_t> b(MAX_FRAME);
    size_t n = encodeRecord(r, set1.data(), gen, b.data(), b.size());
    EXPECT_GT(n, 0u);
    b.resize(n);
    return b;
  }
  static Copy of(const std::vector<uint8_t>& b) { Copy c = { b.data(), b.size() }; return c; }
  std::string status(const DepState* s, bool hardened = false) {
    char buf[512];
    Iface::JsonWriter w(buf, sizeof(buf));
    w.beginObject();
    depWriteStatus(w, s ? s->state : LS_ABSENT, s, hardened);
    w.endObject();
    EXPECT_TRUE(w.ok());
    return std::string(buf, w.size());
  }
};

TEST_F(Fx, AbsentIsNoStateAndNoStatusObject) {
  Copy none = { nullptr, 0 };
  DepState* s = (DepState*)1;
  EXPECT_EQ(LS_ABSENT, depLoad(none, none, &s));
  EXPECT_EQ(nullptr, s);
  EXPECT_EQ("{}", status(nullptr));
}

TEST_F(Fx, IntactRecordLoadsWithItsSet) {
  auto a = frame(rec(1), 1), b = frame(rec(2), 2);
  DepState* s = nullptr;
  depLoad(of(a), of(b), &s);
  ASSERT_NE(nullptr, s);
  ASSERT_EQ(LS_OK, s->state);
  EXPECT_EQ(1, s->slot);
  EXPECT_EQ(2u, s->rec.provision_revision);
  EXPECT_EQ(1, s->set.n_members);
  std::string j = status(s, true);
  EXPECT_NE(std::string::npos, j.find("\"deployment_id\":\"" + std::string(DEPLOYMENT_ID) + "\""));
  EXPECT_NE(std::string::npos, j.find("\"authority_revision\":1"));
  EXPECT_NE(std::string::npos, j.find("\"provision_revision\":2"));
  EXPECT_NE(std::string::npos, j.find("\"posture\":\"hardened\""));
  EXPECT_EQ(std::string::npos, j.find("\"state\""));
  depFree(s);
}

static std::vector<uint8_t> marksFrame(uint32_t revision, uint32_t admitted, uint32_t mark, uint32_t gen) {
  Marks m;
  memset(&m, 0, sizeof(m));
  m.revision = revision;
  m.n = 1;
  hexToBytes(INSTANCE_IDS_A, 32, m.m[0].instance_id, ID_LEN);
  m.m[0].admitted_revision = admitted;
  m.m[0].wm.mark = mark;
  std::vector<uint8_t> b(MARKS_FRAME);
  b.resize(encodeMarks(m, gen, b.data(), b.size()));
  return b;
}

TEST_F(Fx, MarksLoadAndReconcileWithTheRecord) {
  auto a = frame(rec(1), 1);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), Copy{ nullptr, 0 }, &s));
  auto m = marksFrame(1, 1, 33, 4);
  depLoadMarks(s, of(m), Copy{ nullptr, 0 });
  EXPECT_FALSE(s->marks_lost);
  EXPECT_FALSE(s->marks_dirty);
  EXPECT_EQ(0, s->blocked);
  EXPECT_EQ(33u, s->marks.m[0].wm.mark);
  EXPECT_EQ(0, s->marks_slot);
  EXPECT_EQ(4u, s->marks_generation);
  depFree(s);
}

// The other marks copy exists but is damaged: the intact one may be the older, so its mark may have rolled back. Every
// member is blocked until re-admitted, the blocked state is written back, and the status says so.
TEST_F(Fx, ADamagedOtherMarksCopyBlocksEveryMemberAndIsReported) {
  auto a = frame(rec(1), 1);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), Copy{ nullptr, 0 }, &s));
  auto m = marksFrame(1, 1, 33, 4);
  std::vector<uint8_t> junk(40, 0xAB);
  depLoadMarks(s, of(m), of(junk));
  EXPECT_TRUE(s->marks_fallback);
  EXPECT_FALSE(s->marks_lost);
  EXPECT_TRUE(s->marks_dirty);
  EXPECT_EQ(1, s->blocked);
  EXPECT_EQ(MARK_BLOCKED, s->marks.m[0].wm.mark);
  EXPECT_NE(std::string::npos, status(s).find("\"marks_fallback\":true"));
  // damage in the other slot counts the same
  depLoadMarks(s, of(junk), of(m));
  EXPECT_TRUE(s->marks_fallback);
  EXPECT_EQ(MARK_BLOCKED, s->marks.m[0].wm.mark);
  // controls: both intact, and the other copy simply absent, are not a fallback
  auto m2 = marksFrame(1, 1, 40, 5);
  depLoadMarks(s, of(m), of(m2));
  EXPECT_FALSE(s->marks_fallback);
  EXPECT_EQ(40u, s->marks.m[0].wm.mark);
  EXPECT_NE(std::string::npos, status(s).find("\"marks_fallback\":false"));
  depLoadMarks(s, of(m), Copy{ nullptr, 0 });
  EXPECT_FALSE(s->marks_fallback);
  EXPECT_EQ(33u, s->marks.m[0].wm.mark);
  depFree(s);
}

// Marks lost while the record exists: fail closed, every member blocked, and the blocked state written back.
TEST_F(Fx, LostMarksBlockEveryMember) {
  auto a = frame(rec(1), 1);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), Copy{ nullptr, 0 }, &s));
  depLoadMarks(s, Copy{ nullptr, 0 }, Copy{ nullptr, 0 });
  EXPECT_TRUE(s->marks_lost);
  EXPECT_TRUE(s->marks_dirty);
  EXPECT_EQ(1, s->blocked);
  EXPECT_EQ(MARK_BLOCKED, s->marks.m[0].wm.mark);
  EXPECT_NE(std::string::npos, status(s).find("\"blocked_members\":1"));
  std::vector<uint8_t> junk(20, 0x55);   // corrupt is lost too, never a fresh start
  depLoadMarks(s, of(junk), Copy{ nullptr, 0 });
  EXPECT_TRUE(s->marks_lost);
  EXPECT_EQ(MARK_BLOCKED, s->marks.m[0].wm.mark);
  depFree(s);
}

TEST_F(Fx, AStoredSetThatNoLongerVerifiesIsCorrupt) {
  Record r = rec();
  r.set_sig[3] ^= 1;   // a frame with a valid CRC around a set the stored key did not sign
  auto a = frame(r, 1);
  DepState* s = nullptr;
  depLoad(of(a), Copy{ nullptr, 0 }, &s);
  ASSERT_NE(nullptr, s);
  EXPECT_EQ(LS_CORRUPT, s->state);
  std::string j = status(s);
  EXPECT_NE(std::string::npos, j.find("\"state\":\"corrupt\""));
  EXPECT_EQ(std::string::npos, j.find("deployment_id"));   // nothing unreadable is reported
  depFree(s);
  // The other copy intact: it wins.
  auto good = frame(rec(), 1);
  depLoad(of(a), of(good), &s);
  ASSERT_EQ(LS_OK, s->state);
  EXPECT_EQ(1, s->slot);
  depFree(s);
}

// The local unlock secret of a record that is corrupt only because its set no longer verifies stays usable, so the cable's
// unlock can still recover the device in Hardened (AUTHORITY.md sections 10 and 11); one that fails its frame check
// yields nothing, and a healthy record keeps no salvage.
TEST_F(Fx, ACorruptRecordKeepsTheUnlockSecretOfItsNewestIntactFrameOnly) {
  Record older = rec(1), newer = rec(2);
  older.has_unlock = newer.has_unlock = true;
  memset(older.unlock_secret, 0x11, UNLOCK_LEN);
  memset(newer.unlock_secret, 0x22, UNLOCK_LEN);
  older.set_sig[3] ^= 1;
  newer.set_sig[3] ^= 1;
  auto a = frame(newer, 2), b = frame(older, 1);   // the newer one in the first slot: order is not generation
  DepState* s = nullptr;
  depLoad(of(a), of(b), &s);
  ASSERT_NE(nullptr, s);
  ASSERT_EQ(LS_CORRUPT, s->state);
  ASSERT_TRUE(s->has_salvage);
  for (int i = 0; i < UNLOCK_LEN; i++) ASSERT_EQ(0x22, s->salvage[i]) << i;
  depFree(s);
  auto older_frame = frame(older, 1);
  std::vector<uint8_t> junk(older_frame.begin(), older_frame.end());
  junk[20] ^= 0xff;   // fails its CRC: nothing in it is trusted
  depLoad(of(junk), Copy{ nullptr, 0 }, &s);
  ASSERT_EQ(LS_CORRUPT, s->state);
  EXPECT_FALSE(s->has_salvage);
  depFree(s);
  Record none = rec();
  none.set_sig[3] ^= 1;   // corrupt, but it never had a secret
  auto c = frame(none, 1);
  depLoad(of(c), Copy{ nullptr, 0 }, &s);
  EXPECT_FALSE(s->has_salvage);
  depFree(s);
  Record ok = rec();
  ok.has_unlock = true;
  memset(ok.unlock_secret, 0x33, UNLOCK_LEN);
  auto d = frame(ok, 1);
  depLoad(of(d), Copy{ nullptr, 0 }, &s);
  ASSERT_EQ(LS_OK, s->state);
  EXPECT_FALSE(s->has_salvage) << "a healthy record's secret is the record's own";
  depFree(s);
}

// A newer copy whose stored set does not verify must lose to the older intact one, even when it is checked right
// after a good copy (whose parsed set must not stand in for its own).
TEST_F(Fx, NewerCopyWithABadSetLosesToTheOlderIntactOne) {
  Record bad = rec(2);
  bad.set_sig[0] ^= 1;
  auto a = frame(rec(1), 1), b = frame(bad, 2);
  DepState* s = nullptr;
  depLoad(of(a), of(b), &s);
  ASSERT_NE(nullptr, s);
  ASSERT_EQ(LS_OK, s->state);
  EXPECT_EQ(0, s->slot);
  EXPECT_EQ(1u, s->rec.provision_revision);
  depFree(s);
}

TEST_F(Fx, RevisionMismatchBetweenRecordAndSetIsCorrupt) {
  Record r = rec();
  r.authority_revision = 5;
  auto a = frame(r, 1);
  DepState* s = nullptr;
  depLoad(of(a), Copy{ nullptr, 0 }, &s);
  ASSERT_NE(nullptr, s);
  EXPECT_EQ(LS_CORRUPT, s->state);
  depFree(s);
}

TEST_F(Fx, GarbageIsCorruptNotAbsent) {
  std::vector<uint8_t> junk(40, 0xAB);
  DepState* s = nullptr;
  depLoad(of(junk), Copy{ nullptr, 0 }, &s);
  ASSERT_NE(nullptr, s);
  EXPECT_EQ(LS_CORRUPT, s->state);
  depFree(s);
}

// The newer copy damaged, the older intact: the older one loads, and the fallback is flagged (its replay state may
// be behind what the device had accepted).
TEST_F(Fx, FallingBackToTheOlderCopyIsFlagged) {
  auto a = frame(rec(1), 1);
  std::vector<uint8_t> junk(40, 0xAB);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), of(junk), &s));
  EXPECT_TRUE(s->other_damaged);
  EXPECT_NE(std::string::npos, status(s).find("\"fallback\":true"));   // reported, so a manager raises its sequence
  depFree(s);
  auto b = frame(rec(2), 2);
  ASSERT_EQ(LS_OK, depLoad(of(a), of(b), &s));
  EXPECT_FALSE(s->other_damaged);
  depFree(s);
  ASSERT_EQ(LS_OK, depLoad(of(a), Copy{ nullptr, 0 }, &s));
  EXPECT_FALSE(s->other_damaged);   // an absent copy is not a damaged one
  depFree(s);
}

TEST_F(Fx, ALoneCopyLoadsFromEitherSlot) {
  auto a = frame(rec(3), 0);   // generation 0 is a generation like any other
  const Copy none = { nullptr, 0 };
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), none, &s));
  EXPECT_EQ(0, s->slot);
  EXPECT_EQ(3u, s->rec.provision_revision);
  depFree(s);
  ASSERT_EQ(LS_OK, depLoad(none, of(a), &s));
  EXPECT_EQ(1, s->slot);
  EXPECT_EQ(3u, s->rec.provision_revision);
  depFree(s);
}

TEST_F(Fx, TwoCopiesOfOneGenerationGiveTheFirst) {
  auto a = frame(rec(1), 5), b = frame(rec(2), 5);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), of(b), &s));
  EXPECT_EQ(0, s->slot);
  EXPECT_EQ(1u, s->rec.provision_revision);
  depFree(s);
}

TEST_F(Fx, ADamagedFirstCopyIsFlaggedToo) {
  auto b = frame(rec(1), 1);
  std::vector<uint8_t> junk(40, 0xAB);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(junk), of(b), &s));
  EXPECT_EQ(1, s->slot);
  EXPECT_TRUE(s->other_damaged);
  depFree(s);
}

// A copy exists and there is no memory to check it: corrupt, never absent, which would reopen a first provisioning.
TEST_F(Fx, NoMemoryIsCorruptNeverAbsent) {
  auto a = frame(rec(1), 1);
  for (int nth : {1, 2}) {
    DepState* s = (DepState*)1;
    g_fail_new = nth;
    const LoadState st = depLoad(of(a), Copy{ nullptr, 0 }, &s);
    g_fail_new = 0;
    EXPECT_EQ(LS_CORRUPT, st) << nth;
    EXPECT_EQ(nullptr, s) << nth;
  }
}

// Which copy's unlock secret a corrupt record keeps: the newest, wherever it is, and the first of two that tie.
TEST_F(Fx, TheSalvagedSecretIsTheNewestCopysWhereverItIs) {
  const auto corrupt = [&](uint8_t secret, uint32_t gen) {
    Record r = rec();
    r.has_unlock = true;
    memset(r.unlock_secret, secret, UNLOCK_LEN);
    r.set_sig[3] ^= 1;
    return frame(r, gen);
  };
  const auto kept = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    DepState* s = nullptr;
    EXPECT_EQ(LS_CORRUPT, depLoad(of(a), of(b), &s));
    EXPECT_EQ(-1, s->slot) << "a corrupt record came from neither copy";
    const int k = s->has_salvage ? s->salvage[0] : -1;
    depFree(s);
    return k;
  };
  const std::vector<uint8_t> junk(40, 0xAB);
  EXPECT_EQ(0x22, kept(corrupt(0x11, 1), corrupt(0x22, 2)));
  EXPECT_EQ(0x22, kept(corrupt(0x22, 2), corrupt(0x11, 1)));
  EXPECT_EQ(0x11, kept(corrupt(0x11, 2), corrupt(0x22, 2)));
  EXPECT_EQ(0x11, kept(corrupt(0x11, 0), junk)) << "generation 0";
}

// The unlock secret is wiped from every state before its memory is given back, the one used while loading included.
TEST_F(Fx, NoFreedStateHoldsTheUnlockSecret) {
  Record r = rec();
  r.has_unlock = true;
  memset(r.unlock_secret, SECRET, UNLOCK_LEN);
  auto a = frame(r, 1);
  g_freed = g_leaked = 0;
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), Copy{ nullptr, 0 }, &s));
  ASSERT_EQ(SECRET, s->rec.unlock_secret[0]);
  EXPECT_EQ(1, g_freed);
  depFree(s);
  EXPECT_EQ(2, g_freed);
  EXPECT_EQ(0, g_leaked);
  depFree(nullptr);   // no Deployment: nothing to free
}

TEST_F(Fx, MarksAreLoadedForAnIntactRecordOnly) {
  auto m = marksFrame(1, 1, 33, 4);
  depLoadMarks(nullptr, of(m), Copy{ nullptr, 0 });   // no state: nothing happens
  Record r = rec();
  r.set_sig[3] ^= 1;
  auto bad = frame(r, 1);
  DepState* s = nullptr;
  ASSERT_EQ(LS_CORRUPT, depLoad(of(bad), Copy{ nullptr, 0 }, &s));
  depLoadMarks(s, of(m), Copy{ nullptr, 0 });
  EXPECT_EQ(0u, s->marks_generation);
  EXPECT_FALSE(s->marks_dirty) << "nothing may be written back for a record that cannot be read";
  depFree(s);
}

TEST_F(Fx, LostMarksComeFromNoCopy) {
  auto a = frame(rec(1), 1);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), Copy{ nullptr, 0 }, &s));
  const std::vector<uint8_t> junk(20, 0x55);
  depLoadMarks(s, of(junk), of(junk));
  EXPECT_TRUE(s->marks_lost);
  EXPECT_FALSE(s->marks_fallback) << "neither is intact, so there is none to fall back to";
  EXPECT_EQ(-1, s->marks_slot);
  EXPECT_EQ(0u, s->marks_generation);
  depFree(s);
}

// When the marks must be written back: always after damage, and whenever the record's set changed them.
TEST_F(Fx, MarksAreWrittenBackAfterDamageAndAfterAChange) {
  auto a = frame(rec(1), 1);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), Copy{ nullptr, 0 }, &s));
  const std::vector<uint8_t> junk(40, 0xAB);
  auto blocked = marksFrame(1, 1, MARK_BLOCKED, 4);
  depLoadMarks(s, of(blocked), of(junk));
  EXPECT_TRUE(s->marks_dirty) << "the damaged copy is replaced even when nothing else changes";
  auto older = marksFrame(0, 0, 33, 4);   // the marks of a set before the record's
  depLoadMarks(s, of(older), Copy{ nullptr, 0 });
  EXPECT_FALSE(s->marks_lost || s->marks_fallback);
  EXPECT_TRUE(s->marks_dirty);
  EXPECT_EQ(0u, s->marks.m[0].wm.mark) << "admitted again since: its sequence starts over";
  depFree(s);
}

TEST_F(Fx, TheStatusObjectWhole) {
  auto a = frame(rec(2), 1);
  DepState* s = nullptr;
  ASSERT_EQ(LS_OK, depLoad(of(a), Copy{ nullptr, 0 }, &s));
  s->auth_rejections = 6;
  EXPECT_EQ(std::string("{\"deployment\":{\"contract_version\":1,\"deployment_id\":\"") + DEPLOYMENT_ID +
                "\",\"authority_epoch\":1,\"authority_revision\":1,\"provision_revision\":2,\"sync_key_generation\":4,"
                "\"posture\":\"normal\",\"fallback\":false,\"marks_fallback\":false,\"blocked_members\":0,"
                "\"auth_rejections\":6}}",
            status(s));
  depFree(s);
  // Corrupt with no state to read from (no memory while loading), and a caller that claims a record it does not hold.
  for (LoadState st : {LS_CORRUPT, LS_OK}) {
    char buf[256];
    Iface::JsonWriter w(buf, sizeof(buf));
    w.beginObject();
    depWriteStatus(w, st, nullptr, false);
    w.endObject();
    ASSERT_TRUE(w.ok());
    EXPECT_EQ("{\"deployment\":{\"contract_version\":1,\"state\":\"corrupt\",\"auth_rejections\":0}}", std::string(buf, w.size()));
  }
}

TEST(ProvisionedMarker, NoCopyAndTheMarkerPresentIsCorruptNeverAbsent) {
  EXPECT_EQ(LS_CORRUPT, withMarker(LS_ABSENT, MK_PRESENT)) << "both copies gone: first use must stay closed";
  EXPECT_EQ(LS_ABSENT, withMarker(LS_ABSENT, MK_ABSENT)) << "a device that was never provisioned";
  EXPECT_EQ(LS_ABSENT, withMarker(LS_ABSENT, MK_UNSUPPORTED)) << "nothing to check (the unsigned first provisioning is refused instead)";
  for (MarkerState m : {MK_ABSENT, MK_PRESENT, MK_UNSUPPORTED}) {
    EXPECT_EQ(LS_OK, withMarker(LS_OK, m));
    EXPECT_EQ(LS_CORRUPT, withMarker(LS_CORRUPT, m));
  }
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
