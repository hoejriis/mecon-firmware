#pragma once
// Operation table and dispatcher. Authorization is injected and runs before any handler, so the privilege
// engine (src/helpers/cli) can decide with the caller's real context. DEVICE_INTERFACE.md sections 4 and 6.
#include "IfaceCache.h"
#include "IfaceEnvelope.h"

namespace Iface {

// PRIV_UPDATE: the update class of the privilege table (UPDATES.md section 5). PRIV_REBOOT: its reboot class, which an
// unsigned local caller keeps on an enrolled device (AUTHORITY.md section 9).
enum Priv { PRIV_READ, PRIV_WRITE, PRIV_ADMIN, PRIV_UPDATE, PRIV_REBOOT, PRIV_DESTRUCTIVE };   // PRIV_DESTRUCTIVE: device.reset

struct OpContext {
  const Request* req;
  const JsonDoc* doc;     // for reading req->args
  JsonWriter* out;        // positioned inside the "result" object: write members only
  const char* error;      // a handler returning ST_FAILED sets a short reason here
  void* user;
  uint32_t wait_s;        // a handler answering ST_BUSY sets the seconds until it may be retried: the answer carries {"wait_s":n}
};
typedef Status (*OpHandler)(OpContext& ctx);

// When hello offers an operation the build has. The ones after OFFER_NEVER are asked of the transport (its offers()), where the
// role or the wiring decides at run time.
enum Offer : uint8_t {
  OFFER_ALWAYS, OFFER_NEVER, OFFER_IF_RF, OFFER_IF_CONTINUITY, OFFER_IF_REGIONS, OFFER_IF_NEIGHBOURS, OFFER_IF_ROOM, OFFER_IF_RAW_TX
};

struct OpEntry {
  const char* name;
  OpHandler handler;
  Priv priv;
  bool mutating;   // changes state: its ok or failed result is kept, so a retried request does not run it twice
  Offer offer;     // left out: always
};

// True to allow. A null callback refuses everything: an unwired dispatcher fails closed.
typedef bool (*AuthFn)(void* user, const OpEntry& op, const Request& req);

// Optional: the error code a refusal carries (the contract's spelling), or nullptr for none. Asked only after the
// AuthFn refused, so it can say why.
typedef const char* (*DenyFn)(void* user);

class Dispatcher {
public:
  Dispatcher(const OpEntry* table, size_t n, AuthFn auth, void* auth_user, void* handler_user = nullptr)
    : _t(table), _n(n), _auth(auth), _auth_user(auth_user), _handler_user(handler_user) {}

  // A second table, searched after the first: the operations of this transport alone (SharedOps.h).
  void setMoreOps(const OpEntry* table, size_t n) { _more = table; _more_n = n; }
  void setDenyReason(DenyFn f) { _deny = f; }
  // Operations this link does not carry answer unknown-op, as an operation absent from its hello does.
  void setOpFilter(bool (*f)(const char* op)) { _filter = f; }
  // Receives the operation name of each request that parses, for the result to name (Provenance).
  void setAnswering(Answering* a) { _ans = a; }
  // Who is asking, for the result cache: a stored result is handed back only to the caller that produced it.
  void setCaller(uint8_t caller) { _caller = caller; }

  // Handles one complete request message and writes the response envelope into out. Returns its length, or -1
  // when even an error response does not fit out (the caller then answers busy through its own channel).
  // With a cache, a duplicate id returns the stored response without running the handler, after rechecking the
  // caller's current authority; a duplicate whose response is no longer kept gets failed / result-expired. Only the ok and failed responses of mutating operations are kept:
  // a read, or a request that did not run, is simply evaluated again.
  int handle(const char* msg, size_t len, char* out, size_t cap, ResultCache* cache);

private:
  bool (*_filter)(const char* op) = nullptr;
  int handleWith(JsonDoc& doc, const char* msg, size_t len, char* out, size_t cap, ResultCache* cache);
  const OpEntry* find(const char* name) const;
  const OpEntry* _more = nullptr; size_t _more_n = 0;
  const OpEntry* _t; size_t _n; AuthFn _auth; void* _auth_user; void* _handler_user; DenyFn _deny = nullptr; Answering* _ans = nullptr;
  uint8_t _caller = 0;
};

}  // namespace Iface
