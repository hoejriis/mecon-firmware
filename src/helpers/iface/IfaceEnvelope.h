#pragma once
// Request parsing and result/event serialization for the three envelope shapes (DEVICE_INTERFACE.md section 3).
#include "IfaceJson.h"

namespace Iface {

const int INTERFACE_MAJOR = 1;
const size_t ID_MAX = 32;
const size_t OP_MAX = 32;

// The room an event takes around its data, at its longest (writeEvent, then Provenance::sign with no extra members):
// the envelope with every number at its widest, the stream's name apart; and what the signature adds, the closing NUL
// included. A buffer for a signed event of data_len bytes of data and a name of name_len needs
// EVENT_ENVELOPE_FIXED + name_len + data_len + EVENT_SIGN_ROOM bytes.
const size_t EVENT_ENVELOPE_FIXED =
    sizeof("{\"v\":99,\"ev\":\"\",\"seq\":4294967295,\"epoch\":4294967295,\"ts\":-9223372036854775808,\"data\":}") - 1;
const size_t SIG_MEMBER = 9 + 88 + 2;   // ,"usig":"  + 88 base64 characters + "}
const size_t EVENT_SIGN_ROOM = sizeof(",\"usig_boot\":4294967295,\"usig_seq\":4294967295") - 1 + SIG_MEMBER + 1;

enum Status {
  ST_OK = 0,
  ST_REFUSED,              // not authorized; nothing ran
  ST_INVALID,              // malformed or bad arguments; nothing ran
  ST_UNKNOWN_OP,
  ST_UNSUPPORTED_VERSION,
  ST_BUSY,                 // a bound was reached; retry later
  ST_FAILED                // ran and failed; "error" says why
};
const char* statusName(Status s);

// What a result answers, named inside it before it is signed (AUTHORITY.md section 3.4): the operation, and the job id of a
// signed request. Empty op: the request was not understood far enough to name one.
struct Answering {
  char op[OP_MAX + 1];
  bool has_job;
  uint32_t job;
  char issuer[13];   // the issuer's instance id, its first 6 bytes in hex, for a request with a job id; else ""
  void clear() { op[0] = 0; has_job = false; job = 0; issuer[0] = 0; }
};

struct Request {
  char id[ID_MAX + 1];
  char op[OP_MAX + 1];
  bool has_id;     // false: the id could not be trusted, so a reply cannot echo it
  int args;        // token index of the "args" object, -1 when absent
};

// ST_OK when req is filled in and the request may be dispatched. Anything else is the status to answer with;
// req.has_id says whether the answer can carry the id. Checks in order: JSON, id, v, auth, op, args.
Status parseRequest(JsonDoc& doc, const char* msg, size_t len, Request& req);

// Writers return the byte count, or -1 when buf is too small (never a truncated message).
// result_json / data_json are complete JSON objects produced by the caller, or null for {}.
int writeResult(char* buf, size_t cap, const char* id, Status st, const char* result_json, const char* error);
// The id a written result answers (`id` holds ID_MAX + 1); empty if msg does not start as writeResult starts one.
void resultIdOf(const char* msg, size_t len, char* id);
// The one refusal with a result: the mark is what the caller needs to continue, and deployment.get shows it to anyone.
// writeResult never writes a result beside a status other than ok, so a handler's data cannot leak with a refusal.
int writeReplayRefusal(char* buf, size_t cap, const char* id, uint32_t mark);
// The other: a busy answer that says when to try again, {"result":{"wait_s":n}} (a handler sets OpContext::wait_s).
int writeBusyWait(char* buf, size_t cap, const char* id, const char* error, uint32_t wait_s);
int writeEvent(char* buf, size_t cap, const char* ev, uint32_t seq, uint32_t epoch, bool ts_known, int64_t ts,
               const char* data_json);

}  // namespace Iface
