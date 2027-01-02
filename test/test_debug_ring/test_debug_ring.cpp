// The debug ring (src/helpers/DebugRing.h, docs/contract/DEBUG.md section 3): entries written in place and sealed, the
// ring's wrap, the boot before kept across a reset that leaves RAM alone and cleared by a power-on reset, a slot half
// written when the board reset, members that do not fit, and the JSON an entry becomes.
#include <gtest/gtest.h>
#include <string>
#include <string.h>
#include "helpers/BleEvents.h"
#include "helpers/DebugRing.h"
#include "helpers/EspResetName.h"

using namespace Debug;

namespace {

std::string fmt(const Entry& e, bool history = false) {
  char b[FORMAT_MAX];
  const int n = format(b, sizeof(b), e, history);
  EXPECT_GT(n, 0);
  return n > 0 ? std::string(b, (size_t)n) : std::string();
}

void writeDrops(unsigned count, int first_code = 1) {
  for (unsigned i = 0; i < count; i++) Rec(E_WIFI_DROP).num("profile", 0).code(first_code + (int)i).str("name", "other");
}

uint32_t g_clock = 0;
uint32_t testClock(void*) { return g_clock; }

class DebugRingTest : public ::testing::Test {
protected:
  void SetUp() override {
    memset(&store(), 0, sizeof(Store));
    clockFn() = nullptr;
    bootForTests(false);
  }
};

}  // namespace

TEST_F(DebugRingTest, AnEntryHoldsItsEventCodeAndMembers) {
  Rec(E_WIFI_DROP).num("profile", 2).code(202).str("name", "auth");
  ASSERT_EQ(written(), 1u);
  const Entry* e = at(0);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(fmt(*e), "{\"seq\":0,\"up_ms\":0,\"ts\":null,\"sub\":\"wifi\",\"ev\":\"drop\",\"code\":202,\"profile\":2,\"name\":\"auth\"}");
}

TEST_F(DebugRingTest, AnEventWithACodeTheCallerDidNotGiveSaysNull) {
  Rec(E_BOOT_RESET).str("name", "Software reset");
  EXPECT_NE(fmt(*at(0)).find("\"code\":null"), std::string::npos);
  Rec(E_WIFI_BACKOFF).unum("ms", 5000).str("why", "none-heard");
  EXPECT_EQ(fmt(*at(1)).find("\"code\""), std::string::npos);   // backoff carries no code
}

TEST_F(DebugRingTest, TheClockWhenSetAndHistoryWhenReplayed) {
  g_clock = 1767000000;
  clockFn() = testClock;
  Rec(E_WIFI_SCAN).unum("heard", 3);
  const std::string s = fmt(*at(0), true);
  EXPECT_NE(s.find("\"ts\":1767000000"), std::string::npos) << s;
  EXPECT_NE(s.find("\"history\":true"), std::string::npos) << s;
}

TEST_F(DebugRingTest, TheRingKeepsTheNewestCapacityEntries) {
  writeDrops(CAPACITY + 5);
  EXPECT_EQ(written(), CAPACITY + 5);
  EXPECT_EQ(oldest(), 5u);
  EXPECT_EQ(at(4), nullptr);                       // overwritten
  ASSERT_NE(at(5), nullptr);
  EXPECT_EQ(at(5)->code, 6);
  ASSERT_NE(at(CAPACITY + 4), nullptr);
  EXPECT_EQ(at(CAPACITY + 4)->code, (int)CAPACITY + 5);
  EXPECT_EQ(at(CAPACITY + 5), nullptr);            // not written yet
}

TEST_F(DebugRingTest, ASoftResetKeepsTheLastEntriesOfTheBootBefore) {
  writeDrops(BEFORE + 3, 100);
  bootForTests(true);   // a reset that leaves RAM as it was: the store is the same memory
  EXPECT_EQ(written(), 0u);
  ASSERT_EQ(beforeCount(), BEFORE);
  EXPECT_EQ(beforeAt(0)->code, 103);               // oldest first: the first three fell out
  EXPECT_EQ(beforeAt(BEFORE - 1)->code, 100 + (int)BEFORE + 2);
  EXPECT_EQ(beforeAt(BEFORE), nullptr);
  writeDrops(1, 7);                                 // this boot starts again from seq 0
  EXPECT_EQ(at(0)->code, 7);
  EXPECT_EQ(beforeCount(), BEFORE);
}

TEST_F(DebugRingTest, ABootWithFewerEntriesKeepsThemAll) {
  writeDrops(2, 50);
  bootForTests(true);
  ASSERT_EQ(beforeCount(), 2u);
  EXPECT_EQ(beforeAt(0)->code, 50);
  EXPECT_EQ(beforeAt(1)->code, 51);
}

TEST_F(DebugRingTest, APowerOnResetKeepsNothing) {
  writeDrops(4);
  bootForTests(false);
  EXPECT_EQ(beforeCount(), 0u);
  EXPECT_EQ(written(), 0u);
}

TEST_F(DebugRingTest, MemoryThisFirmwareNeverWroteKeepsNothing) {
  memset(&store(), 0xa5, sizeof(Store));   // RAM after a power cut, or another firmware's
  bootForTests(true);
  EXPECT_EQ(beforeCount(), 0u);
}

TEST_F(DebugRingTest, ASlotHalfWrittenWhenTheBoardResetIsNotShown) {
  writeDrops(3, 10);
  Entry& mid = store().cur[1];
  mid.f[0] = 'X';                                   // changed after its seal, as a reset mid-write leaves it
  EXPECT_EQ(at(1), nullptr);
  bootForTests(true);
  ASSERT_EQ(beforeCount(), 2u);
  EXPECT_EQ(beforeAt(0)->code, 10);
  EXPECT_EQ(beforeAt(1)->code, 12);
}

TEST_F(DebugRingTest, AWrappedRingKeepsItsNewestEntriesAcrossAReset) {
  writeDrops(CAPACITY + 5, 1000);                   // the ring wrapped: slot q % CAPACITY holds seq q only for the newest
  bootForTests(true);
  ASSERT_EQ(beforeCount(), BEFORE);
  EXPECT_EQ(beforeAt(0)->code, 1000 + (int)(CAPACITY + 5 - BEFORE));
  EXPECT_EQ(beforeAt(BEFORE - 1)->code, 1000 + (int)(CAPACITY + 4));
}

TEST_F(DebugRingTest, AStoreWithoutTheMagicKeepsNothingThoughItsEntriesHold) {
  writeDrops(3, 10);
  store().magic ^= 1;                               // every entry still seals, only the store's mark is wrong
  bootForTests(true);
  EXPECT_EQ(beforeCount(), 0u);
}

TEST_F(DebugRingTest, AnEntrySealedUnderAnotherSeqIsNotShownOrKept) {
  writeDrops(3, 10);
  Entry& mid = store().cur[1];
  mid.seq = 1 + CAPACITY;                           // sealed whole, but for another turn of the ring
  mid.check = checkOf(mid);
  EXPECT_EQ(at(1), nullptr);
  bootForTests(true);
  ASSERT_EQ(beforeCount(), 2u);
  EXPECT_EQ(beforeAt(0)->code, 10);
  EXPECT_EQ(beforeAt(1)->code, 12);
}

TEST(DebugResetReasons, TheReasonsOfEspIdf5HaveNames) {
  EXPECT_STREQ("USB peripheral reset", espLateResetName(11));   // a reset over the board's own USB port
  EXPECT_STREQ("JTAG reset", espLateResetName(12));
  EXPECT_STREQ("eFuse error reset", espLateResetName(13));
  EXPECT_STREQ("Power glitch reset", espLateResetName(14));
  EXPECT_STREQ("CPU lockup reset", espLateResetName(15));
  EXPECT_EQ(nullptr, espLateResetName(10));   // ESP32Board.h names the earlier ones
  EXPECT_EQ(nullptr, espLateResetName(16));
}

TEST(DebugResetReasons, OnlyTheResetsKnownToLeaveRamAloneKeepIt) {
  // ESP32 esp_reset_reason_t: 0 unknown, 1 power-on, 2 reset pin, 3 software, 4 panic, 5-7 watchdogs, 8 deep sleep,
  // 9 brownout, 10 SDIO; anything later is unknown here
  const bool esp[] = {false, false, false, true, true, true, true, true, false, false, false, false, false};
  for (int r = 0; r < (int)(sizeof(esp) / sizeof(esp[0])); r++) EXPECT_EQ(espResetKeepsRam(r), esp[r]) << "reason " << r;
  // nRF52 RESETREAS: bit 0 pin, 1 watchdog, 2 soft reset, 3 lockup, 16 System OFF wake, 17 LPCOMP, 18 debug, 19 NFC
  EXPECT_FALSE(nrfResetKeepsRam(0));                // power-on or a supply dip
  for (int b = 0; b < 4; b++) EXPECT_TRUE(nrfResetKeepsRam(1u << b)) << "bit " << b;
  EXPECT_TRUE(nrfResetKeepsRam(0x6));               // watchdog and soft reset together
  for (int b = 16; b < 20; b++) EXPECT_FALSE(nrfResetKeepsRam(1u << b)) << "bit " << b;
  EXPECT_FALSE(nrfResetKeepsRam((1u << 16) | 4));   // a System OFF wake beside a soft reset
}

TEST_F(DebugRingTest, AMemberThatDoesNotFitIsLeftOutAndTheEntrySaysCut) {
  std::string longv(50, 'a');
  Rec(E_WIFI_JOIN).num("profile", 1).str("ssid", longv.c_str()).str("bssid", "aa:bb:cc:dd:ee:ff");
  const std::string s = fmt(*at(0));
  EXPECT_NE(s.find("\"ssid\":\"" + longv + "\""), std::string::npos) << s;
  EXPECT_EQ(s.find("bssid"), std::string::npos) << s;
  EXPECT_NE(s.find("\"cut\":true"), std::string::npos) << s;
}

TEST_F(DebugRingTest, AStringIsEscaped) {
  Rec(E_WIFI_JOIN).str("ssid", "a\"b\\c\x01");
  EXPECT_NE(fmt(*at(0)).find("\"ssid\":\"a\\\"b\\\\c\\u0001\""), std::string::npos) << fmt(*at(0));
}

TEST_F(DebugRingTest, AListKeepsWhatFitsAndMarksTheEntryCut) {
  char buf[48];
  List l(buf, sizeof(buf));
  EXPECT_STREQ(l.str(), "[]");
  EXPECT_TRUE(l.add("{\"profile\":0,\"rssi\":-61}"));
  EXPECT_FALSE(l.add("{\"profile\":1,\"rssi\":-70,\"channel\":11}"));
  EXPECT_STREQ(l.str(), "[{\"profile\":0,\"rssi\":-61}]");
  Rec(E_WIFI_SCAN).unum("heard", 5).list("profiles", l);
  const std::string s = fmt(*at(0));
  EXPECT_NE(s.find("\"profiles\":[{\"profile\":0,\"rssi\":-61}]"), std::string::npos) << s;
  EXPECT_NE(s.find("\"cut\":true"), std::string::npos) << s;
}

TEST_F(DebugRingTest, TheWidestEntryFormats) {
  {
    Rec r(E_WIFI_DROP);
    r.code(-2147483647 - 1);
    for (int i = 0; i < 20; i++) r.unum("k", 4294967295u);
  }
  Entry& e = store().cur[0];
  e.seq = 4294967295u;
  e.up_ms = 4294967295u;
  e.ts = 4294967295u;
  e.check = checkOf(e);
  char b[FORMAT_MAX];
  const int n = format(b, sizeof(b), e, true);
  ASSERT_GT(n, 0);
  const std::string out(b, (size_t)n);
  EXPECT_NE(out.find("\"code\":-2147483648,"), std::string::npos) << out;   // the whole code, not cut
  EXPECT_EQ(out.back(), '}') << out;
}

TEST_F(DebugRingTest, ASixCharacterCodeIsWhole) {
  Rec(E_WIFI_DROP).code(-32640);
  EXPECT_NE(fmt(*at(0)).find("\"code\":-32640}"), std::string::npos) << fmt(*at(0));
}

// ---- the BLE stack's notes (src/helpers/BleEvents.h)

namespace {
class BleEventsTest : public DebugRingTest {
protected:
  void SetUp() override {
    DebugRingTest::SetUp();
    BleEvents::drain(_now = 1000000);   // whatever an earlier test left, and a full allowance
    BleEvents::state().skipped = 0;
    BleEvents::state().lost_told = BleEvents::state().lost.load();
    BleEvents::state().tokens = BleEvents::RATE_BURST;
    bootForTests(false);
  }
  uint32_t _now = 0;
};
}  // namespace

TEST_F(BleEventsTest, NothingReachesTheRingBeforeTheLoopDrains) {
  BleEvents::note(BleEvents::CONNECT);
  EXPECT_EQ(written(), 0u);
  BleEvents::drain(_now);
  ASSERT_EQ(written(), 1u);
  EXPECT_EQ(fmt(*at(0)), "{\"seq\":0,\"up_ms\":0,\"ts\":null,\"sub\":\"ble\",\"ev\":\"connect\"}");
  BleEvents::drain(_now);
  EXPECT_EQ(written(), 1u);   // each once
}

TEST_F(BleEventsTest, APairingAndItsEndInTheirOrderWithTheRawCodes) {
  BleEvents::note(BleEvents::CONNECT);
  BleEvents::noteCode(BleEvents::AUTH_FAILED, BleEvents::nimbleWhy(0x504), 0x504);
  BleEvents::noteCode(BleEvents::DISCONNECT, BleEvents::nimbleWhy(0x216), 0x216);
  BleEvents::note(BleEvents::AUTHENTICATED);
  BleEvents::drain(_now);
  ASSERT_EQ(written(), 4u);
  EXPECT_NE(fmt(*at(1)).find("\"ev\":\"auth-failed\",\"code\":1284,\"name\":\"pin\"}"), std::string::npos) << fmt(*at(1));
  EXPECT_NE(fmt(*at(2)).find("\"ev\":\"disconnect\",\"code\":534,\"name\":\"local\"}"), std::string::npos) << fmt(*at(2));
  EXPECT_NE(fmt(*at(3)).find("\"ev\":\"authenticated\"}"), std::string::npos) << fmt(*at(3));
}

TEST_F(BleEventsTest, NotesThatFindNoRoomAreCounted) {
  for (int i = 0; i < BleEvents::SLOTS + 3; i++) BleEvents::note(BleEvents::CONNECT);
  BleEvents::drain(_now);
  ASSERT_EQ(written(), (uint32_t)BleEvents::SLOTS);
  EXPECT_NE(fmt(*at(0)).find("\"skipped\":3}"), std::string::npos) << fmt(*at(0));
  EXPECT_EQ(fmt(*at(1)).find("skipped"), std::string::npos) << fmt(*at(1));   // told once
}

TEST_F(BleEventsTest, AFloodIsHeldToTheRateAndTheNextEventSaysHowManyWereLeftOut) {
  for (int i = 0; i < 40; i++) { BleEvents::note(BleEvents::CONNECT); BleEvents::drain(_now); }
  EXPECT_EQ(written(), BleEvents::RATE_BURST);
  BleEvents::note(BleEvents::DISCONNECT, BleEvents::W_PEER);
  BleEvents::drain(_now + BleEvents::RATE_MS);
  ASSERT_EQ(written(), BleEvents::RATE_BURST + 1);
  const std::string s = fmt(*at(BleEvents::RATE_BURST));
  EXPECT_NE(s.find("\"name\":\"peer\",\"skipped\":28}"), std::string::npos) << s;
  for (int i = 0; i < 40; i++) { BleEvents::note(BleEvents::CONNECT); BleEvents::drain(_now + 100 * BleEvents::RATE_MS); }
  EXPECT_EQ(written(), 2 * BleEvents::RATE_BURST + 1);   // a long quiet gives one burst, not a hundred
}

TEST(BleReasons, EachStacksCodesByTheirMeaning) {
  using namespace BleEvents;
  EXPECT_EQ(hciWhy(0x08), W_TIMEOUT);
  EXPECT_EQ(hciWhy(0x13), W_PEER);
  EXPECT_EQ(hciWhy(0x16), W_LOCAL);
  EXPECT_EQ(hciWhy(0x06), W_KEY_MISSING);
  EXPECT_EQ(hciWhy(0x3e), W_OTHER);
  // NimBLE: the base names the layer, so 0x04 is a wrong PIN only from a Security Manager
  EXPECT_EQ(nimbleWhy(0x404), W_PIN);
  EXPECT_EQ(nimbleWhy(0x504), W_PIN);
  EXPECT_EQ(nimbleWhy(0x204), W_OTHER);
  EXPECT_EQ(nimbleWhy(0x213), W_PEER);
  EXPECT_EQ(nimbleWhy(0x206), W_KEY_MISSING);
  EXPECT_EQ(nimbleWhy(13), W_TIMEOUT);
  EXPECT_EQ(nimbleWhy(7), W_OTHER);
  // the SoftDevice: BLE_GAP_SEC_STATUS_*
  EXPECT_EQ(nrfWhy(0x01), W_TIMEOUT);
  EXPECT_EQ(nrfWhy(0x84), W_PIN);
  EXPECT_EQ(nrfWhy(0x81), W_PIN);
  EXPECT_EQ(nrfWhy(0x85), W_OTHER);
  EXPECT_EQ(nrfWhy(0x02), W_OTHER);
  EXPECT_EQ(whyName(W_NONE), nullptr);
  EXPECT_STREQ(whyName(W_COUNT), "other");
}

TEST_F(DebugRingTest, TheLongestUpdateFailureFitsItsEntry) {
  // a signed job's id at its longest (Job::ID_CAP) and the longest reason an update gives (UpdService.cpp, 27 characters kept)
  Rec(E_UPDATE_FAILED).str("job", std::string(32, 'j').c_str()).str("why", "download-connect");
  EXPECT_EQ(fmt(*at(0)).find("cut"), std::string::npos) << fmt(*at(0));
  EXPECT_NE(fmt(*at(0)).find("download-connect"), std::string::npos) << fmt(*at(0));
}

TEST_F(DebugRingTest, TheNumbersOfTheEventsBeforeAreKept) {
  // the boot before may have run the last release: a new event goes at the end of the enum
  EXPECT_EQ((int)E_BOOT_RESET, 0);
  EXPECT_EQ((int)E_WIFI_BACKOFF, 5);
  EXPECT_STREQ(evDef(E_WIFI_BACKOFF).ev, "backoff");
  EXPECT_EQ((int)E_BLE_CONNECT, 6);
  EXPECT_EQ((int)E_UPDATE_FAILED, 22);
  EXPECT_STREQ(evDef(E_UPDATE_FAILED).sub, "update");
  EXPECT_STREQ(evDef(E_UPDATE_FAILED).ev, "failed");
  EXPECT_EQ((int)E_MSG_TX, 23);
  EXPECT_STREQ(evDef(E_MSG_TX).ev, "tx");
  EXPECT_STREQ(evDef(E_MSG_DROP).sub, "msg");
  EXPECT_STREQ(evDef(E_MSG_DROP).ev, "drop");
  EXPECT_STREQ(evDef(E_MQTT_DROP).ev, "drop");
  EXPECT_STREQ(evDef(E_CONFIG_WRITE).sub, "config");
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
