#include "AuditOps.h"

#include <string.h>

#include "IfaceJson.h"
#include "CliRunOps.h"
#include "Streams.h"
#include "../Posture.h"
#include "../cli/CliPolicy.h"

namespace Iface {

Status opAuditList(OpContext& c, bool (*allow)(void* user, uint8_t cls), void* user) {
  if (!allow || !allow(user, Cli::C_POSTURE)) { c.error = "not-permitted"; return ST_REFUSED; }
  const JsonDoc& d = *c.doc;
  // "kind": "ring" (the default) or "cli.run", the record of cli.run lines with their masked arguments (CliRunOps.h).
  char kind[12] = "ring";
  const int kt = c.req->args >= 0 ? jsonFind(d, c.req->args, "kind") : -1;
  if (kt >= 0 && !jsonGetString(d, kt, kind, sizeof(kind), CS_NAME, 1)) return ST_INVALID;
#ifndef MECON_NO_CLI_RUN
  const bool lines = strcmp(kind, "cli.run") == 0;
#else
  const bool lines = false;   // no cli.run in this build, so no record of it: the kind is invalid
#endif
  if (!lines && strcmp(kind, "ring") != 0) return ST_INVALID;
  int64_t cursor = 0;
  const int ct = c.req->args >= 0 ? jsonFind(d, c.req->args, "cursor") : -1;
  if (ct >= 0 && !jsonGetInt(d, ct, 0, lines ? CLI_RUN_LOG_MAX : Posture::AuditRing::CAPACITY, &cursor)) return ST_INVALID;
  const unsigned page = lines ? CLI_RUN_LOG_MAX : AUDIT_PAGE;
  int64_t limit = page;
  const int lt = c.req->args >= 0 ? jsonFind(d, c.req->args, "limit") : -1;
  if (lt >= 0 && !jsonGetInt(d, lt, 1, page, &limit)) return ST_INVALID;
#ifndef MECON_NO_CLI_RUN
  if (lines) return writeCliRunLog(c, cursor, limit);
#endif
  const Posture::AuditRing& r = Posture::audit();
  const unsigned total = r.n;
  JsonWriter& w = *c.out;
  w.key("total"); w.unum(total);
  w.key("entries"); w.beginArray();
  unsigned i = (unsigned)cursor;
  for (; i < total && i < (unsigned)(cursor + limit); i++) {
    const Posture::AuditEntry& a = r.e[total - 1 - i];   // e[n-1] is the newest
    w.beginObject();   // the logs stream's names, as formatLogData writes them
    w.key("ts"); if (a.ts >= 1704067200) w.unum(a.ts); else w.null();
    w.key("event"); w.str(Posture::AuditRing::eventName(a.event));
    w.key("caller"); w.str(Posture::AuditRing::callerName(a.caller));
    w.key("what"); w.str(Posture::AuditRing::whatName(a.event, a.what));
    w.key("count"); w.unum(a.count);
    w.endObject();
  }
  w.endArray();
  w.key("next");
  if (i < total) w.unum(i); else w.null();
  return ST_OK;
}

}  // namespace Iface
