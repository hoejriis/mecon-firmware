#pragma once
// What happened to each message packet, for the debug ring (DebugRing.h, docs/contract/DEBUG.md section 5): sent, heard,
// sent on, acknowledged or dropped, and why. Dispatcher, Mesh and BaseChatMesh each make one call at the place that
// already knows; everything else is here. Without ENABLE_MECON_IFACE nothing reads the ring and every call is empty.
//
// - Message packets: TXT_MSG, GRP_TXT and GRP_DATA. Of the other types (adverts, requests such as a login, answers,
//   acknowledgements) only one that this node itself sends and that had to wait for airtime leaves entries.
// - A hold is told once per packet. While the transmitter waits for airtime for one packet, the ones queued behind it wait
//   too, unseen by the duty check: so queued() tells of those this node itself sends. One sent on is told at its turn.
// - An entry holds the first 4 bytes of the packet hash (over the encrypted payload), the kind of path, a hop count and
//   the signal. Never the text, a name, a key, a node or channel hash, or the acknowledgement code.
// - Anyone in radio range can make this node hear messages. So there are two allowances: OWN, for what this node sends,
//   opens or gets acknowledged, and PASSING, for the rest. Each writes a burst and then one entry every so often, and the
//   next one written says in `skipped` how many were left out. A passing drop or hold may use only half of PASSING, so the
//   repeats a Repeater hears of what it sent on do not hide what it sends on next.
// - The ring is written by the loop task, or by the nRF52 worker while the loop task waits for it (Dispatcher::recvOnWorker).
#include <stdint.h>
#include <Packet.h>

namespace MsgEvents {

struct Allowance { uint8_t burst; uint32_t every_ms; };
const Allowance OWN = {12, 5000}, PASSING = {8, 30000};

enum Mark : uint8_t { PASSES = 1, HELD = 2 };                      // Packet::_marks

#ifdef ENABLE_MECON_IFACE
// A received packet, taken before it is handled: handling rewrites its header and path.
class Heard {
public:
  explicit Heard(const mesh::Packet* pkt);
  // After it was handled. `outcome`: Iface::Outcome. `rssi`: 0 when it is no longer known.
  void done(uint8_t outcome, float rssi);
private:
  uint32_t _id;
  uint8_t _path, _hops;   // _path 0: not a message packet
  int8_t _snr;
};
extern bool g_here, g_ack_sent;
inline void here() { g_here = true; }                              // the packet in hand opened with a key of this node
inline void ackSent() { g_ack_sent = true; }                       // and this node answers it with an acknowledgement
void sent(const mesh::Packet* pkt, const char* why = nullptr);     // on the air, or why it was not
inline void passing(mesh::Packet* pkt) { pkt->_marks |= PASSES; }  // sent on, or made, for other nodes
void held(mesh::Packet* pkt, uint32_t wait_ms);                    // back in the queue: the transmitter waits this long for airtime
void queued(mesh::Packet* pkt, uint32_t delay_ms);                 // this node's own, to go out after the delay, or later when the transmitter waits
void full(bool own);                                               // no free packet: own, to build one; else for one heard
void expect(const mesh::Packet* pkt, uint32_t ack);                // a message this node sends, and the code that confirms it
void acked(uint32_t ack);                                          // a code that arrived
void resetForTests();
#else
class Heard {
public:
  explicit Heard(const mesh::Packet*) {}
  void done(uint8_t, float) {}
};
inline void here() {}
inline void ackSent() {}
inline void sent(const mesh::Packet*, const char* = nullptr) {}
inline void passing(mesh::Packet*) {}
inline void held(mesh::Packet*, uint32_t) {}
inline void queued(mesh::Packet*, uint32_t) {}
inline void full(bool) {}
inline void expect(const mesh::Packet*, uint32_t) {}
inline void acked(uint32_t) {}
#endif

}  // namespace MsgEvents
