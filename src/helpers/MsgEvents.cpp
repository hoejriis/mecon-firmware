#include "MsgEvents.h"

#ifdef ENABLE_MECON_IFACE
#include <Packet.h>
#include <stdio.h>
#include <string.h>
#include "DebugRing.h"
#include "iface/Observe.h"

// Size over speed: a few short entries a second at most, and the nRF52 Companions have little flash left.
#pragma GCC optimize("Os")

namespace MsgEvents {

namespace {
enum Path : uint8_t { P_NONE, P_DIRECT, P_FLOOD, P_CHANNEL };

struct Bucket { uint32_t used, last_ms, skipped; };
struct Sent { uint32_t ack, id, ms; };
const uint8_t FORWARDS = 8, WAITING = 4;

struct State {
  Bucket bucket[2];             // [0] PASSING, [1] OWN
  uint32_t fwd[FORWARDS];       // the last packets sent on, to know them again when they go on the air
  Sent waiting[WAITING];        // the last messages sent that expect an acknowledgement
  uint8_t fwd_at, waiting_at;
} g;

// What an entry says. One writer for every event keeps this small: the nRF52 Companions have little flash left.
struct Say {
  uint32_t id;
  uint8_t path, hops;
  bool fwd;
  int rssi, snr;                // rssi: 0 not heard by radio, above 0 no longer known
  const char* why;
  const char* dir;
};

uint8_t pathOf(const mesh::Packet* p) {
  const uint8_t t = p->getPayloadType();
  if (t == PAYLOAD_TYPE_GRP_TXT || t == PAYLOAD_TYPE_GRP_DATA) return P_CHANNEL;
  if (t != PAYLOAD_TYPE_TXT_MSG) return P_NONE;
  return p->isRouteFlood() ? P_FLOOD : P_DIRECT;
}
uint32_t idOf(const mesh::Packet* p) {
  uint32_t h[MAX_HASH_SIZE / 4];
  p->calculatePacketHash((uint8_t*)h);
  return __builtin_bswap32(h[0]);   // every target is little-endian: its hex reads as the hash's first bytes
}

// Whether an entry may be written now; a passing drop leaves half of the burst for the rest.
bool allow(Bucket& b, const Allowance& a, uint32_t burst) {
  const uint32_t back = (Debug::upMs() - b.last_ms) / a.every_ms;
  b.last_ms += back * a.every_ms;
  b.used = back >= b.used ? 0 : b.used - back;
  if (b.used >= burst) { b.skipped++; return false; }
  b.used++;
  return true;
}

__attribute__((noinline)) void put(Debug::Ev ev, bool own, const Say& s, uint32_t ms = 0) {
  Bucket& b = g.bucket[own];
  const Allowance& a = own ? OWN : PASSING;
  if (!allow(b, a, ev == Debug::E_MSG_DROP && !own ? a.burst / 2 : a.burst)) return;
  static const char* const PATH[] = {nullptr, "direct", "flood", "channel"};
  char hex[9];
  snprintf(hex, sizeof(hex), "%08lx", (unsigned long)s.id);
  Debug::Rec r(ev);
  r.str("id", s.id ? hex : nullptr);
  if (s.path) r.str("path", PATH[s.path]).num("hops", s.hops);
  if (s.why) r.str("why", s.why);
  if (s.dir) r.str("dir", s.dir);
  if (ms) r.num("ms", ms);
  if (s.fwd) r.boolean("fwd", true);
  if (b.skipped) r.num("skipped", b.skipped);
  if (s.rssi < 0) r.num("rssi", s.rssi);
  if (s.rssi > 0) r.null("rssi");
  if (ev == Debug::E_MSG_RX) r.num("snr", s.snr);
  b.skipped = 0;
}
}  // namespace

bool g_here, g_ack_sent;

Heard::Heard(const mesh::Packet* pkt) : _id(0), _path(pathOf(pkt)), _hops(pkt->getPathHashCount()), _snr(pkt->_snr / 4) {
  g_here = g_ack_sent = false;
  if (_path) _id = idOf(pkt);
}

void Heard::done(uint8_t outcome, float rssi) {
  if (!_path) return;
  // TELEMETRY.md's words, `observations`, by Iface::Outcome
  static const char* const WHY[] = {"other", nullptr, "duplicate", "not-next-hop", "filtered", "no-route"};
  static_assert(Iface::OUTCOME_FORWARDED == 1 && Iface::OUTCOME_DUPLICATE == 2 && Iface::OUTCOME_NOT_NEXT_HOP == 3 &&
                Iface::OUTCOME_FILTERED == 4 && Iface::OUTCOME_NO_ROUTE == 5, "WHY counts on Outcome's order");
  const bool on = outcome == Iface::OUTCOME_FORWARDED;
  if (on) g.fwd[g.fwd_at++ % FORWARDS] = _id;
  Say s = {_id, _path, _hops, on, rssi < 0 ? (int)rssi : 1, _snr, g_here || on ? nullptr : WHY[outcome <= Iface::OUTCOME_NO_ROUTE ? outcome : 0], nullptr};
  put(s.why ? Debug::E_MSG_DROP : Debug::E_MSG_RX, g_here, s);
  if (!g_ack_sent) return;
  const Say a = {_id, 0, 0, false, 0, 0, nullptr, "out"};
  put(Debug::E_MSG_ACK, true, a);
}

void sent(const mesh::Packet* pkt, const char* why) {
  const uint8_t path = pathOf(pkt);
  if (!path) return;
  Say s = {idOf(pkt), path, pkt->getPathHashCount(), false, 0, 0, why, nullptr};
  for (uint32_t f : g.fwd) s.fwd |= f == s.id;
  put(why ? Debug::E_MSG_DROP : Debug::E_MSG_TX, !s.fwd, s);
}

void full(bool own) {
  const Say s = {0, 0, 0, false, 0, 0, "queue-full", nullptr};
  put(Debug::E_MSG_DROP, own, s);
}

void expect(const mesh::Packet* pkt, uint32_t ack) {
  g.waiting[g.waiting_at++ % WAITING] = {ack, idOf(pkt), Debug::upMs()};
}

void acked(uint32_t ack) {
  for (Sent& w : g.waiting) {
    if (!w.ack || w.ack != ack) continue;
    w.ack = 0;   // the same acknowledgement can arrive more than once
    const Say s = {w.id, 0, 0, false, 0, 0, nullptr, "in"};
    put(Debug::E_MSG_ACK, true, s, Debug::upMs() - w.ms);
  }
}

void resetForTests() { memset(&g, 0, sizeof(g)); }

}  // namespace MsgEvents
#endif
