// The message packets' events in the debug ring (src/helpers/MsgEvents.h, docs/contract/DEBUG.md section 5): what each
// entry says, which packets leave one, the two allowances, and that the longest entry still fits.
#define ENABLE_MECON_IFACE 1   // only firmware with the device interface has them; the native environment sets it nowhere
#include <gtest/gtest.h>
#include <Arduino.h>
#include <string>
#include <vector>
#include "helpers/MsgEvents.cpp"

using namespace MsgEvents;

namespace {

mesh::Packet packet(uint8_t type, uint8_t route, uint8_t hops = 0, uint8_t seed = 1) {
  mesh::Packet p;
  p.header = route | (type << PH_TYPE_SHIFT);
  p.path_len = hops;
  p.payload_len = 20;
  for (int i = 0; i < 20; i++) p.payload[i] = (uint8_t)(seed * 7 + i);
  p._snr = -5 * 4;
  return p;
}
mesh::Packet dm(uint8_t hops = 0, uint8_t seed = 1) { return packet(PAYLOAD_TYPE_TXT_MSG, ROUTE_TYPE_FLOOD, hops, seed); }

std::string idHex(const mesh::Packet& p) {
  uint8_t h[MAX_HASH_SIZE];
  p.calculatePacketHash(h);
  char b[9];
  snprintf(b, sizeof(b), "%02x%02x%02x%02x", h[0], h[1], h[2], h[3]);
  return b;
}

// "ev {members}" of every entry, oldest first.
std::vector<std::string> ring() {
  std::vector<std::string> out;
  for (uint32_t q = Debug::oldest(); q < Debug::written(); q++) {
    const Debug::Entry* e = Debug::at(q);
    if (!e) { ADD_FAILURE() << "entry " << q << " does not hold"; continue; }
    EXPECT_STREQ(Debug::evDef(e->ev).sub, "msg");
    out.push_back(std::string(Debug::evDef(e->ev).ev) + " " + e->f + ((e->flags & Debug::F_CODE) ? ",\"skipped\":" + std::to_string(e->code) : "") + ((e->flags & Debug::F_CUT) ? " CUT" : ""));
  }
  return out;
}

void hear(mesh::Packet p, uint8_t outcome, bool is_here = false, float rssi = -80, bool ack = false) {
  Heard h(&p);
  if (is_here) here();
  if (ack) ackSent();
  p.header = 0xFF;   // what markDoNotRetransmit() does to the packet meanwhile
  p.path_len = 9;
  h.done(outcome, rssi);
}

class MsgEventsTest : public ::testing::Test {
protected:
  void SetUp() override {
    memset(&Debug::store(), 0, sizeof(Debug::Store));
    Debug::bootForTests(false);
    resetForTests();
    g_mock_millis = 1000;
  }
};

typedef std::vector<std::string> Lines;

}  // namespace

TEST_F(MsgEventsTest, ASentMessageItsAcknowledgementAndTheTripBetween) {
  const mesh::Packet p = dm();
  expect(&p, 0x11223344);
  sent(&p);
  acked(0x55667788);   // another message's
  g_mock_millis += 2345;
  acked(0x11223344);
  acked(0x11223344);   // the same one again
  EXPECT_EQ(ring(), (Lines{"tx \"id\":\"" + idHex(p) + "\",\"path\":\"flood\",\"hops\":0",
                           "ack \"id\":\"" + idHex(p) + "\",\"dir\":\"in\",\"ms\":2345"}));
}

TEST_F(MsgEventsTest, AnAcknowledgementCodeOfZeroMatchesNothing) {
  acked(0);
  EXPECT_TRUE(ring().empty());
}

TEST_F(MsgEventsTest, AMessageForThisNodeIsReceivedThenAcknowledged) {
  const mesh::Packet p = dm(2);
  hear(p, Iface::OUTCOME_FILTERED, true, -101, true);
  EXPECT_EQ(ring(), (Lines{"rx \"id\":\"" + idHex(p) + "\",\"path\":\"flood\",\"hops\":2,\"rssi\":-101,\"snr\":-5",
                           "ack \"id\":\"" + idHex(p) + "\",\"dir\":\"out\""}));
}

TEST_F(MsgEventsTest, AForwardIsMarkedWhenHeardAndWhenItGoesOut) {
  mesh::Packet p = packet(PAYLOAD_TYPE_TXT_MSG, ROUTE_TYPE_DIRECT, 2);
  hear(p, Iface::OUTCOME_FORWARDED);
  p.path_len = 1;
  passing(&p);   // as the Dispatcher does before it queues the packet
  sent(&p);
  EXPECT_EQ(ring(), (Lines{"rx \"id\":\"" + idHex(p) + "\",\"path\":\"direct\",\"hops\":2,\"fwd\":true,\"rssi\":-80,\"snr\":-5",
                           "tx \"id\":\"" + idHex(p) + "\",\"path\":\"direct\",\"hops\":1,\"fwd\":true"}));
}

TEST_F(MsgEventsTest, EveryDropSaysWhy) {
  const mesh::Packet p = packet(PAYLOAD_TYPE_GRP_TXT, ROUTE_TYPE_FLOOD, 1);
  const std::pair<uint8_t, const char*> W[] = {
    {Iface::OUTCOME_UNKNOWN, "other"}, {Iface::OUTCOME_DUPLICATE, "duplicate"}, {Iface::OUTCOME_NOT_NEXT_HOP, "not-next-hop"},
    {Iface::OUTCOME_FILTERED, "filtered"}, {Iface::OUTCOME_NO_ROUTE, "no-route"}, {200, "other"}};
  Lines want;
  for (const auto& w : W) {
    hear(p, w.first);
    g_mock_millis += PASSING.every_ms;
    want.push_back("drop \"id\":\"" + idHex(p) + "\",\"path\":\"channel\",\"hops\":1,\"why\":\"" + w.second + "\",\"rssi\":-80");
  }
  sent(&p, "airtime");
  want.push_back("drop \"id\":\"" + idHex(p) + "\",\"path\":\"channel\",\"hops\":1,\"why\":\"airtime\"");
  full(true);
  want.push_back("drop \"id\":null,\"why\":\"queue-full\"");
  EXPECT_EQ(ring(), want);
}

TEST_F(MsgEventsTest, AReceptionWhoseSignalIsNoLongerKnownSaysNull) {
  hear(dm(), 0, true, 0);
  hear(dm(), Iface::OUTCOME_DUPLICATE, false, 0);
  ASSERT_EQ(ring().size(), 2u);
  EXPECT_NE(ring()[0].find("\"rssi\":null,\"snr\":-5"), std::string::npos) << ring()[0];
  EXPECT_NE(ring()[1].find("\"why\":\"duplicate\",\"rssi\":null"), std::string::npos) << ring()[1];
}

TEST_F(MsgEventsTest, OnlyMessagePacketsLeaveAnEntry) {
  for (int t = 0; t < 16; t++) {
    const bool msg = t == PAYLOAD_TYPE_TXT_MSG || t == PAYLOAD_TYPE_GRP_TXT || t == PAYLOAD_TYPE_GRP_DATA;
    const mesh::Packet p = packet(t, ROUTE_TYPE_FLOOD);
    const uint32_t before = Debug::written();
    hear(p, 0, true);
    sent(&p);
    sent(&p, "radio");
    EXPECT_EQ(Debug::written() - before, msg ? 3u : 0u) << "payload type " << t;
    g_mock_millis += 100000;
  }
}

TEST_F(MsgEventsTest, PassingTrafficNeverTakesTheRoomOfThisNodesOwn) {
  for (int i = 0; i < 100; i++) { hear(dm(1, i), Iface::OUTCOME_FORWARDED); hear(dm(1, i), Iface::OUTCOME_DUPLICATE); }
  EXPECT_EQ(Debug::written(), PASSING.burst);
  for (int i = 0; i < 100; i++) hear(dm(0, i), 0, true);
  EXPECT_EQ(Debug::written(), (uint32_t)PASSING.burst + OWN.burst);
}

TEST_F(MsgEventsTest, FramesHeardWithNoFreePacketNeverTakeTheRoomOfThisNodesOwn) {
  for (int i = 0; i < 100; i++) full(false);
  EXPECT_EQ(Debug::written(), PASSING.burst / 2u);
  for (int i = 0; i < 100; i++) full(true);
  EXPECT_EQ(Debug::written(), PASSING.burst / 2u + OWN.burst);
}

TEST_F(MsgEventsTest, RepeatsHeardLeaveRoomForWhatIsSentOnNext) {
  for (int i = 0; i < 100; i++) hear(dm(1, i), Iface::OUTCOME_DUPLICATE);
  EXPECT_EQ(Debug::written(), PASSING.burst / 2u);
  hear(dm(1, 200), Iface::OUTCOME_FORWARDED);
  ASSERT_EQ(Debug::written(), PASSING.burst / 2u + 1);
  EXPECT_NE(ring().back().find("\"skipped\":96"), std::string::npos) << ring().back();
}

TEST_F(MsgEventsTest, AnAllowanceComesBackAtItsRateAndAQuietHourIsOneBurst) {
  for (int i = 0; i < 40; i++) hear(dm(0, i), 0, true);
  ASSERT_EQ(Debug::written(), OWN.burst);
  g_mock_millis += OWN.every_ms - 1000;   // the test starts at 1000 ms
  hear(dm(), 0, true);
  EXPECT_EQ(Debug::written(), OWN.burst + 1u);
  EXPECT_NE(ring().back().find("\"skipped\":28"), std::string::npos) << ring().back();
  hear(dm(), 0, true);
  EXPECT_EQ(Debug::written(), OWN.burst + 1u);
  g_mock_millis += 3600000;
  for (int i = 0; i < 40; i++) hear(dm(0, i), 0, true);
  EXPECT_EQ(Debug::written(), 2u * OWN.burst + 1);
}

TEST_F(MsgEventsTest, AMessageHeldForAirtimeIsToldOnceWithItsWaitThenSent) {
  mesh::Packet p = dm();
  held(&p, 42000);
  g_mock_millis += 42000;
  held(&p, 900);   // its wait ended with no room yet
  g_mock_millis += 900;
  sent(&p);
  const std::string id = "\"id\":\"" + idHex(p) + "\",\"path\":\"flood\",\"hops\":0";
  EXPECT_EQ(ring(), (Lines{"hold " + id + ",\"ms\":42000", "tx " + id}));
}

TEST_F(MsgEventsTest, APacketQueuedBehindAHeldOneSaysWhatIsLeftOfTheWait) {
  mesh::Packet p = dm(), q = dm(0, 2), late = dm(0, 3), after = dm(0, 4);
  held(&p, 30000);
  g_mock_millis += 10000;
  queued(&q, 500);
  queued(&late, 20000);   // not due before the wait ends
  ASSERT_EQ(ring().size(), 2u);
  EXPECT_NE(ring()[1].find("hold \"id\":\"" + idHex(q)), std::string::npos) << ring()[1];
  EXPECT_NE(ring()[1].find("\"ms\":20000"), std::string::npos) << ring()[1];
  held(&q, 5000);         // its turn, and no room: told already
  EXPECT_EQ(ring().size(), 2u);
  g_mock_millis += 6000;
  queued(&after, 0);      // the wait is over
  EXPECT_EQ(ring().size(), 2u);
}

TEST_F(MsgEventsTest, NothingIsHeldWhenNothingWaitsOrOnceSomethingWentOut) {
  mesh::Packet p = dm(), q = dm(0, 2);
  g_mock_millis = 0x90000000u;   // 28 days up: a wait of 0 must not look like one that has not ended
  queued(&q, 0);
  EXPECT_TRUE(ring().empty());
  held(&p, 30000);
  sent(&p);
  queued(&q, 0);
  EXPECT_EQ(ring().size(), 2u);
}

TEST_F(MsgEventsTest, OfTheOtherTypesOnlyThisNodesOwnHeldPacketsAreTold) {
  mesh::Packet login = packet(PAYLOAD_TYPE_ANON_REQ, ROUTE_TYPE_DIRECT, 1), req = packet(PAYLOAD_TYPE_REQ, ROUTE_TYPE_FLOOD, 0, 2),
               other = packet(PAYLOAD_TYPE_ANON_REQ, ROUTE_TYPE_DIRECT, 1, 3);
  passing(&other);
  held(&other, 1000);
  sent(&other);
  EXPECT_TRUE(ring().empty());
  held(&login, 1000);
  queued(&req, 0);
  sent(&login);
  const std::string id = "\"id\":\"" + idHex(login) + "\",\"path\":\"direct\",\"hops\":1,\"type\":7";
  EXPECT_EQ(ring(), (Lines{"hold " + id + ",\"ms\":1000",
                           "hold \"id\":\"" + idHex(req) + "\",\"path\":\"flood\",\"hops\":0,\"type\":0,\"ms\":1000", "tx " + id}));
}

TEST_F(MsgEventsTest, HeldForwardsLeaveRoomForWhatIsSentOnNext) {
  for (int i = 0; i < 100; i++) { mesh::Packet p = dm(1, i); passing(&p); held(&p, 1000); }
  EXPECT_EQ(Debug::written(), PASSING.burst / 2u);
}

TEST_F(MsgEventsTest, TheLongestEntriesFit) {
  mesh::Packet h = packet(PAYLOAD_TYPE_ANON_REQ, ROUTE_TYPE_DIRECT, 63);
  held(&h, 3600000);

  mesh::Packet p = packet(PAYLOAD_TYPE_GRP_TXT, ROUTE_TYPE_FLOOD, 63);
  p._snr = -128;
  hear(p, Iface::OUTCOME_FORWARDED, false, -140);
  hear(p, 0, true, -140);
  hear(p, Iface::OUTCOME_NOT_NEXT_HOP, false, -140);
  for (int i = 0; i < 1000; i++) hear(p, Iface::OUTCOME_NOT_NEXT_HOP, false, -140);
  g_mock_millis += 10 * PASSING.every_ms;
  hear(p, Iface::OUTCOME_FORWARDED, false, -140);
  EXPECT_NE(ring().back().find("\"snr\":-32,\"skipped\":99"), std::string::npos) << ring().back();
  char out[Debug::FORMAT_MAX];
  ASSERT_GT(Debug::format(out, sizeof(out), *Debug::at(Debug::written() - 1), true), 0);
  EXPECT_NE(strstr(out, "\"ev\":\"rx\",\"skipped\":99"), nullptr) << out;
  for (const std::string& s : ring()) EXPECT_EQ(s.find("CUT"), std::string::npos) << s;
  EXPECT_EQ(ring().size(), 7u);
}

TEST_F(MsgEventsTest, APacketReadFromABridgeKeepsNoMarksOfItsLastUse) {
  // a bridge takes a packet from the pool and reads the frame into it (RS232Bridge, ESPNowBridge): what that packet held
  // or sent on before must not follow it
  const mesh::Packet src = dm();
  uint8_t raw[MAX_TRANS_UNIT];
  const uint8_t len = src.writeTo(raw);
  mesh::Packet reused = packet(PAYLOAD_TYPE_ADVERT, ROUTE_TYPE_FLOOD);
  reused._marks = 0xFF;
  ASSERT_TRUE(reused.readFrom(raw, len));
  EXPECT_EQ(reused._marks, 0);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
