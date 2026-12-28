#pragma once
// The debug stream and debug.list (docs/contract/DEBUG.md): who may read the debug ring, the feed that sends it to the
// stream's subscribers, and the paged read. The role glue (ConsoleIface, MeconIface) owns the transports and the
// contexts; this file owns the rule and the shapes, so both read the same on every role.
#include <stdint.h>
#include <stddef.h>
#include "IfaceDispatch.h"
#include "../DebugRing.h"
#include "../cli/CliPolicy.h"

namespace Iface {

// Whether a request may read the debug ring (DEBUG.md section 1). `req`: the request's context, the signed principal
// when it was signed. `link`: the transport's own context, before any signature replaced it. `cls`: the class of what is
// read (posture for the stream and debug.list). `enrolled`: the device holds a Deployment record (DeployAuth::enrolled(),
// not the contexts' own flag, which only the command-line gate sets). Null when allowed, otherwise the refusal's reason, in the CLI's words:
// - the link must be one that may carry private data by itself: the cable, BLE with the device's own PIN, a TLS-verified
//   broker session; never LoRa, the Ethernet console, the open TCP port, an unverified broker or a default-PIN BLE link;
// - on a device in a Deployment, only a request a member signed (`enrolled-unsigned` otherwise), the cable included, and
//   a local unlock does not stand in for it;
// - on a device in no Deployment, the cable only (`untrusted-transport` elsewhere).
// *caller gets the audit caller of a refusal.
const char* debugRefusal(const Cli::Context& req, const Cli::Context& link, bool enrolled, uint8_t cls, uint8_t* caller);

// A refusal is audited like any other (DEBUG.md section 1).
void auditDebugRefusal(uint32_t ts, uint8_t caller);

// The stream's feed: one cursor into the ring for the whole device, so each event is built once and goes, with the same
// (epoch, seq), to every transport subscribed. The ring is its queue: at most RATE events a second (a burst of RATE),
// and an entry overwritten before it could be sent is dropped and counted in `dropped` of the next event.
// replay(): a new subscription: from the oldest entry of this boot again, the entries written before marked history.
const uint32_t DEBUG_RATE = 20;
struct DebugFeed {
  uint32_t tokens = DEBUG_RATE, last_ms = 0;
  uint32_t next = 0;           // the seq of the next entry to send
  uint32_t replay_end = 0;     // entries before it are history
  uint32_t dropped = 0;
  void skip() { next = Debug::written(); replay_end = next; dropped = 0; }   // nobody listens: what is written is history
  void replay() { next = Debug::oldest(); replay_end = Debug::written(); }
  // The next entry to send now, or null (none, or over the rate). *history and *dropped go with it.
  const Debug::Entry* poll(uint32_t now, bool* history, uint32_t* dropped_out);
};

// One debug event's data: the entry's object (Debug::format) with "dropped". Its length, or -1.
const size_t DEBUG_DATA_MAX = Debug::FORMAT_MAX + 24;
int formatDebugData(char* out, size_t cap, const Debug::Entry& e, bool history, uint32_t dropped);

// debug.list {"boot":"this"|"previous","from"}: the ring's entries, oldest first, as many as fit DEBUG_LIST_BUDGET
// bytes (one at least), and `next`: the `from` of the next page, or null. `refusal` is debugRefusal for the request.
const size_t DEBUG_LIST_BUDGET = 900;
Status opDebugList(OpContext& c, const char* refusal);

}  // namespace Iface
