#include <gtest/gtest.h>
#include <string>
#include <vector>
#include "helpers/iface/LoraLink.h"

using namespace Iface;

static const uint8_t KEY_A[32] = {1}, KEY_B[32] = {2}, KEY_C[32] = {3}, SECRET[32] = {9};
static const uint8_t NO_PATH[1] = {0};

static std::vector<uint8_t> frame(uint8_t xid, uint8_t idx, uint8_t cnt, size_t len, uint8_t fill = 'x') {
  std::vector<uint8_t> f = {LORA_MARKER, xid, idx, cnt};
  f.insert(f.end(), len, fill);
  return f;
}

static LoraLink::Feed feed(LoraLink& l, const uint8_t* key, const std::vector<uint8_t>& f, uint32_t now = 1000, uint8_t path_len = 0) {
  return l.feed(key, SECRET, NO_PATH, path_len, f.data(), f.size(), LORA_REQ_PAYLOAD, now);
}

struct Sent { std::vector<std::vector<uint8_t>> frames; std::vector<bool> flood; bool refuse = false; };
static bool sendTo(void* u, const LoraLink::Peer&, const uint8_t* f, size_t n, bool flood_ok) {
  Sent* s = static_cast<Sent*>(u);
  if (s->refuse) return false;
  s->frames.emplace_back(f, f + n);
  s->flood.push_back(flood_ok);
  return true;
}

TEST(LoraLink, AMessageInOrderOrNotCompletesOnce) {
  LoraLink l;
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(7, 1, 2, 5, 'b')));
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(7, 1, 2, 5, 'b'))) << "heard twice costs nothing";
  EXPECT_EQ(nullptr, l.nextComplete());
  EXPECT_EQ(LoraLink::F_COMPLETE, feed(l, KEY_A, frame(7, 0, 2, LORA_REQ_PAYLOAD, 'a')));
  LoraLink::Peer* p = l.nextComplete();
  ASSERT_NE(nullptr, p);
  EXPECT_EQ(LORA_REQ_PAYLOAD + 5, LoraLink::messageLen(*p));
  EXPECT_EQ('a', LoraLink::message(*p)[0]);
  EXPECT_EQ('b', LoraLink::message(*p)[LORA_REQ_PAYLOAD]);
  EXPECT_EQ(0, LoraLink::message(*p)[LORA_REQ_PAYLOAD + 5]);
  l.release(*p);
  EXPECT_EQ(nullptr, l.nextComplete());
}

// A manager's link (#539): a reply still missing frames at its deadline is counted and freed, with which frames came; and
// the manager answers nothing, since parts-missing is the target's answer to a request.
TEST(LoraLink, AReplyMissingAFrameExpiresCountedWithItsFrames) {
  LoraLink l;
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(5, 0, 3, LORA_REQ_PAYLOAD), 1000));
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(5, 2, 3, 4), 1000));
  l.expireReplies(1000 + LORA_REASSEMBLY_MS - 1);
  EXPECT_EQ(0u, l.counts().incomplete) << "not before its deadline";
  EXPECT_FALSE(l.lastIncomplete().any);
  l.expireReplies(1000 + LORA_REASSEMBLY_MS);
  EXPECT_EQ(1u, l.counts().incomplete);
  ASSERT_TRUE(l.lastIncomplete().any);
  EXPECT_EQ(5, l.lastIncomplete().xid);
  EXPECT_EQ(3, l.lastIncomplete().count);
  EXPECT_EQ(0x5, l.lastIncomplete().have) << "frames 0 and 2 came; 1 was lost";
  Sent s;
  l.tick(1000 + LORA_REASSEMBLY_MS + 1, sendTo, &s);
  EXPECT_TRUE(s.frames.empty()) << "a manager sends no parts-missing";
  EXPECT_EQ(LoraLink::F_COMPLETE, feed(l, KEY_A, frame(6, 0, 1, 4), 2000 + LORA_REASSEMBLY_MS))
      << "freed: the next reply starts afresh";
}

TEST(LoraLink, TheBlockPaddingOfTheDatagramIsNotMessage) {
  LoraLink l;
  std::vector<uint8_t> first = frame(7, 0, 2, LORA_REQ_PAYLOAD, 'a');
  first.insert(first.end(), 8, 0);   // a full frame, padded up to a block
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, first));
  std::vector<uint8_t> last = frame(7, 1, 2, 5, 'b');
  last.insert(last.end(), 11, 0);
  EXPECT_EQ(LoraLink::F_COMPLETE, feed(l, KEY_A, last));
  LoraLink::Peer* p = l.nextComplete();
  ASSERT_NE(nullptr, p);
  EXPECT_EQ(LORA_REQ_PAYLOAD + 5, LoraLink::messageLen(*p));
  std::vector<uint8_t> empty = frame(8, 0, 1, 0);
  empty.insert(empty.end(), 16, 0);
  LoraLink m;
  EXPECT_EQ(LoraLink::F_IGNORED, feed(m, KEY_B, empty)) << "only padding";
}

TEST(LoraLink, AReplyUpToTheBoundCompletesThoughItsFullFramesWouldPassIt) {
  // 7 reply frames are 1,050 bytes when all are full, past LORA_MSG_MAX; a message of 968 in 7 is within it (#457)
  const size_t last = 968 - 6 * LORA_REPLY_PAYLOAD;
  auto rfeed = [](LoraLink& l, const std::vector<uint8_t>& f) {
    return l.feed(KEY_A, SECRET, NO_PATH, 0, f.data(), f.size(), LORA_REPLY_PAYLOAD, 1000);
  };
  LoraLink l;
  for (uint8_t i = 0; i < 6; i++) EXPECT_EQ(LoraLink::F_PARTIAL, rfeed(l, frame(4, i, 7, LORA_REPLY_PAYLOAD))) << (int)i;
  EXPECT_EQ(LoraLink::F_COMPLETE, rfeed(l, frame(4, 6, 7, last)));
  EXPECT_EQ(968u, LoraLink::messageLen(*l.nextComplete()));
  LoraLink m;   // the last frame first: the others follow it in
  EXPECT_EQ(LoraLink::F_PARTIAL, rfeed(m, frame(5, 6, 7, last)));
  for (uint8_t i = 0; i < 5; i++) EXPECT_EQ(LoraLink::F_PARTIAL, rfeed(m, frame(5, i, 7, LORA_REPLY_PAYLOAD))) << (int)i;
  EXPECT_EQ(LoraLink::F_COMPLETE, rfeed(m, frame(5, 5, 7, LORA_REPLY_PAYLOAD)));
  LoraLink o;   // one byte past the bound, known at the last frame
  EXPECT_EQ(LoraLink::F_IGNORED, rfeed(o, frame(6, 6, 7, LORA_MSG_MAX - 6 * LORA_REPLY_PAYLOAD + 1)));
  EXPECT_EQ(LoraLink::F_PARTIAL, rfeed(o, frame(6, 6, 7, LORA_MSG_MAX - 6 * LORA_REPLY_PAYLOAD)));
  LoraLink q;   // 8 frames cannot be within it, whatever the last holds
  EXPECT_EQ(LoraLink::F_IGNORED, rfeed(q, frame(7, 0, 8, LORA_REPLY_PAYLOAD)));
}

TEST(LoraLink, BadFramesAreDroppedBeforeAnythingIsReserved) {
  LoraLink l;
  EXPECT_EQ(LoraLink::F_IGNORED, feed(l, KEY_A, frame(1, 0, 0, 5))) << "no frames";
  EXPECT_EQ(LoraLink::F_IGNORED, feed(l, KEY_A, frame(1, 0, 9, LORA_REQ_PAYLOAD))) << "over 8 frames";
  EXPECT_EQ(LoraLink::F_IGNORED, feed(l, KEY_A, frame(1, 2, 2, 5))) << "index at the count";
  EXPECT_EQ(LoraLink::F_IGNORED, feed(l, KEY_A, frame(1, 0, 2, 5))) << "a short frame that is not the last";
  EXPECT_EQ(LoraLink::F_IGNORED, feed(l, KEY_A, frame(1, 0, 1, LORA_REQ_PAYLOAD + 1))) << "over one frame's size";
  std::vector<uint8_t> over = frame(1, 7, 8, LORA_REPLY_PAYLOAD);
  EXPECT_EQ(LoraLink::F_IGNORED, l.feed(KEY_A, SECRET, NO_PATH, 0, over.data(), over.size(), LORA_REPLY_PAYLOAD, 1000)) << "over the message bound";
  std::vector<uint8_t> other = frame(1, 0, 1, 5);
  other[0] = 0x01;
  EXPECT_EQ(LoraLink::F_IGNORED, feed(l, KEY_A, other)) << "a native typed request is not a frame";
  EXPECT_EQ(6u, l.counts().dropped_bad);
  EXPECT_EQ(0u, l.counts().frames);
}

TEST(LoraLink, TwoMessagesAreNeverCombined) {
  LoraLink l;
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(1, 0, 2, LORA_REQ_PAYLOAD, 'a')));
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(2, 1, 2, 5, 'b'))) << "another xid discards the first";
  EXPECT_EQ(nullptr, l.nextComplete());
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(2, 1, 3, LORA_REQ_PAYLOAD, 'c'))) << "another count too";
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(2, 0, 3, LORA_REQ_PAYLOAD, 'd')));
  EXPECT_EQ(LoraLink::F_COMPLETE, feed(l, KEY_A, frame(2, 2, 3, 1, 'e')));
  LoraLink::Peer* p = l.nextComplete();
  ASSERT_NE(nullptr, p);
  EXPECT_EQ('d', LoraLink::message(*p)[0]);
  EXPECT_EQ('c', LoraLink::message(*p)[LORA_REQ_PAYLOAD]);
}

TEST(LoraLink, AThirdPeerEvictsTheOldest) {
  LoraLink l;
  feed(l, KEY_A, frame(1, 0, 2, LORA_REQ_PAYLOAD), 100);
  feed(l, KEY_B, frame(1, 0, 2, LORA_REQ_PAYLOAD), 200);
  feed(l, KEY_C, frame(1, 0, 2, LORA_REQ_PAYLOAD), 300);
  EXPECT_EQ(1u, l.counts().evicted);
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(1, 1, 2, 5), 400)) << "A lost its first frame: it does not complete";
  EXPECT_EQ(LoraLink::F_COMPLETE, feed(l, KEY_C, frame(1, 1, 2, 5), 500));
}

TEST(LoraLink, AReplyIsCutIntoFramesOnePerGap) {
  LoraLink l;
  feed(l, KEY_A, frame(5, 0, 1, 10));
  LoraLink::Peer* p = l.nextComplete();
  std::string msg(LORA_REPLY_PAYLOAD + 10, 'r');
  ASSERT_TRUE(l.queueReply(*p, msg.data(), msg.size(), true, 1000));
  EXPECT_EQ(nullptr, l.nextComplete()) << "not again while its answer is going out";
  Sent s;
  l.tick(1000, sendTo, &s);
  ASSERT_EQ(1u, s.frames.size());
  EXPECT_EQ(0, memcmp(s.frames[0].data(), LORA_REPLY_MAGIC, 4));
  EXPECT_EQ(5, s.frames[0][4]);
  EXPECT_EQ(0, s.frames[0][5]);
  EXPECT_EQ(2, s.frames[0][6]);
  l.tick(1000 + LORA_FRAME_GAP_MS - 1, sendTo, &s);
  EXPECT_EQ(1u, s.frames.size()) << "the gap holds";
  l.tick(1000 + LORA_FRAME_GAP_MS, sendTo, &s);
  ASSERT_EQ(2u, s.frames.size());
  EXPECT_EQ(LORA_REPLY_HDR + 10, s.frames[1].size());
  EXPECT_TRUE(s.flood[1]);
}

// Issue #689: the same answer under the same xid to the same peer would be the same packet, dropped as already seen by every
// radio that carried the first. A repeat carries a trailer that changes every frame; the first send is unchanged.
static std::vector<std::vector<uint8_t>> sendAll(LoraLink& l, const uint8_t* key, uint8_t xid, const std::string& msg, uint32_t* now) {
  feed(l, key, frame(xid, 0, 1, 10), *now, 0);
  LoraLink::Peer* p = l.nextComplete();
  EXPECT_NE(nullptr, p);
  if (!p) return {};
  EXPECT_TRUE(l.queueReply(*p, msg.data(), msg.size(), true, *now));
  l.release(*p);
  Sent s;
  for (int i = 0; i < 16; i++) { l.tick(*now, sendTo, &s); *now += LORA_FRAME_GAP_MS; }
  return s.frames;
}

static std::string received(const std::vector<std::vector<uint8_t>>& frames) {
  LoraLink r;
  LoraLink::Feed last = LoraLink::F_IGNORED;
  for (const auto& f : frames) {
    std::vector<uint8_t> g(f.begin() + 3, f.end());   // as the Companion does: the three bytes before the xid become the marker
    g[0] = LORA_MARKER;
    g.insert(g.end(), (16 - g.size() % 16) % 16, 0);   // the datagram's block padding
    last = r.feed(KEY_B, SECRET, NO_PATH, 0, g.data(), g.size(), LORA_REPLY_PAYLOAD, 1000);
  }
  if (last != LoraLink::F_COMPLETE) return "<incomplete>";
  LoraLink::Peer* p = r.nextComplete();
  return std::string(LoraLink::message(*p), LoraLink::messageLen(*p));
}

TEST(LoraLink, ARepeatedReplyDiffersInEveryFrameAndReadsTheSame) {
  LoraLink l;
  uint32_t now = 1000;
  const std::string msg(LORA_REPLY_PAYLOAD + 40, 'r');
  auto first = sendAll(l, KEY_A, 5, msg, &now);
  ASSERT_EQ(2u, first.size());
  EXPECT_EQ(LORA_REPLY_HDR + LORA_REPLY_PAYLOAD, first[0].size()) << "a first send has no trailer";
  EXPECT_EQ(LORA_REPLY_HDR + 40, first[1].size());
  auto second = sendAll(l, KEY_A, 5, msg, &now);
  auto third = sendAll(l, KEY_A, 5, msg, &now);
  ASSERT_EQ(2u, second.size());
  ASSERT_EQ(2u, third.size());
  for (size_t i = 0; i < 2; i++) {
    EXPECT_NE(first[i], second[i]) << "frame " << i << " of a repeat is another packet";
    EXPECT_NE(second[i], third[i]) << "and so is the next repeat's";
  }
  EXPECT_EQ(LORA_REPLY_HDR + LORA_REPLY_PAYLOAD + 1, second[0].size());
  EXPECT_EQ(1, second[0].back());
  EXPECT_EQ(0, second[1][LORA_REPLY_HDR + 40]);
  EXPECT_EQ(2, third[1].back());
  EXPECT_EQ(msg, received(first));
  EXPECT_EQ(msg, received(second)) << "the receiver reads the same message";
  EXPECT_EQ(msg, received(third));
  // The same answer under another xid is a first send again.
  auto other = sendAll(l, KEY_A, 6, msg, &now);
  EXPECT_EQ(LORA_REPLY_HDR + LORA_REPLY_PAYLOAD, other[0].size());
}

TEST(LoraLink, AnotherAnswerUnderTheSameXidIsARepeatToo) {
  // Seen in the simulator: a stored answer sent again differed from the first only in its tail, so its first frame was the
  // same packet as before and was dropped, and the message never completed. The xid, not the bytes, makes it a repeat.
  LoraLink l;
  uint32_t now = 1000;
  const std::string head(LORA_REPLY_PAYLOAD, 'h');
  auto first = sendAll(l, KEY_A, 7, head + "tail-1", &now);
  auto again = sendAll(l, KEY_A, 7, head + "tail-2", &now);
  ASSERT_EQ(2u, again.size());
  EXPECT_NE(first[0], again[0]) << "the full first frame is another packet";
  EXPECT_EQ(LORA_REPLY_HDR + LORA_REPLY_PAYLOAD + 1, again[0].size());
  EXPECT_EQ(head + "tail-2", received(again));
  auto next = sendAll(l, KEY_A, 8, head + "tail-2", &now);
  EXPECT_EQ(LORA_REPLY_HDR + LORA_REPLY_PAYLOAD, next[0].size()) << "another xid: a first send";
}

TEST(LoraLink, AFullLastFrameOfARepeatStillReads) {
  LoraLink l;
  uint32_t now = 1000;
  const std::string msg(LORA_REPLY_PAYLOAD, 'f');
  auto first = sendAll(l, KEY_A, 9, msg, &now);
  auto again = sendAll(l, KEY_A, 9, msg, &now);
  ASSERT_EQ(1u, again.size());
  EXPECT_EQ(LORA_REPLY_HDR + LORA_REPLY_PAYLOAD + LORA_REPEAT_TRAILER, again[0].size());
  EXPECT_LE(again[0].size() + 2 + 15, 184u) << "within one datagram";
  EXPECT_NE(first[0], again[0]);
  EXPECT_EQ(msg, received(again));
}

TEST(LoraLink, UnverifiedAnswersNeedAKnownPathAndShareABudget) {
  LoraLink l;
  feed(l, KEY_A, frame(1, 0, 1, 5), 1000, LoraLink::PATH_UNKNOWN);
  LoraLink::Peer* p = l.nextComplete();
  EXPECT_FALSE(l.queueReply(*p, "x", 1, false, 1000)) << "no way back: never a flood";
  l.release(*p);
  int ok = 0;
  for (int i = 0; i < 10; i++) {
    feed(l, i % 2 ? KEY_A : KEY_B, frame((uint8_t)(i + 2), 0, 1, 5), 2000);
    p = l.nextComplete();
    ASSERT_NE(nullptr, p);
    if (l.queueReply(*p, "x", 1, false, 2000)) ok++;
    Sent s;
    l.tick(2000 + (uint32_t)i, sendTo, &s);
    l.release(*p);
  }
  EXPECT_EQ((int)LORA_UNVERIFIED_PER_MIN, ok) << "shared across peers, whatever the key";
  feed(l, KEY_A, frame(99, 0, 1, 5), 2000 + 15000);
  p = l.nextComplete();
  EXPECT_TRUE(l.queueReply(*p, "x", 1, false, 2000 + 15000)) << "one more after a quarter of a minute";
}

TEST(LoraLink, EveryStateEndsByItsDeadline) {
  LoraLink l;
  Sent s;
  feed(l, KEY_A, frame(3, 0, 2, LORA_REQ_PAYLOAD), 1000, 0);
  l.tick(1000 + LORA_REASSEMBLY_MS - 1, sendTo, &s);
  EXPECT_TRUE(s.frames.empty());
  l.tick(1000 + LORA_REASSEMBLY_MS, sendTo, &s);
  ASSERT_EQ(1u, s.frames.size()) << "parts-missing, with the xid and what arrived";
  std::string body(s.frames[0].begin() + LORA_REPLY_HDR, s.frames[0].end());
  EXPECT_NE(std::string::npos, body.find("\"error\":\"parts-missing\",\"xid\":3,\"have\":1"));
  EXPECT_EQ(3, s.frames[0][4]);
  EXPECT_EQ(LoraLink::F_PARTIAL, feed(l, KEY_A, frame(3, 1, 2, 5), 1000 + LORA_REASSEMBLY_MS + 1, 0)) << "starts again";

  LoraLink held;
  feed(held, KEY_A, frame(4, 0, 1, 5), 1000);
  LoraLink::Peer* p = held.nextComplete();
  std::string msg(10, 'r');
  ASSERT_TRUE(held.queueReply(*p, msg.data(), msg.size(), true, 1000));
  Sent no;
  no.refuse = true;
  held.tick(1000, sendTo, &no);
  EXPECT_EQ(0u, held.counts().dropped_deadline) << "held, not lost";
  held.tick(1000 + LORA_REPLY_MS, sendTo, &no);
  EXPECT_EQ(1u, held.counts().dropped_deadline) << "dropped at its deadline, and counted";
}

TEST(LoraLink, OnTheChannelOnlyAVerifiedResultIsAnswered) {
  LoraLink l;
  const uint8_t prefix[LORA_CH_PREFIX] = {1, 2, 3, 4, 5, 6, 7, 8};
  std::vector<uint8_t> f = frame(5, 0, 1, 10);
  ASSERT_EQ(LoraLink::F_COMPLETE, l.feedChannel(prefix, f.data(), f.size(), 1000));
  LoraLink::Peer* p = l.nextComplete();
  ASSERT_NE(nullptr, p);
  EXPECT_TRUE(p->channel);
  EXPECT_FALSE(l.queueReply(*p, "x", 1, false, 1000)) << "never an unverified answer, whatever the budget";
  std::string msg(LORA_CH_REPLY_PAYLOAD + 1, 'r');
  ASSERT_TRUE(l.queueReply(*p, msg.data(), msg.size(), true, 1000));
  l.release(*p);
  Sent s;
  l.tick(1000 + LORA_CH_SETTLE_MS - 1, sendTo, &s);
  EXPECT_TRUE(s.frames.empty()) << "a channel reply waits out the request's rebroadcasts (#578)";
  l.tick(1000 + LORA_CH_SETTLE_MS, sendTo, &s);
  ASSERT_EQ(1u, s.frames.size());
  EXPECT_EQ(LORA_REPLY_HDR + LORA_CH_REPLY_PAYLOAD, s.frames[0].size());
  EXPECT_EQ(2, s.frames[0][6]);

  LoraLink gap;
  std::vector<uint8_t> part = frame(6, 0, 2, LORA_REQ_PAYLOAD);
  gap.feedChannel(prefix, part.data(), part.size(), 1000);
  Sent none;
  gap.tick(1000 + LORA_REASSEMBLY_MS, sendTo, &none);
  EXPECT_TRUE(none.frames.empty()) << "no parts-missing on a channel";
  EXPECT_FALSE(loraChannelOpAllowed("status.get")) << "a read reveals state to every member";
  EXPECT_TRUE(loraChannelOpAllowed("config.apply"));
}

TEST(LoraLink, TheUpdateOperationsAreCarriedPointToPointAndNeverOnTheChannel) {
  for (const char* op : {"update.manifest", "update.manifest.part", "update.offer", "update.status"}) {
    EXPECT_TRUE(loraOpAllowed(op)) << op << " (the native build carries the LoRa update path)";
    EXPECT_FALSE(loraChannelOpAllowed(op)) << op << ": an offer or a staging is never a group message";
  }
  EXPECT_FALSE(loraOpAllowed("update.chunk")) << "a push chunk stays off LoRa";
  EXPECT_FALSE(loraOpAllowed("update.cancel"));
}

// #800: a board whose own network is down is rebooted through a neighbour's radio, without a posture change as a side effect.
// The airtime of a packet at a slow setting: about 10 ms a byte, so a full channel reply frame is near 1.7 s (SF10, BW 125 kHz).
static uint32_t slowAir(void*, size_t bytes) { return (uint32_t)(bytes * 10); }
static uint32_t fastAir(void*, size_t bytes) { return (uint32_t)(bytes / 4); }

TEST(LoraLink, ChannelWaitsCoverTheRepeatsOfASlowFrameAndNeverShrink) {
  EXPECT_EQ(LORA_CH_SETTLE_MS, loraChannelWait(100, LORA_CH_SETTLE_MS)) << "never shorter than the fixed value";
  EXPECT_EQ(1700u * 9 / 2 + LORA_CH_REPEAT_MARGIN_MS, loraChannelWait(1700, LORA_FRAME_GAP_MS))
      << "the frame, five airtimes x 0.5 of repeat delay, then the copy: 4.5 airtimes, and a margin";
  EXPECT_EQ(LORA_REASSEMBLY_MS, loraChannelWait(60000, LORA_FRAME_GAP_MS)) << "bounded";
  const size_t full = loraChannelPacketBytes(LORA_REPLY_HDR + LORA_CH_REPLY_PAYLOAD, 0);
  EXPECT_EQ(181u, full) << "a full reply frame on the channel, as the simulator sends it";

  LoraLink none;
  EXPECT_EQ(LORA_FRAME_GAP_MS, none.channelWait(LORA_FRAME_GAP_MS)) << "no airtime given: the fixed values";
  LoraLink fast;
  fast.setAirtime(fastAir, nullptr);
  EXPECT_EQ(LORA_CH_SETTLE_MS, fast.channelWait(LORA_CH_SETTLE_MS)) << "a fast radio keeps today's settle";

  LoraLink l;
  l.setAirtime(slowAir, nullptr);
  const uint32_t w = l.channelWait(LORA_FRAME_GAP_MS);
  EXPECT_GT(w, LORA_CH_SETTLE_MS) << "at the slow setting the copies outlast both fixed waits";
  const uint8_t prefix[LORA_CH_PREFIX] = {1, 2, 3, 4, 5, 6, 7, 8};
  std::vector<uint8_t> f = frame(5, 0, 1, 10);
  ASSERT_EQ(LoraLink::F_COMPLETE, l.feedChannel(prefix, f.data(), f.size(), 1000));
  LoraLink::Peer* p = l.nextComplete();
  ASSERT_NE(nullptr, p);
  std::string msg(LORA_CH_REPLY_PAYLOAD + 1, 'r');
  ASSERT_TRUE(l.queueReply(*p, msg.data(), msg.size(), true, 1000));
  l.release(*p);
  Sent s;
  l.tick(1000 + LORA_CH_SETTLE_MS, sendTo, &s);
  EXPECT_TRUE(s.frames.empty()) << "the settle scales with the airtime (#81)";
  l.tick(1000 + w - 1, sendTo, &s);
  EXPECT_TRUE(s.frames.empty());
  l.tick(1000 + w, sendTo, &s);
  ASSERT_EQ(1u, s.frames.size());
  l.tick(1000 + w + LORA_FRAME_GAP_MS, sendTo, &s);
  EXPECT_EQ(1u, s.frames.size()) << "so does the gap between frames";
  l.tick(1000 + 2 * w - 1, sendTo, &s);
  EXPECT_EQ(1u, s.frames.size());
  l.tick(1000 + 2 * w, sendTo, &s);
  EXPECT_EQ(2u, s.frames.size());

  // A point-to-point reply on the same link keeps the fixed gap.
  LoraLink pp;
  pp.setAirtime(slowAir, nullptr);
  ASSERT_EQ(LoraLink::F_COMPLETE, feed(pp, KEY_A, frame(3, 0, 1, 10)));
  LoraLink::Peer* q = pp.nextComplete();
  ASSERT_NE(nullptr, q);
  std::string big(LORA_REPLY_PAYLOAD + 1, 'p');
  ASSERT_TRUE(pp.queueReply(*q, big.data(), big.size(), true, 1000));
  pp.release(*q);
  Sent t;
  pp.tick(1000, sendTo, &t);
  pp.tick(1000 + LORA_FRAME_GAP_MS, sendTo, &t);
  EXPECT_EQ(2u, t.frames.size());
}

TEST(LoraLink, AChannelMessageHasTimeForAllItsFramesToArrive) {
  LoraLink l;
  l.setAirtime(slowAir, nullptr);
  const uint32_t w = l.channelWait(LORA_FRAME_GAP_MS);
  LoraLink::Peer p{};
  p.count = 8;
  EXPECT_EQ(LORA_REASSEMBLY_MS, l.reassemblyMs(p, false)) << "point to point: the fixed window";
  EXPECT_EQ(9 * w, l.reassemblyMs(p, true)) << "eight frames a channel wait apart, and one more";
  EXPECT_GT(l.reassemblyMs(p, true), LORA_REASSEMBLY_MS);
  p.count = 1;
  EXPECT_EQ(LORA_REASSEMBLY_MS, l.reassemblyMs(p, true)) << "never shorter than the fixed window";

  // The manager's end: a reply with frames still to come on the channel is not expired at the fixed window.
  LoraLink m;
  m.setAirtime(slowAir, nullptr);
  std::vector<uint8_t> r0 = frame(4, 0, 8, LORA_CH_REPLY_PAYLOAD);
  ASSERT_EQ(LoraLink::F_PARTIAL, m.feed(KEY_A, SECRET, NO_PATH, LoraLink::PATH_UNKNOWN, r0.data(), r0.size(), LORA_CH_REPLY_PAYLOAD, 1000, true));
  m.expireReplies(1000 + LORA_REASSEMBLY_MS);
  EXPECT_EQ(0u, m.counts().incomplete) << "its frames are still on their way";
  m.expireReplies(1000 + 9 * w);
  EXPECT_EQ(1u, m.counts().incomplete);
}

// The window belongs to the reply, not to the latest request: a point-to-point request sent while a channel reply arrives
// does not cut that reply to the fixed window, and a point-to-point reply that follows has the fixed window again.
TEST(LoraLink, AChannelReplyKeepsItsWindowWhenAPointToPointRequestGoesOut) {
  LoraLink m;
  m.setAirtime(slowAir, nullptr);
  const uint32_t w = m.channelWait(LORA_FRAME_GAP_MS);
  ASSERT_GT(9 * w, LORA_REASSEMBLY_MS);
  std::vector<uint8_t> r0 = frame(4, 0, 8, LORA_CH_REPLY_PAYLOAD);
  ASSERT_EQ(LoraLink::F_PARTIAL, m.feed(KEY_A, SECRET, NO_PATH, LoraLink::PATH_UNKNOWN, r0.data(), r0.size(), LORA_CH_REPLY_PAYLOAD, 1000, true));
  // the next request is point to point: a later frame of the channel reply is fed with channel false
  std::vector<uint8_t> r1 = frame(4, 1, 8, LORA_CH_REPLY_PAYLOAD);
  ASSERT_EQ(LoraLink::F_PARTIAL, m.feed(KEY_A, SECRET, NO_PATH, LoraLink::PATH_UNKNOWN, r1.data(), r1.size(), LORA_CH_REPLY_PAYLOAD, 1100, false));
  m.expireReplies(1000 + LORA_REASSEMBLY_MS);
  EXPECT_EQ(0u, m.counts().incomplete) << "the channel reply keeps its channel window";
  m.expireReplies(1000 + 9 * w);
  EXPECT_EQ(1u, m.counts().incomplete);

  std::vector<uint8_t> q0 = frame(5, 0, 3, LORA_REPLY_PAYLOAD);
  ASSERT_EQ(LoraLink::F_PARTIAL, m.feed(KEY_A, SECRET, NO_PATH, LoraLink::PATH_UNKNOWN, q0.data(), q0.size(), LORA_REPLY_PAYLOAD, 20000000, false));
  m.expireReplies(20000000 + LORA_REASSEMBLY_MS);
  EXPECT_EQ(2u, m.counts().incomplete) << "a point-to-point reply after it has the fixed window";
}

TEST(LoraLink, ARebootIsCarriedPointToPointAndOnTheChannel) {
  EXPECT_TRUE(loraOpAllowed("device.reboot"));
  EXPECT_TRUE(loraChannelOpAllowed("device.reboot")) << "it answers nothing a member could not know";
  EXPECT_FALSE(loraOpAllowed("device.reset")) << "a reset erases: never over the radio";
  EXPECT_FALSE(loraChannelOpAllowed("device.reset"));
}

// #800: a link reset reaches a board whose own network is stuck, through a neighbour's radio.
TEST(LoraLink, ANetworkRestartIsCarriedPointToPointAndOnTheChannel) {
  EXPECT_TRUE(loraOpAllowed("net.restart"));
  EXPECT_TRUE(loraChannelOpAllowed("net.restart")) << "it answers only which links restart";
}

TEST(LoraLink, AReplyPathIsTheFloodReversed) {
  const uint8_t path[] = {1, 2, 3, 4};
  uint8_t out[8];
  EXPECT_EQ(0, loraReplyPath(true, 1, 0, path, out, sizeof(out))) << "a neighbour";
  EXPECT_EQ(0, loraReplyPath(false, 1, 0, path, out, sizeof(out)));
  EXPECT_EQ((uint8_t)LoraLink::PATH_UNKNOWN, loraReplyPath(false, 1, 2, path, out, sizeof(out))) << "direct: its path is used up";
  EXPECT_EQ(2, loraReplyPath(true, 1, 2, path, out, sizeof(out)));
  EXPECT_EQ(2, out[0]);
  EXPECT_EQ(1, out[1]);
  EXPECT_EQ((1 << 6) | 2, loraReplyPath(true, 2, 2, path, out, sizeof(out)));
  EXPECT_EQ(3, out[0]);
  EXPECT_EQ(4, out[1]);
  EXPECT_EQ(1, out[2]);
  EXPECT_EQ((uint8_t)LoraLink::PATH_UNKNOWN, loraReplyPath(true, 2, 2, path, out, 3)) << "does not fit";
}

// The duty window and a multi-frame message: the admission arithmetic, and a reply that starts only once the whole of it fits.
TEST(LoraDuty, AdmissionFitsWaitsOrNeverFits) {
  uint32_t ws = 99;
  EXPECT_EQ(RF_FITS, rfAdmit(0, &ws));
  EXPECT_EQ(0u, ws);
  EXPECT_EQ(RF_WAIT, rfAdmit(1, &ws));
  EXPECT_EQ(1u, ws) << "a wait under a second is one";
  EXPECT_EQ(RF_WAIT, rfAdmit(1000, &ws));
  EXPECT_EQ(1u, ws);
  EXPECT_EQ(RF_WAIT, rfAdmit(1001, &ws));
  EXPECT_EQ(2u, ws) << "ceil seconds";
  EXPECT_EQ(RF_NEVER, rfAdmit(DUTY_NEVER, &ws));
}

TEST(LoraDuty, FramesAndPacketBytes) {
  EXPECT_EQ(1u, rfFrameCount(1));
  EXPECT_EQ(1u, rfFrameCount(LORA_REQ_PAYLOAD));
  EXPECT_EQ(2u, rfFrameCount(LORA_REQ_PAYLOAD + 1));
  EXPECT_EQ(8u, rfFrameCount(LORA_MSG_MAX));
  EXPECT_EQ(16u, loraPacketBytes(1, 0) - (1 + 4 + 1 + 1 + 32 + 2)) << "the cipher pads to a block";
  EXPECT_GE(rfRequestPacketBytes(), LORA_ANON_TAG + LORA_HDR + LORA_REQ_PAYLOAD) << "never under the datagram itself";
  EXPECT_LE(rfRequestPacketBytes(), LORA_PACKET_MAX);
  EXPECT_EQ(LORA_PACKET_MAX, loraPacketBytes(1000, 0)) << "capped at the radio's packet";
}

struct Gate { uint32_t wait = 0; int asked = 0; size_t bytes = 0; unsigned frames = 0; };
static uint32_t gateFn(void* u, size_t bytes, unsigned frames) {
  Gate* g = static_cast<Gate*>(u);
  g->asked++; g->bytes = bytes; g->frames = frames;
  return g->wait;
}

TEST(LoraDuty, AMultiFrameReplyStartsOnlyOnceItFits) {
  LoraLink l;
  ASSERT_EQ(LoraLink::F_COMPLETE, feed(l, KEY_A, frame(3, 0, 1, 5), 1000));
  LoraLink::Peer* p = l.nextComplete();
  ASSERT_NE(nullptr, p);
  const std::string msg(LORA_REPLY_PAYLOAD * 2 + 10, 'r');   // three frames
  ASSERT_TRUE(l.queueReply(*p, msg.data(), msg.size(), true, 1000));
  l.release(*p);
  Sent s;
  Gate g;
  g.wait = 5000;
  l.tick(1000, sendTo, &s, gateFn, &g);
  l.tick(3000, sendTo, &s, gateFn, &g);
  EXPECT_EQ(0u, s.frames.size()) << "nothing goes while the whole reply does not fit";
  EXPECT_EQ(3u, g.frames);
  EXPECT_GE(g.bytes, LORA_REPLY_HDR + LORA_REPLY_PAYLOAD);
  g.wait = 0;
  l.tick(4000, sendTo, &s, gateFn, &g);
  EXPECT_EQ(1u, s.frames.size());
  const int asked = g.asked;
  g.wait = 5000;   // later frames are not held: the first has gone, the rest follow the gap
  l.tick(4000 + LORA_FRAME_GAP_MS, sendTo, &s, gateFn, &g);
  l.tick(4000 + 2 * LORA_FRAME_GAP_MS, sendTo, &s, gateFn, &g);
  EXPECT_EQ(3u, s.frames.size());
  EXPECT_EQ(asked, g.asked) << "asked once, at the start";
}

TEST(LoraDuty, AReplyThatNeverFitsIsDroppedAtItsDeadlineAndASingleFrameIsNotGated) {
  LoraLink l;
  ASSERT_EQ(LoraLink::F_COMPLETE, feed(l, KEY_A, frame(3, 0, 1, 5), 1000));
  LoraLink::Peer* p = l.nextComplete();
  const std::string big(LORA_REPLY_PAYLOAD + 1, 'r');
  ASSERT_TRUE(l.queueReply(*p, big.data(), big.size(), true, 1000));
  l.release(*p);
  Sent s;
  Gate g;
  g.wait = DUTY_NEVER;
  l.tick(1000 + LORA_REPLY_MS - 1, sendTo, &s, gateFn, &g);
  EXPECT_EQ(0u, s.frames.size());
  l.tick(1000 + LORA_REPLY_MS, sendTo, &s, gateFn, &g);
  EXPECT_EQ(1u, l.counts().dropped_deadline);
  ASSERT_EQ(LoraLink::F_COMPLETE, feed(l, KEY_B, frame(4, 0, 1, 5), 2000000));
  p = l.nextComplete();
  ASSERT_NE(nullptr, p);
  ASSERT_TRUE(l.queueReply(*p, "ok", 2, true, 2000000));
  l.release(*p);
  const int asked = g.asked;
  l.tick(2000000, sendTo, &s, gateFn, &g);
  EXPECT_EQ(1u, s.frames.size()) << "one frame is not held for the window";
  EXPECT_EQ(asked, g.asked);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
