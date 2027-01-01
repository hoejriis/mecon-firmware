#include "IfaceDispatch.h"
#include "../HeapWatch.h"
#include <new>
#include <stdlib.h>
#include <string.h>

namespace Iface {

const OpEntry* Dispatcher::find(const char* name) const {
  for (size_t i = 0; i < _n; i++)
    if (strcmp(_t[i].name, name) == 0) return &_t[i];
  for (size_t i = 0; i < _more_n; i++)
    if (strcmp(_more[i].name, name) == 0) return &_more[i];
  return nullptr;
}

int Dispatcher::handle(const char* msg, size_t len, char* out, size_t cap, ResultCache* cache) {
  RequestDoc* pdoc = new (std::nothrow) RequestDoc();   // off the stack (see RequestDoc)
  if (!pdoc) return writeResult(out, cap, "", ST_BUSY, nullptr, "no-memory");
  int n = handleWith(*pdoc, msg, len, out, cap, cache);
  delete pdoc;
  return n;
}

int Dispatcher::handleWith(JsonDoc& doc, const char* msg, size_t len, char* out, size_t cap, ResultCache* cache) {
  Request req;
  Status st = parseRequest(doc, msg, len, req);
  const char* id = req.has_id ? req.id : "";
  if (_ans && st == ST_OK) { strncpy(_ans->op, req.op, sizeof(_ans->op) - 1); _ans->op[sizeof(_ans->op) - 1] = 0; }
  const char* err = nullptr;
  int n = -1;
  uint32_t wait_s = 0;
  if (st == ST_OK && _filter && !_filter(req.op)) return writeResult(out, cap, id, ST_UNKNOWN_OP, nullptr, nullptr);

  if (st == ST_OK && cache) {
    const char* data; size_t dl;
    ResultCache::Lookup l = cache->find(req.id, req.op, &data, &dl, _caller);
    // The id holds another operation's result: never hand it to this one, and never run this one under it.
    if (l == ResultCache::CONFLICT) return writeResult(out, cap, id, ST_INVALID, nullptr, "id-in-use");
    if (l != ResultCache::MISS) {
      // A duplicate runs nothing; it is checked against the caller's authority as it is now, so withdrawn
      // authority is not bypassed by replaying an id. Roster or authority changes do not clear the cache.
      const OpEntry* dop = find(req.op);
      if (dop && (!_auth || !_auth(_auth_user, *dop, req)))
        return writeResult(out, cap, id, ST_REFUSED, nullptr, _deny ? _deny(_auth_user) : nullptr);
      if (l == ResultCache::EXPIRED) return writeResult(out, cap, id, ST_FAILED, nullptr, "result-expired");
      if (dl >= cap) return -1;
      memcpy(out, data, dl); out[dl] = 0;
      return (int)dl;
    }
  }

  const OpEntry* op = nullptr;
  if (st == ST_OK) {
    op = find(req.op);
    if (!op) st = ST_UNKNOWN_OP;
    else if (!_auth || !_auth(_auth_user, *op, req)) {
      st = ST_REFUSED;
      err = _deny ? _deny(_auth_user) : nullptr;
    }
    else {
      JsonWriter w(out, cap);
      OpContext ctx = { &req, &doc, &w, nullptr, _handler_user, 0 };
      w.beginObject();
      w.key("v"); w.num(INTERFACE_MAJOR);
      w.key("id"); w.str(req.id);
      w.key("status"); w.str("ok");
      w.key("result"); w.beginObject();
      {
        HeapScope hs(op->name);   // what the operation leaves on the heap, by its name (HeapWatch.h)
        st = op->handler(ctx);
      }
      w.endObject();
      w.endObject();
      if (st == ST_OK && w.ok() && w.balanced()) n = (int)w.size();
      else {
        // an overflowing or unbalanced result is never sent: the handler ran, so it failed
        if (st == ST_OK || !w.ok()) { st = ST_FAILED; err = "result-too-large"; }
        else err = ctx.error;
        if (st == ST_BUSY && ctx.wait_s) wait_s = ctx.wait_s;
      }
      if (st == ST_FAILED && !err) err = ctx.error ? ctx.error : "failed";
    }
  }
  if (n < 0) n = wait_s ? writeBusyWait(out, cap, id, err, wait_s) : writeResult(out, cap, id, st, nullptr, err);
  if (n > 0 && cache && op && op->mutating && (st == ST_OK || st == ST_FAILED))
    cache->store(req.id, req.op, out, (size_t)n, _caller);
  return n;
}

}  // namespace Iface
