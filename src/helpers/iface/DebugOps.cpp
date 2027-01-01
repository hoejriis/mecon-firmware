#include "DebugOps.h"

#include <stdio.h>
#include <string.h>

#include "IfaceJson.h"
#include "../AuditLog.h"
#include "../cli/MeconCli.h"

// Size over speed, as in DebugRing.cpp.
#pragma GCC optimize("Os")

namespace Iface {

const char* debugRefusal(const Cli::Context& req, const Cli::Context& link, bool enrolled, uint8_t cls, uint8_t* caller) {
  // The link by itself, with no Deployment record and no unlock in the way: may it carry private data?
  Cli::Context bare = link;
  bare.enrolled = false;
  bare.unlocked = false;
  const Cli::Verdict lv = Cli::decide(bare, Cli::C_PRIVATE);
  *caller = lv.caller;
  if (!lv.allow) return Cli::reasonName(lv.reason);
  // A device in no Deployment answers the cable only, a signed request too: it has no member to have signed it.
  if (!enrolled && Cli::principalOf(link) != Cli::P_CABLE) return Cli::reasonName(Cli::R_UNTRUSTED);
  const Cli::Verdict rv = Cli::decide(req, cls);
  if (Cli::principalOf(req) == Cli::P_SIGNED) {
    *caller = rv.caller;
    return rv.allow ? nullptr : Cli::reasonName(rv.reason);
  }
  if (enrolled) return Cli::reasonName(Cli::R_ENROLLED);   // a key, not the cable, on an enrolled device
  return rv.allow ? nullptr : Cli::reasonName(rv.reason);
}

void auditDebugRefusal(uint32_t ts, uint8_t caller) {
  Posture::audit().add(ts, Posture::EV_REFUSED, caller, Posture::W_DEBUG);
}

const Debug::Entry* DebugFeed::poll(uint32_t now, bool* history, uint32_t* dropped_out) {
  const uint32_t refill = (now - last_ms) * DEBUG_RATE / 1000;
  if (refill) {
    tokens = tokens + refill > DEBUG_RATE ? DEBUG_RATE : tokens + refill;
    last_ms = now;
  }
  const uint32_t first = Debug::oldest();
  if (next < first) { dropped += first - next; next = first; }   // overwritten before it was sent
  while (next < Debug::written()) {
    const Debug::Entry* e = Debug::at(next);
    if (!e) { dropped++; next++; continue; }
    if (!tokens) return nullptr;   // the ring holds it until the rate allows
    tokens--;
    *history = next < replay_end;
    *dropped_out = dropped;
    dropped = 0;
    next++;
    return e;
  }
  return nullptr;
}

int formatDebugData(char* out, size_t cap, const Debug::Entry& e, bool history, uint32_t dropped) {
  const int n = Debug::format(out, cap, e, history);
  if (n < 2) return -1;
  const int m = snprintf(out + n - 1, cap - (size_t)(n - 1), ",\"dropped\":%lu}", (unsigned long)dropped);
  return m > 0 && (size_t)(n - 1 + m) < cap ? n - 1 + m : -1;
}

Status opDebugList(OpContext& c, const char* refusal) {
  if (refusal) { c.error = refusal; return ST_REFUSED; }
  const JsonDoc& d = *c.doc;
  char boot[10] = "this";
  const int bt = c.req->args >= 0 ? jsonFind(d, c.req->args, "boot") : -1;
  if (bt >= 0 && !jsonGetString(d, bt, boot, sizeof(boot), CS_NAME, 1)) { c.error = "bad-boot"; return ST_INVALID; }
  const bool previous = strcmp(boot, "previous") == 0;
  if (!previous && strcmp(boot, "this") != 0) { c.error = "bad-boot"; return ST_INVALID; }
  int64_t from = 0;
  const int ft = c.req->args >= 0 ? jsonFind(d, c.req->args, "from") : -1;
  if (ft >= 0 && !jsonGetInt(d, ft, 0, 0x7fffffff, &from)) { c.error = "bad-from"; return ST_INVALID; }
  JsonWriter& w = *c.out;
  w.key("boot"); w.str(previous ? "previous" : "this");
  // this boot: `from` is a seq (the oldest still held when it is older); the boot before: an index into its entries
  uint32_t i = (uint32_t)from, end = previous ? Debug::beforeCount() : Debug::written();
  if (!previous && i < Debug::oldest()) i = Debug::oldest();
  w.key("entries"); w.beginArray();
  size_t used = 0;
  char buf[Debug::FORMAT_MAX];
  for (; i < end; i++) {
    const Debug::Entry* e = previous ? Debug::beforeAt(i) : Debug::at(i);
    if (!e) continue;
    const int n = Debug::format(buf, sizeof(buf), *e, false);
    if (n < 0) continue;
    if (used && used + (size_t)n + 1 > DEBUG_LIST_BUDGET) break;
    w.raw(buf, (size_t)n);
    used += (size_t)n + 1;
  }
  w.endArray();
  w.key("next"); if (i < end) w.unum(i); else w.null();
  return ST_OK;
}

}  // namespace Iface
