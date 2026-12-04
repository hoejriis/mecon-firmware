#include "CliRunOps.h"

#ifndef MECON_NO_CLI_RUN   // compiled out where the flash is full

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "IfaceJson.h"
#include "Wipe.h"
#include "../AuditLog.h"
#include "../cli/CliEngine.h"

namespace Iface {

const char CLI_RUN_CUT[] = " [cut]";

namespace {

// Lines whose last argument is secret whatever the role's settings table says (CommonCLI, the Companion's CLI, the
// network commands): %u is a profile number, %s the secret to the end of the line.
const char* const SECRET_LINES[] = {
  "password %s",
  "set guest.password %s",
  "set wifi.pwd %s",
  "set wifi.profile %u pwd %s",
  "set mqtt.profile %u pwd %s",
  "set mqtt.profile %u user %s",
  "set prv.key %s",
  "set bridge.secret %s",
  "set pin %s",
};

// Whether `line` has the shape of the printf format `fmt` up to its %s: literal text (a space matching one or more spaces),
// %u one or more digits. On a match, *rest is where the %s value starts in line.
bool shapeOf(const char* fmt, const char* line, const char** rest) {
  const char* p = line;
  for (const char* f = fmt; *f; f++) {
    if (f[0] == '%' && f[1] == 's') {
      *rest = p;
      return true;
    }
    if (f[0] == '%' && f[1] == 'u') {
      if (*p < '0' || *p > '9') return false;
      while (*p >= '0' && *p <= '9') p++;
      f++;
      continue;
    }
    if (*f == ' ') {
      if (*p != ' ') return false;
      while (*p == ' ') p++;
      continue;
    }
    if (*p != *f) return false;
    p++;
  }
  return false;   // a format with no %s has no secret
}

bool secretAt(const char* fmt, const char* line, const char** rest) {
  return fmt && shapeOf(fmt, line, rest) && **rest;
}

// Whether the line starts with these words, a space in `words` matching any run of spaces, and ends or goes on with a space
// after them (the way the handlers split a line into parts).
bool startsWords(const char* line, const char* words) {
  const char* p = line;
  for (const char* w = words; *w; w++) {
    if (*w == ' ') {
      if (*p != ' ') return false;
      while (*p == ' ') p++;
    } else if (*p++ != *w) {
      return false;
    }
  }
  return *p == 0 || *p == ' ';
}

// A line that reboots before it can answer: the servers run any line that starts with `reboot` or `clkreboot`, the
// Companion the exact `reboot`.
bool reboots(const char* line) { return memcmp(line, "reboot", 6) == 0 || memcmp(line, "clkreboot", 9) == 0; }

// Every occurrence of the secret in the reply becomes "***" (CommonCLI's `password` echoes the new password).
void scrub(char* reply, size_t cap, const char* secret, size_t n) {
  if (!n) return;
  for (char* hit = strstr(reply, secret); hit; hit = strstr(hit + 3, secret)) {
    const size_t tail = strlen(hit + n);
    if ((size_t)(hit - reply) + 3 + tail + 1 > cap) { *hit = 0; return; }
    memmove(hit + 3, hit + n, tail + 1);
    memcpy(hit, "***", 3);
  }
}

void record(const CliRunHost& h, uint8_t caller, uint8_t cls, const char* outcome, const char* masked) {
  CliRunEntry e;
  memset(&e, 0, sizeof(e));
  e.ts = h.now;
  e.caller = caller;
  e.cls = cls;
  e.outcome = outcome;
  snprintf(e.issuer, sizeof(e.issuer), "%s", h.issuer ? h.issuer : "");
  snprintf(e.line, sizeof(e.line), "%s", masked);
  cliRunLog().add(e);
}

}  // namespace

bool cliRunMask(const char* line, const KeyDef* keys, size_t nkeys, char* out, size_t cap, const char** secret,
                size_t* secret_len) {
  while (*line == ' ') line++;
  const char* rest = nullptr;
  bool found = false;
  for (const char* f : SECRET_LINES)
    if (secretAt(f, line, &rest)) { found = true; break; }
  for (size_t i = 0; !found && keys && i < nkeys; i++)
    if ((keys[i].flags & KF_WRITE_ONLY) && secretAt(keys[i].set_line, line, &rest)) found = true;
  if (!found) {
    snprintf(out, cap, "%s", line);
    return false;
  }
  snprintf(out, cap, "%.*s***", (int)(rest - line), line);
  if (secret) *secret = rest;
  if (secret_len) *secret_len = strlen(rest);
  return true;
}

void CliRunLog::add(const CliRunEntry& e) {
  if (!_e) _e = new (std::nothrow) CliRunEntry[CLI_RUN_LOG_MAX];
  if (!_e) return;   // no memory: the audit ring's entry still says a line ran
  _e[_head] = e;
  _head = (_head + 1) % CLI_RUN_LOG_MAX;
  if (_n < CLI_RUN_LOG_MAX) _n++;
}

void CliRunLog::clear() {
  if (_e) wipe(_e, sizeof(CliRunEntry) * CLI_RUN_LOG_MAX);
  _n = 0;
  _head = 0;
}

CliRunLog& cliRunLog() {
  static CliRunLog log;
  return log;
}

Status writeCliRunLog(OpContext& c, int64_t cursor, int64_t limit) {
  const CliRunLog& log = cliRunLog();
  const unsigned total = log.count();
  JsonWriter& w = *c.out;
  w.key("total"); w.unum(total);
  w.key("lines"); w.beginArray();
  unsigned i = (unsigned)cursor;
  for (; i < total && i < (unsigned)(cursor + limit); i++) {
    const CliRunEntry& e = log.newest(i);
    w.beginObject();
    w.key("ts"); if (e.ts >= 1704067200) w.unum(e.ts); else w.null();
    w.key("caller"); w.str(Posture::AuditRing::callerName(e.caller));
    w.key("issuer"); if (e.issuer[0]) w.str(e.issuer); else w.null();
    w.key("class"); w.str(Cli::className(e.cls));
    w.key("outcome"); w.str(e.outcome);
    w.key("line"); w.str(e.line);
    w.endObject();
  }
  w.endArray();
  w.key("next");
  if (i < total) w.unum(i); else w.null();
  return ST_OK;
}

Status opCliRun(OpContext& c, const CliRunHost& h) {
  const JsonDoc& d = *c.doc;
  const int tl = c.req->args >= 0 ? jsonFind(d, c.req->args, "line") : -1;
  char line[CLI_RUN_LINE_MAX + 1];
  if (tl < 0 || !jsonGetString(d, tl, line, sizeof(line), CS_ANY, 1)) return ST_INVALID;
  const char* cmd = line;   // as the console's handlers see it: leading spaces dropped
  while (*cmd == ' ') cmd++;
  // The Companion app's "xx|" reply prefix is the app's framing, not a console line: the handlers strip it before their
  // own gate, so a prefixed line would be classed here as something other than what runs.
  if (!*cmd || (strlen(cmd) > 4 && cmd[2] == '|')) { wipe(line, sizeof(line)); c.error = "invalid-line"; return ST_INVALID; }
  char masked[CLI_RUN_LINE_MAX + 4];
  const char* secret = nullptr;
  size_t secret_len = 0;
  cliRunMask(cmd, h.keys, h.nkeys, masked, sizeof(masked), &secret, &secret_len);
  const Cli::Resolved r = Cli::resolve(cmd, h.role);
  const uint8_t caller = Cli::decide(h.ctx, Cli::C_READ).caller;   // the audit's "who" for this principal on its transport
  const char* refusal = nullptr;
  // Only a member's signature runs a line here, whatever the transport (an enrolled device has refused an unsigned
  // request before the operation; a standalone one answers here).
  if (h.ctx.auth != Cli::A_SIGNED) refusal = "signature-required";
  else if (r.cls == Cli::C_SECRET) refusal = "secret-class";
  else if (r.cls == Cli::C_REBOOT || reboots(cmd)) refusal = "reboots";
  else if (startsWords(cmd, "region load")) refusal = "multi-line";
  if (refusal) {
    Posture::recordRefusal(h.now, caller, r.what != Posture::W_NONE ? r.what : Posture::W_CLI);
    record(h, caller, r.cls, refusal, masked);
    wipe(line, sizeof(line));
    c.error = refusal;
    return ST_REFUSED;
  }
  const size_t cap = CLI_RUN_REPLY_MAX + 2;   // one more than the bound: a reply that reaches it was longer
  char* reply = static_cast<char*>(malloc(cap));
  if (!reply) { wipe(line, sizeof(line)); c.error = "no-memory"; return ST_BUSY; }
  reply[0] = 0;
  // The console's own gate, with the context the console builds for this caller: a refusal is audited there and answered
  // with its reason, and nothing runs. Allowed, the line runs through the role's handler, which gates it once more.
  Cli::Outcome o;
  const bool answered = Cli::gate(cmd, h.ctx, h.role, h.now, reply, cap, &o);
  if (answered && !o.allowed) {
    const char* why = Cli::reasonName(o.reason);
    record(h, caller, r.cls, why, masked);
    wipe(line, sizeof(line));
    wipe(reply, cap);
    free(reply);
    c.error = why;
    return ST_REFUSED;
  }
  const bool known = answered || h.run(h.user, line, reply, cap);
  if (secret) scrub(reply, cap, secret, secret_len);
  wipe(line, sizeof(line));
  if (known) Posture::audit().add(h.now, Posture::EV_CLI_RUN, caller, Posture::W_CLI);
  record(h, caller, r.cls, known ? "ran" : "unknown-command", masked);
  reply[cap - 1] = 0;
  size_t n = strlen(reply);
  bool cut = false;
  if (n > CLI_RUN_REPLY_MAX) {   // cut so that the marker fits inside the bound
    n = CLI_RUN_REPLY_MAX - (sizeof(CLI_RUN_CUT) - 1);
    memcpy(reply + n, CLI_RUN_CUT, sizeof(CLI_RUN_CUT));
    n += sizeof(CLI_RUN_CUT) - 1;
    cut = true;
  }
  JsonWriter& w = *c.out;
  w.key("class"); w.str(Cli::className(r.cls));
  w.key("status"); w.str(known ? "ran" : "unknown-command");
  w.key("reply"); w.str(reply, n);
  w.key("truncated"); w.boolean(cut);
  wipe(reply, cap);
  free(reply);
  return ST_OK;
}

}  // namespace Iface

#endif  // MECON_NO_CLI_RUN
