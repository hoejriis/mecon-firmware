#pragma once
// The device interface over LoRa, point to point (docs/contract/LORA_MANAGEMENT.md): messages cut into frames that fit one
// packet, a session per peer, and a deadline on every state. Pure logic: the mesh calls and the dispatch are the caller's, so
// this runs in the native unit tests. Nothing here decides what runs: a complete message goes to the same signed path as on
// every other link.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Wipe.h"
#include "../updates/UpdFeatures.h"

namespace Iface {

// A request frame, inside a native anonymous-request datagram after its 4-byte tag: marker, xid, index, count, bytes. The
// marker is a control character that no native anonymous request uses (a password starts at 0x20 or is empty, and the
// typed requests are 1 to 3), so neither can be read as the other.
const uint8_t LORA_MARKER = 0x1D;
const uint32_t LORA_REBOOT_MS = 60000;   // a change that reboots waits for its answer: the first send after a boot waits for the duty window
const size_t LORA_HDR = 4;
const size_t LORA_ANON_TAG = 4;
const size_t LORA_REQ_PAYLOAD = 128;     // what an anonymous datagram takes (136), less the tag and the header
// A reply frame, in a native response datagram: the magic so a native response is never read as one, xid, index, count, bytes.
const uint8_t LORA_REPLY_MAGIC[4] = {0x1D, 'M', 'C', '1'};
const size_t LORA_REPLY_HDR = 7;
const size_t LORA_REPLY_PAYLOAD = 150;
// On the management channel the same frames follow two addresses, 8-byte prefixes of the node keys: the target's and the sender's.
// A group datagram names neither, and every member can read them; they reveal which keys talk, never a device_id. A byte that
// changes on each send follows: encryption is deterministic here, so a re-sent frame would otherwise be the same packet, and a
// repeater that heard it the first time would not carry the retry.
const uint16_t LORA_CHANNEL_TYPE = 0x4D43;   // "MC"
const size_t LORA_CH_PREFIX = 8, LORA_CH_ADDR = 17;
const size_t LORA_CH_REPLY_PAYLOAD = 139;
const size_t LORA_MSG_MAX = 1024;
const size_t LORA_CIPHER_BLOCK = 16;
const unsigned LORA_MAX_FRAMES = 8;
const int LORA_PEERS = 2;
const uint32_t LORA_REASSEMBLY_MS = 60000;
const uint32_t LORA_REPLY_MS = 10UL * 60 * 1000;
const uint32_t LORA_SESSION_MS = 15UL * 60 * 1000;
const uint32_t LORA_FRAME_GAP_MS = 800;
// A request on the management channel is a flood: every repeater in range sends each frame again, after a random delay of up
// to five of its airtimes times its txdelay. A reply begun at once lost its first frame to those copies (#578), so a channel
// reply starts this long after the request completed. A point-to-point reply goes at once.
const uint32_t LORA_CH_SETTLE_MS = 4000;
// Those two values hold at a fast radio setting. A channel frame is followed by its repeaters' copies until its own airtime,
// then up to five airtimes times their txdelay (0.5 by default), then the copy's own airtime have passed: 4.5 airtimes from its
// start. At a slow setting that runs past both (about 8 s for a full reply frame at SF10, BW 125 kHz), so on the channel the
// settle and the gap between frames wait it out, never shorter than the fixed value (#81). The role gives the airtime.
typedef uint32_t (*AirtimeFn)(void* user, size_t packet_bytes);
const uint32_t LORA_CH_REPEAT_MARGIN_MS = 500;
const size_t LORA_CH_PATH_ALLOW = 8;   // the path a repeater's copy carries, a few hops, in the airtime estimate
inline uint32_t loraChannelWait(uint32_t airtime_ms, uint32_t floor_ms) {
  const uint64_t w = (uint64_t)airtime_ms * 9 / 2 + LORA_CH_REPEAT_MARGIN_MS;
  return w < floor_ms ? floor_ms : (w > LORA_REASSEMBLY_MS ? LORA_REASSEMBLY_MS : (uint32_t)w);
}
const uint32_t LORA_UNVERIFIED_PER_MIN = 4;
// A point-to-point reply the same peer has had before under the same xid can repeat a frame byte for byte, the same packet: a
// repeater that carried it, and the manager's own radio, drop it as already seen, so the retry it answers never gets back.
// Such a repeat carries a trailer outside the message: a repeat count (never zero) after each full frame, which a receiver
// ignores up to one cipher block past the frame, and a NUL then the count after the last frame's text, where the message
// ends (LORA_MANAGEMENT.md section 4). The channel needs none: each of its frames carries a byte that changes on every send.
const size_t LORA_REPEAT_TRAILER = 2;

// The duty window and a multi-frame message (LORA_MANAGEMENT.md section 7). A message whose frames do not all go out inside the
// target's reassembly window is lost whole, so none is started unless the whole of it fits the window now. The role gives the
// wait: the milliseconds until `frames` packets of `packet_bytes` fit (0: now; 0xFFFFFFFF: never, over the whole limit).
typedef uint32_t (*DutyWaitFn)(void* user, size_t packet_bytes, unsigned frames);
const uint32_t DUTY_NEVER = 0xFFFFFFFFu;
const size_t LORA_PATH_ALLOW = 64;   // the longest path a packet may carry, assumed when the way is not known
const size_t LORA_PACKET_MAX = 255;
// What a datagram of `plain` bytes (its tag or header included, before encryption) takes on the air, over-estimated: the header,
// transport codes, path, destination hash, sender key (a reply carries only a hash, so this is above it), the MAC and the
// cipher padded to whole blocks. Never above the radio's packet limit.
inline size_t loraPacketBytes(size_t plain, size_t path_len) {
  const size_t cipher = (plain + LORA_CIPHER_BLOCK - 1) / LORA_CIPHER_BLOCK * LORA_CIPHER_BLOCK;
  const size_t n = 1 + 4 + 1 + path_len + 1 + 32 + 2 + cipher;
  return n > LORA_PACKET_MAX ? LORA_PACKET_MAX : n;
}
// A channel frame on the air: the group datagram's header, path, channel hash and MAC, then the cipher of its type, length and
// addresses ahead of the frame.
inline size_t loraChannelPacketBytes(size_t frame, size_t path_len) {
  const size_t plain = 3 + LORA_CH_ADDR + frame;
  const size_t cipher = (plain + LORA_CIPHER_BLOCK - 1) / LORA_CIPHER_BLOCK * LORA_CIPHER_BLOCK;
  const size_t n = 1 + 1 + path_len + 1 + 2 + cipher;
  return n > LORA_PACKET_MAX ? LORA_PACKET_MAX : n;
}
// A request frame: the anonymous datagram's tag, the frame header and a full payload.
inline size_t rfRequestPacketBytes() { return loraPacketBytes(LORA_ANON_TAG + LORA_HDR + LORA_REQ_PAYLOAD, LORA_PATH_ALLOW); }
inline unsigned rfFrameCount(size_t msg_len) { return (unsigned)((msg_len + LORA_REQ_PAYLOAD - 1) / LORA_REQ_PAYLOAD); }
// The answer to a request that would not fit now: 0 it fits, 1 it waits (wait_s, ceil seconds, at least 1), 2 it never fits.
enum RfAdmit : uint8_t { RF_FITS = 0, RF_WAIT = 1, RF_NEVER = 2 };
inline RfAdmit rfAdmit(uint32_t wait_ms, uint32_t* wait_s) {
  *wait_s = 0;
  if (wait_ms == 0) return RF_FITS;
  if (wait_ms == DUTY_NEVER) return RF_NEVER;
  *wait_s = (wait_ms + 999) / 1000;
  if (*wait_s < 1) *wait_s = 1;
  return RF_WAIT;
}

class LoraLink {
public:
  enum : uint8_t { PATH_UNKNOWN = 0xFF };
  struct Peer {
    uint8_t key[32];
    uint8_t secret[32];
    uint8_t path[64];
    uint8_t path_len;     // PATH_UNKNOWN when the way back is not known
    bool used;
    bool channel;         // on the management channel: key holds the sender's prefix only, and only a verified result is answered
    uint32_t last_ms;
    // the message being reassembled
    uint8_t* rx;
    size_t rx_cap;
    uint8_t xid, count, have;
    size_t last_len;
    uint32_t first_ms;
    bool complete;
    bool rx_channel;      // a manager's end: this reply's frames come on the management channel, a channel wait apart
    // the reply being sent
    uint8_t* tx;
    size_t tx_len, tx_off;
    uint8_t tx_xid, tx_idx, tx_count;
    bool tx_flood_ok;
    uint32_t tx_deadline;
    uint8_t tx_rep;       // this reply's repeat count, 0 for a first send (LORA_REPEAT_TRAILER)
    // the xid of the last reply queued for this peer, to know a repeat of it
    uint8_t last_xid;
    uint8_t last_rep;
    bool last_valid;
  };
  struct Counts {
    uint32_t frames, incomplete, dropped_bad, dropped_budget, dropped_deadline, dropped_memory, evicted, binding_reads, dropped_group_bulk;
  };
  enum Feed { F_IGNORED, F_PARTIAL, F_COMPLETE, F_NOMEM };
  typedef bool (*SendFn)(void* user, const Peer& p, const uint8_t* frame, size_t n, bool flood_ok);

  LoraLink() { memset(_p, 0, sizeof(_p)); memset(&_c, 0, sizeof(_c)); }
  ~LoraLink() { for (Peer& p : _p) clear(p); }
  LoraLink(const LoraLink&) = delete;
  LoraLink& operator=(const LoraLink&) = delete;

  const Counts& counts() const { return _c; }
  void noteGroupBulk() { _c.dropped_group_bulk++; }   // a bulk frame on the management channel: point to point only
  void noteBindingRead() { _c.binding_reads++; }   // each costs about 0.9 s on an ESP32, so a request that changes nothing must not cause one
  // status.get's "lora" (LORA_MANAGEMENT.md section 7): what was dropped, so a manager can see why nothing came back.
  template <class W> void writeCounts(W& w) const {
    w.key("lora"); w.beginObject();
    writeCountFields(w);
    w.endObject();
  }
  // The same counts as fields of an object the caller has opened (the manager's rf object adds its own beside them).
  template <class W> void writeCountFields(W& w) const {
    w.key("frames"); w.unum(_c.frames);
    w.key("incomplete"); w.unum(_c.incomplete);
    w.key("dropped_bad"); w.unum(_c.dropped_bad);
    w.key("dropped_budget"); w.unum(_c.dropped_budget);
    w.key("dropped_deadline"); w.unum(_c.dropped_deadline);
    w.key("dropped_memory"); w.unum(_c.dropped_memory);
    w.key("evicted"); w.unum(_c.evicted);
    w.key("binding_reads"); w.unum(_c.binding_reads);
    if (_c.dropped_group_bulk) { w.key("dropped_group_bulk"); w.unum(_c.dropped_group_bulk); }   // bulk frames on the channel (LORA_UPDATES.md section 6)
  }

  // One frame from this peer, without any tag: marker, xid, index, count, bytes. payload is the size every frame but the last
  // must have. A frame of another message from the same peer discards the incomplete one: parts of two messages never combine.
  Feed feed(const uint8_t key[32], const uint8_t secret[32], const uint8_t* path, uint8_t path_len, const uint8_t* f, size_t n,
            size_t payload, uint32_t now, bool channel = false) {
    if (n <= LORA_HDR || f[0] != LORA_MARKER) return F_IGNORED;
    const uint8_t xid = f[1], idx = f[2], cnt = f[3];
    size_t blen = n - LORA_HDR;
    // The datagram's encryption pads to whole blocks with zeros: a full frame reads longer than it is, and a last one has
    // zeros after its text, which holds no NUL. A repeated reply's last frame has a NUL and its repeat count there.
    if (cnt != 0 && idx + 1 == cnt) {
      const void* end = memchr(f + LORA_HDR, 0, blen);
      if (end) blen = (size_t)(static_cast<const uint8_t*>(end) - (f + LORA_HDR));
    }
    else if (blen >= payload && blen < payload + LORA_CIPHER_BLOCK) blen = payload;
    // before anything is reserved. Only the last frame fixes the length: an earlier one says it is at least one byte past
    // the full frames before the last, so a message of up to LORA_MSG_MAX whose frames, all full, would exceed it is taken.
    if (cnt == 0 || cnt > LORA_MAX_FRAMES || idx >= cnt || blen == 0 || blen > payload || (idx + 1 < cnt && blen != payload) ||
        (size_t)(cnt - 1) * payload + (idx + 1 == cnt ? blen : 1) > LORA_MSG_MAX) {
      _c.dropped_bad++;
      return F_IGNORED;
    }
    _c.frames++;
    Peer* p = peerFor(key, now);
    memcpy(p->secret, secret, 32);
    p->path_len = path_len;
    if (path_len != PATH_UNKNOWN && path_len <= sizeof(p->path)) memcpy(p->path, path, path_len);
    p->last_ms = now;
    if (p->complete) return F_IGNORED;   // one message in hand: the retry comes after its answer
    if (p->rx && (p->xid != xid || p->count != cnt)) freeRx(*p);
    if (!p->rx) {
      p->rx_cap = cnt * payload + 1;
      p->rx = static_cast<uint8_t*>(malloc(p->rx_cap));
      if (!p->rx) { _c.dropped_memory++; return F_NOMEM; }
      p->xid = xid; p->count = cnt; p->have = 0; p->first_ms = now; p->last_len = 0;
      p->rx_channel = channel;   // fixed by the request this message answers, whatever is sent while it arrives
    }
    const uint8_t bit = (uint8_t)(1u << idx);
    if (p->have & bit) return F_PARTIAL;   // heard twice: a flood or a retry costs nothing
    memcpy(p->rx + idx * payload, f + LORA_HDR, blen);
    p->have |= bit;
    if (idx + 1 == cnt) p->last_len = blen;
    if (p->have != fullMask(cnt)) return F_PARTIAL;
    p->last_len = (cnt - 1) * payload + p->last_len;
    p->rx[p->last_len] = 0;
    p->complete = true;
    return F_COMPLETE;
  }

  // One frame heard on the bound channel, addresses already checked. Nothing is ever answered unless verified, not even a gap.
  Feed feedChannel(const uint8_t sender_prefix[LORA_CH_PREFIX], const uint8_t* f, size_t n, uint32_t now) {
    uint8_t key[32] = {0};
    memcpy(key, sender_prefix, LORA_CH_PREFIX);
    static const uint8_t NO_SECRET[32] = {0};
    const Feed r = feed(key, NO_SECRET, nullptr, PATH_UNKNOWN, f, n, LORA_REQ_PAYLOAD, now);
    if (Peer* p = find(key)) p->channel = true;
    return r;
  }

  // The next message ready to run, or null. Once answered, release() frees it.
  Peer* nextComplete() {
    for (Peer& p : _p) if (p.used && p.complete && !p.tx) return &p;
    return nullptr;
  }
  static const char* message(const Peer& p) { return reinterpret_cast<const char*>(p.rx); }
  static size_t messageLen(const Peer& p) { return p.last_len; }
  void release(Peer& p) { freeRx(p); }

  // The answer to the message in hand. A verified one may flood if no way back is known. An unverified one goes only on a
  // known way back, within a budget shared by all peers: keys are free, so a per-peer budget would not hold.
  bool queueReply(Peer& p, const char* msg, size_t len, bool verified, uint32_t now) {
    if (len == 0 || len > LORA_MSG_MAX) { _c.dropped_bad++; return false; }
    if (!verified && (p.channel || p.path_len == PATH_UNKNOWN || !takeBudget(now))) { _c.dropped_budget++; return false; }
    freeTx(p);
    p.tx = static_cast<uint8_t*>(malloc(len));
    if (!p.tx) { _c.dropped_memory++; return false; }
    memcpy(p.tx, msg, len);
    p.tx_len = len; p.tx_off = 0; p.tx_xid = p.xid; p.tx_idx = 0;
    const size_t pay = p.channel ? LORA_CH_REPLY_PAYLOAD : LORA_REPLY_PAYLOAD;
    p.tx_count = (uint8_t)((len + pay - 1) / pay);
    p.tx_flood_ok = verified;
    p.tx_deadline = now + LORA_REPLY_MS;
    // Any answer under the same xid as the last one queued for this peer is a repeat, whatever it says: a stored answer
    // need not match the first byte for byte (its tail can differ), and a first frame that does is dropped all the same.
    // Only the point-to-point path needs the count; a reboot starts it again.
    if (!p.channel && p.last_valid && p.last_xid == p.xid) p.last_rep = p.last_rep == 255 ? 1 : (uint8_t)(p.last_rep + 1);
    else p.last_rep = 0;
    p.last_xid = p.xid;
    p.last_valid = true;
    p.tx_rep = p.last_rep;
    _next_send = p.channel ? now + channelWait(LORA_CH_SETTLE_MS) : now;
    return true;
  }

  // The receiving end of replies (a manager's link): a message still missing frames at its deadline is counted, its frames
  // kept as a mask, and freed. Nothing is sent: parts-missing is the answer of the end a request was sent to.
  // A reply fed with channel set (it answers a request sent on the management channel) keeps the longer channel window,
  // its frames as far apart as channelWait() makes them, even if a point-to-point request goes out while it arrives.
  void expireReplies(uint32_t now) {
    for (Peer& p : _p) {
      if (!p.used) continue;
      if (p.rx && !p.complete && (int32_t)(now - p.first_ms) >= (int32_t)reassemblyMs(p, p.rx_channel)) {
        _c.incomplete++;
        _last_inc = { p.xid, p.count, p.have, true };
        freeRx(p);
      }
      if (!p.tx && !p.rx && (int32_t)(now - p.last_ms) >= (int32_t)LORA_SESSION_MS) clear(p);
    }
  }
  // The last message that expired with frames missing: its xid, how many frames it had, and which arrived (bit i: frame i).
  struct LastIncomplete { uint8_t xid, count, have; bool any; };
  const LastIncomplete& lastIncomplete() const { return _last_inc; }

  // Deadlines, and at most one frame of a reply on this pass. A frame the send cannot take now stays for the next pass.
  // wait, when given, holds the start of a multi-frame reply until the whole of it fits the duty window (the reply deadline still
  // applies); a single frame, and every frame after the first, goes as it always did.
  void tick(uint32_t now, SendFn send, void* user, DutyWaitFn wait = nullptr, void* wait_user = nullptr) {
    for (Peer& p : _p) {
      if (!p.used) continue;
      if (p.rx && !p.complete && (int32_t)(now - p.first_ms) >= (int32_t)reassemblyMs(p, p.channel)) partsMissing(p, now);
      if (p.tx && (int32_t)(now - p.tx_deadline) >= 0) { _c.dropped_deadline++; freeTx(p); }
      if (!p.tx && !p.rx && (int32_t)(now - p.last_ms) >= (int32_t)LORA_SESSION_MS) clear(p);
    }
    if ((int32_t)(now - _next_send) < 0) return;
    for (int k = 0; k < LORA_PEERS; k++) {   // every frame of a reply is one message: they never interleave on one peer
      Peer& p = _p[k];
      if (!p.used || !p.tx) continue;
      if (wait && p.tx_idx == 0 && p.tx_count > 1) {
        const size_t pay = p.channel ? LORA_CH_REPLY_PAYLOAD : LORA_REPLY_PAYLOAD;
        const size_t plain = LORA_REPLY_HDR + pay + LORA_REPEAT_TRAILER;
        const size_t path = p.path_len == PATH_UNKNOWN ? LORA_PATH_ALLOW : (p.path_len & 63);
        if (wait(wait_user, loraPacketBytes(plain, path), p.tx_count) != 0) continue;
      }
      uint8_t f[LORA_REPLY_HDR + LORA_REPLY_PAYLOAD + LORA_REPEAT_TRAILER];
      const size_t pay = p.channel ? LORA_CH_REPLY_PAYLOAD : LORA_REPLY_PAYLOAD;
      const size_t take = p.tx_len - p.tx_off < pay ? p.tx_len - p.tx_off : pay;
      memcpy(f, LORA_REPLY_MAGIC, 4);
      f[4] = p.tx_xid; f[5] = p.tx_idx; f[6] = p.tx_count;
      memcpy(f + LORA_REPLY_HDR, p.tx + p.tx_off, take);
      size_t fn = LORA_REPLY_HDR + take;
      if (p.tx_rep) {
        if (p.tx_off + take < p.tx_len) f[fn++] = p.tx_rep;   // a full frame: past its end
        else { f[fn++] = 0; f[fn++] = p.tx_rep; }             // the last: after the NUL that ends the message
      }
      if (!send(user, p, f, fn, p.tx_flood_ok)) return;
      p.tx_off += take;
      p.tx_idx++;
      if (p.tx_off >= p.tx_len) freeTx(p);
      _next_send = now + (p.channel ? channelWait(LORA_FRAME_GAP_MS) : LORA_FRAME_GAP_MS);
      return;
    }
  }

  // The role's airtime, for the waits on the management channel; without it they are the fixed values.
  void setAirtime(AirtimeFn fn, void* user) { _air = fn; _air_user = user; }
  // A wait on the channel after a frame: its repeaters' copies over (loraChannelWait), never shorter than floor_ms.
  uint32_t channelWait(uint32_t floor_ms) const {
    if (!_air) return floor_ms;
    const size_t frame = LORA_REPLY_HDR + LORA_CH_REPLY_PAYLOAD + LORA_REPEAT_TRAILER;
    return loraChannelWait(_air(_air_user, loraChannelPacketBytes(frame, LORA_CH_PATH_ALLOW)), floor_ms);
  }
  // How long a message may take to arrive whole: on the channel its frames come a channel wait apart, so the window holds
  // them all, never shorter than LORA_REASSEMBLY_MS.
  uint32_t reassemblyMs(const Peer& p, bool channel) const {
    if (!channel) return LORA_REASSEMBLY_MS;
    const uint32_t w = (uint32_t)(p.count + 1) * channelWait(LORA_FRAME_GAP_MS);
    return w > LORA_REASSEMBLY_MS ? w : LORA_REASSEMBLY_MS;
  }

  bool takeBudget(uint32_t now) {
    if (!_tok_init) { _tok_init = true; _tok = LORA_UNVERIFIED_PER_MIN * 15000; _tok_ms = now; }
    uint32_t dt = now - _tok_ms;
    _tok_ms = now;
    // thousandths of a token: dt ms at 4 a minute is dt/15 of them; capped at one minute's worth
    const uint32_t cap = LORA_UNVERIFIED_PER_MIN * 15000;
    const uint32_t add = dt > 60000 ? cap : dt * LORA_UNVERIFIED_PER_MIN / 4;
    _tok = _tok + add > cap ? cap : _tok + add;
    if (_tok < 15000) return false;
    _tok -= 15000;
    return true;
  }

private:
  Peer _p[LORA_PEERS];
  Counts _c;
  LastIncomplete _last_inc = { 0, 0, 0, false };
  uint32_t _next_send = 0, _tok = 0, _tok_ms = 0;
  AirtimeFn _air = nullptr;
  void* _air_user = nullptr;
  bool _tok_init = false;

  static uint8_t fullMask(uint8_t cnt) { return cnt >= 8 ? 0xFF : (uint8_t)((1u << cnt) - 1); }

  Peer* find(const uint8_t key[32]) {
    for (Peer& p : _p) if (p.used && memcmp(p.key, key, 32) == 0) return &p;
    return nullptr;
  }

  Peer* peerFor(const uint8_t key[32], uint32_t now) {
    Peer* oldest = nullptr;
    for (Peer& p : _p) {
      if (p.used && memcmp(p.key, key, 32) == 0) return &p;
      if (!p.used) { if (!oldest || oldest->used) oldest = &p; }
      else if (!oldest || (oldest->used && (int32_t)(p.last_ms - oldest->last_ms) < 0)) oldest = &p;
    }
    if (oldest->used) _c.evicted++;   // its results stay cached or owed: the manager asks with job.get
    clear(*oldest);
    oldest->used = true;
    memcpy(oldest->key, key, 32);
    oldest->path_len = PATH_UNKNOWN;
    oldest->last_ms = now;
    return oldest;
  }

  // A message incomplete at its deadline: the sender hears which frames arrived, so it re-sends only those.
  void partsMissing(Peer& p, uint32_t now) {
    _c.incomplete++;
    if (p.channel) { freeRx(p); return; }   // only the manager can know its message is incomplete
    char m[96];
    const int n = snprintf(m, sizeof(m), "{\"v\":1,\"id\":\"\",\"status\":\"busy\",\"error\":\"parts-missing\",\"xid\":%u,\"have\":%u}",
                           p.xid, p.have);
    const uint8_t xid = p.xid;
    freeRx(p);
    if (n > 0 && (size_t)n < sizeof(m)) {
      p.xid = xid;
      queueReply(p, m, (size_t)n, false, now);
    }
  }

  void freeRx(Peer& p) {
    if (p.rx) { wipe(p.rx, p.rx_cap); free(p.rx); }   // a config.apply carries passwords
    p.rx = nullptr; p.have = 0; p.count = 0; p.complete = false; p.last_len = 0; p.rx_channel = false;
  }
  void freeTx(Peer& p) {
    if (p.tx) { wipe(p.tx, p.tx_len); free(p.tx); }
    p.tx = nullptr; p.tx_len = 0; p.tx_off = 0;
  }
  void clear(Peer& p) {
    freeRx(p);
    freeTx(p);
    wipe(&p, sizeof(p));
    p.path_len = PATH_UNKNOWN;
  }
};

// What a request may run over this link: an operation stays off LoRa until it is named here (LORA_MANAGEMENT.md section 2).
// No secret or sensitive operation is ever named: key material never goes on the air, and there is no nonce handshake.
// The four update operations (UPD_LORA builds only, LORA_UPDATES.md sections 3 to 5) are safe here: a manifest is public and
// carries its own release signature, an offer is a signed request, and the transfer token it answers travels only point to
// point, encrypted to the one peer that asked. They are not on the channel (loraChannelOpAllowed): an offer is never a group
// message.
inline bool loraOpAllowed(const char* op) {
  static const char* const OPS[] = {"hello", "status.get", "config.schema", "config.get", "config.apply", "deployment.get",
                                    "job.get", "job.list", "job.ack", "job.cancel", "job.confirm", "posture.set", "device.reboot", "report.now",
                                    "standing.put", "standing.list", "standing.remove", "region.list", "region.put",
                                    "region.remove", "region.flood", "region.home", "region.default", "report.list", "report.ack",
                                    "net.restart"};
  for (const char* o : OPS) if (strcmp(o, op) == 0) return true;
#if defined(UPD_LORA)
  static const char* const UPD[] = {"update.manifest", "update.manifest.part", "update.offer", "update.status"
#ifdef UPD_FLOOR_RECOVER
                                    , "update.floor.recover"   // a signed request, as the offer is; never on the channel
#endif
                                    };
  for (const char* o : UPD) if (strcmp(o, op) == 0) return true;
#endif
  return false;
}

// The channel carries only results that say nothing beyond the job (LORA_MANAGEMENT.md section 3.2): every member can read them.
inline bool loraChannelOpAllowed(const char* op) {
  // region.list is not here: it reads back the whole tree. The region changes are, as config.apply is: each answers the
  // change and its job. device.reboot answers nothing at all; over LoRa it reboots 60 s after its answer, as posture.set does.
  static const char* const OPS[] = {"config.apply", "job.get", "job.ack", "job.cancel", "job.confirm", "posture.set", "report.now",
                                    "region.put", "region.remove", "region.flood", "region.home", "region.default",
                                    "device.reboot", "net.restart"};
  for (const char* o : OPS) if (strcmp(o, op) == 0) return true;
  return false;
}

// Where the mesh hands a frame: set by the role's interface. secret is the pairwise secret the datagram was decrypted with.
struct LoraSink {
  void (*fn)(void* user, const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len, const uint8_t* frame,
             size_t n) = nullptr;
  void* user = nullptr;
};
inline LoraSink& loraSink() {
  static LoraSink s;
  return s;
}

// The server roles have no channel table: the mesh asks the interface for the bound channel's key, and hands it what it hears.
struct LoraChannelSink {
  bool (*key)(void* user, uint8_t out[16]) = nullptr;
  bool (*frame)(void* user, const uint8_t* data, size_t n) = nullptr;   // true: addressed to this node
  bool (*ping_ok)(void* user) = nullptr;   // the Repeater answers a channel ping only while this says the device is enrolled and bound
  void* user = nullptr;
};
inline LoraChannelSink& loraChannelSink() {
  static LoraChannelSink s;
  return s;
}

// The way back from a received datagram's route, as a direct path, or PATH_UNKNOWN: a flood's hops reversed, none for a neighbour.
inline uint8_t loraReplyPath(bool flood, uint8_t hash_size, uint8_t hops, const uint8_t* path, uint8_t* out, size_t cap) {
  if (hops == 0) return 0;
  if (!flood || (size_t)hops * hash_size > cap) return LoraLink::PATH_UNKNOWN;
  for (uint8_t i = 0; i < hops; i++) memcpy(out + (size_t)i * hash_size, path + (size_t)(hops - 1 - i) * hash_size, hash_size);
  return (uint8_t)(((hash_size - 1) << 6) | hops);
}

}  // namespace Iface
