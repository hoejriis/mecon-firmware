#include "IfaceConfig.h"
#include <helpers/PrefsBatch.h>
#include <helpers/BatteryGuardCfg.h>
#include <helpers/DebugRing.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace Iface {

// The keys of the interface's settings profile config/1.0. Indexes are 0-based, as in the CLI.
const KeyDef KEYS[] = {
  {"name", K_STRING, 1, 31, nullptr, KF_WRITABLE, 0, "get name", F_WHOLE, "set name %s"},
  {"tz.offset", K_INT, -12, 14, nullptr, KF_WRITABLE, 0, "get tz.offset", F_WHOLE, "set tz.offset %s"},   // whole hours
  {"tx", K_INT, -9, 30, nullptr, KF_WRITABLE | KF_CONFIRM, 0, "get tx", F_WHOLE, "set tx %s"},
  {"radio", K_STRING, 7, 40, nullptr, KF_WRITABLE | KF_CONFIRM | KF_REBOOT, 0, "get radio", F_WHOLE, "set radio %s", "freq,bw,sf,cr"},
#include "IfaceRadioKeys.inc"
#include "IfaceContactPolicyKeys.inc"
#ifdef BATTERY_GUARD_BOARD   // only a board of the support matrix lists it (flash on the others is tight)
  // Since v0.3.12. One composite value, checked as a whole on the device against the stored one; this release never sleeps.
  {"battery.guard", K_STRING, 1, 63, nullptr, KF_WRITABLE | KF_CONFIRM, 0, "get battery.guard", F_WHOLE,
   "set battery.guard %s", "battery.guard"},
#endif
#ifdef ENABLE_WIFI_INTERFACE   // a board without Wi-Fi has neither the mode switch nor the profiles: `invalid`, as any key it lacks
  {"connectivity.mode", K_ENUM, 0, 0, "ble|wifi", KF_WRITABLE | KF_CONFIRM | KF_RESTARTS, 0, "get connectivity.mode", F_WHOLE,
   "set connectivity.mode %s"},
#include "IfaceNetKeys.inc"
#endif
};
const size_t NKEYS = sizeof(KEYS) / sizeof(KEYS[0]);

// The Repeater and Room server share their settings CLI (CommonCLI, CommonRadioPrefs), so they share this table.
// advert.interval is kept in 2-minute steps: an odd value reads back one lower.
const KeyDef SERVER_KEYS[] = {
  {"name", K_STRING, 1, 31, nullptr, KF_WRITABLE, 0, "get name", F_WHOLE, "set name %s"},
  {"tx", K_INT, -9, 30, nullptr, KF_WRITABLE | KF_CONFIRM, 0, "get tx", F_WHOLE, "set tx %s"},
  {"radio", K_STRING, 7, 40, nullptr, KF_WRITABLE | KF_CONFIRM | KF_REBOOT, 0, "get radio", F_WHOLE, "set radio %s", "freq,bw,sf,cr"},
#include "IfaceRadioKeys.inc"
  {"lat", K_STRING, 1, 12, nullptr, KF_WRITABLE, 0, "get lat", F_WHOLE, "set lat %s", "latitude"},
  {"lon", K_STRING, 1, 12, nullptr, KF_WRITABLE, 0, "get lon", F_WHOLE, "set lon %s", "longitude"},
  {"repeat", K_BOOL, 0, 1, nullptr, KF_WRITABLE | KF_ONOFF, 0, "get repeat", F_WHOLE, "set repeat %s"},
  {"advert.interval", K_INT, 0, 240, nullptr, KF_WRITABLE, 0, "get advert.interval", F_WHOLE,
   "set advert.interval %s"},
  {"flood.advert.interval", K_INT, 0, 168, nullptr, KF_WRITABLE, 0, "get flood.advert.interval", F_WHOLE,
   "set flood.advert.interval %s"},
  {"flood.max", K_INT, 0, 64, nullptr, KF_WRITABLE, 0, "get flood.max", F_WHOLE, "set flood.max %s"},
  {"flood.max.unscoped", K_INT, 0, 64, nullptr, KF_WRITABLE, 0, "get flood.max.unscoped", F_WHOLE, "set flood.max.unscoped %s"},
  {"flood.max.advert", K_INT, 0, 64, nullptr, KF_WRITABLE, 0, "get flood.max.advert", F_WHOLE, "set flood.max.advert %s"},
  {"loop.detect", K_ENUM, 0, 0, "off|minimal|moderate|strict", KF_WRITABLE, 0, "get loop.detect", F_WHOLE,
   "set loop.detect %s"},
  {"allow.read.only", K_BOOL, 0, 1, nullptr, KF_WRITABLE | KF_ONOFF, 0, "get allow.read.only", F_WHOLE,
   "set allow.read.only %s"},
  {"owner.info", K_STRING, 0, 119, nullptr, KF_WRITABLE, 0, "get owner.info", F_WHOLE, "set owner.info %s"},
#ifdef ENABLE_WIFI_INTERFACE
#include "IfaceNetKeys.inc"
#endif
#ifdef BATTERY_GUARD_BOARD
  // Since v0.3.12. Repeater only, One composite value, checked as a whole on the device against the stored one; this release never sleeps.
  {"battery.guard", K_STRING, 1, 63, nullptr, KF_WRITABLE | KF_CONFIRM, 0, "get battery.guard", F_WHOLE,
   "set battery.guard %s", "battery.guard"},
#endif
  // Repeater only: this one and region.neutral are the last two entries, and the Room server lists the table without them
  // (ConsoleIface::configHost).
  {"region.neutral", K_BOOL, 0, 1, nullptr, KF_WRITABLE | KF_ONOFF, 0, "get region.neutral", F_WHOLE,
   "set region.neutral %s"},
};
const size_t N_SERVER_KEYS = sizeof(SERVER_KEYS) / sizeof(SERVER_KEYS[0]);

namespace {
// A plain decimal ("869.618", "125", "250.0") within [lo, hi]; *end gets the first character after it.
bool decimal(const char* s, const char** end, double lo, double hi) {
  const char* p = s;
  double v = 0, scale = 0;
  if (*p < '0' || *p > '9') return false;
  while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
  if (*p == '.') {
    p++;
    if (*p < '0' || *p > '9') return false;
    scale = 1;
    while (*p >= '0' && *p <= '9') { scale /= 10; v += (*p++ - '0') * scale; }
  }
  *end = p;
  return v >= lo && v <= hi;
}
}  // namespace

bool checkFormat(const char* format, const char* value) {
  const bool lat = strcmp(format, "latitude") == 0, lon = strcmp(format, "longitude") == 0;
  if (lat || lon) {
    const char* p = value;
    if (*p == '-') p++;
    const double lim = lat ? 90 : 180;
    return decimal(p, &p, 0, lim) && *p == 0;
  }
#ifdef BATTERY_GUARD_BOARD
  if (strcmp(format, "battery.guard") == 0) return BatteryGuard::formatOk(value);
#endif
  if (strcmp(format, "multiplier") == 0) {   // the battery divider: 0 to 10, at most three places, as the CLI prints it
    const char* p = value;
    const char* dot = strchr(value, '.');
    return decimal(p, &p, 0, 10) && *p == 0 && (!dot || strlen(dot + 1) <= 3);
  }
  // af, rxdelay, txdelay and direct.txdelay: one plain decimal within the CLI's own range.
  const double top = strcmp(format, "airtime-factor") == 0 ? 9 : strcmp(format, "rx-delay") == 0 ? 20
                   : strcmp(format, "tx-delay") == 0 ? 2 : -1;
  if (top >= 0) {
    const char* p = value;
    return decimal(p, &p, 0, top) && *p == 0;
  }
  if (strcmp(format, "freq,bw,sf,cr") != 0) return false;
  const char* p = value;
  const double lo[] = {100, 7, 5, 5}, hi[] = {1000, 500, 12, 8};
  for (int i = 0; i < 4; i++) {
    if (!decimal(p, &p, lo[i], hi[i])) return false;
    if (i < 3) { if (*p != ',') return false; p++; }
  }
  return *p == 0;
}

namespace {

const size_t LINE_MAX = 160;
const size_t VALUE_MAX = 64;

ConfigHost* hostOf(OpContext& c) { return static_cast<ConfigHost*>(c.user); }
const KeyDef* tableOf(const ConfigHost* h, size_t* n) {
  *n = h->keys ? h->nkeys : NKEYS;
  return h->keys ? h->keys : KEYS;
}

// "<reason>:<key>" for the result's error; the dispatcher copies it out before the next request.
char g_error[80];
const char* keyError(const char* reason, const char* key) {
  snprintf(g_error, sizeof(g_error), "%s:%s", reason, key);
  return g_error;
}

// "wifi.profile.3.ssid" against "wifi.profile.{n}.ssid": true with the index when the key fits the pattern.
bool matches(const char* pat, const char* key, size_t len, unsigned* index) {
  const char* hole = strstr(pat, "{n}");
  if (!hole) {
    *index = 0;
    return strlen(pat) == len && memcmp(pat, key, len) == 0;
  }
  const size_t pre = (size_t)(hole - pat), post = strlen(hole + 3);
  if (len < pre + post + 1 || memcmp(key, pat, pre) != 0 || memcmp(key + len - post, hole + 3, post) != 0) return false;
  const char* d = key + pre;
  const size_t dn = len - pre - post;
  if (dn > 3 || (dn > 1 && d[0] == '0')) return false;   // no leading zeros: one spelling per key
  unsigned v = 0;
  for (size_t i = 0; i < dn; i++) {
    if (d[i] < '0' || d[i] > '9') return false;
    v = v * 10 + (unsigned)(d[i] - '0');
  }
  *index = v;
  return true;
}

// The value after "<name>=" up to the next space, in reply; false when absent.
bool tokenAfter(const char* reply, const char* name, char* out, size_t cap) {
  char pat[16];
  snprintf(pat, sizeof(pat), " %s=", name);
  const char* p = strstr(reply, pat);
  if (!p) return false;
  p += strlen(pat);
  size_t n = 0;
  while (p[n] && p[n] != ' ') n++;
  if (n >= cap) return false;
  memcpy(out, p, n);
  out[n] = 0;
  return true;
}

void copyOut(char* out, size_t cap, const char* s, size_t n) {
  if (n >= cap) n = cap - 1;
  memcpy(out, s, n);
  out[n] = 0;
}

void writeValue(JsonWriter& w, const KeyDef& k, const char* text, bool is_null) {
  if (is_null) { w.null(); return; }
  if (k.flags & KF_WRITE_ONLY) { w.str(text); return; }   // "set" / "unset"
  switch (k.type) {
    case K_INT: w.num(strtol(text, nullptr, 10)); break;
    case K_BOOL: w.boolean(strcmp(text, "1") == 0 || strcmp(text, "on") == 0); break;
    default: w.str(text); break;
  }
}

void writeDef(JsonWriter& w, const KeyDef& k) {
  static const char* const TYPES[] = {"string", "integer", "boolean", "enum"};
  w.beginObject();
  w.key("key"); w.str(k.key);
  w.key("type"); w.str(TYPES[k.type]);
  if (k.type == K_INT) { w.key("min"); w.num(k.min); w.key("max"); w.num(k.max); }
  if (k.type == K_STRING) { w.key("min_len"); w.num(k.min); w.key("max_len"); w.num(k.max); }
  if (k.format) { w.key("format"); w.str(k.format); }
  if (k.type == K_ENUM) {
    w.key("choices"); w.beginArray();
    const char* s = k.choices;
    while (*s) {
      const char* e = strchr(s, '|');
      size_t n = e ? (size_t)(e - s) : strlen(s);
      w.str(s, n);
      s += n + (e ? 1 : 0);
    }
    w.endArray();
  }
  if (k.idx_max) { w.key("index"); w.beginArray(); w.num(0); w.num(k.idx_max); w.endArray(); }
  w.key("writable"); w.boolean((k.flags & KF_WRITABLE) != 0);
  w.key("write_only"); w.boolean((k.flags & KF_WRITE_ONLY) != 0);
  w.key("reboot"); w.boolean((k.flags & KF_REBOOT) != 0);
  w.key("restarts"); w.boolean((k.flags & KF_RESTARTS) != 0);
  w.key("confirm"); w.boolean((k.flags & KF_CONFIRM) != 0);   // a caller other than the cable must ask to confirm
  w.endObject();
}

// The value of a write as the CLI line takes it, after the type and range checks. False with *why set when it fails.
bool cliValue(const JsonDoc& d, int t, const KeyDef& k, char* out, size_t cap, const char** why) {
  switch (k.type) {
    case K_INT: {
      int64_t v;
      if (!jsonGetInt(d, t, k.min, k.max, &v)) { *why = "out-of-range"; return false; }
      snprintf(out, cap, "%ld", (long)v);
      return true;
    }
    case K_BOOL: {
      bool b;
      if (!jsonGetBool(d, t, &b)) { *why = "not-a-boolean"; return false; }
      const bool onoff = (k.flags & KF_ONOFF) != 0;   // the CLI's word for this key
      snprintf(out, cap, "%s", onoff ? (b ? "on" : "off") : (b ? "1" : "0"));
      return true;
    }
    case K_ENUM: {
      if (!jsonGetString(d, t, out, cap, CS_NAME, 1)) { *why = "not-a-choice"; return false; }
      const size_t n = strlen(out);
      for (const char* s = k.choices; *s;) {
        const char* e = strchr(s, '|');
        const size_t cn = e ? (size_t)(e - s) : strlen(s);
        if (cn == n && memcmp(s, out, n) == 0) return true;
        s += cn + (e ? 1 : 0);
      }
      *why = "not-a-choice";
      return false;
    }
    default:
      if (!jsonGetString(d, t, out, cap, CS_ANY, (size_t)k.min) || strlen(out) > (size_t)k.max) {
        *why = "bad-length";
        return false;
      }
      if (strchr(out, '\n') || strchr(out, '\r')) { *why = "bad-length"; return false; }
      if (k.format && !checkFormat(k.format, out)) { *why = "bad-format"; return false; }
      return true;
  }
}

void lineFor(char* out, size_t cap, const char* fmt, unsigned idx, const char* value) {
  if (strstr(fmt, "%u")) {
    if (value) snprintf(out, cap, fmt, idx, value); else snprintf(out, cap, fmt, idx);
  } else {
    if (value) snprintf(out, cap, fmt, value); else snprintf(out, cap, "%s", fmt);
  }
}

bool cliOk(const char* reply) { return strncmp(reply, "OK", 2) == 0 || strncmp(reply, "> ", 2) == 0; }

// ---- commit-or-revert (OPERATIONS.md section 3.4)

// Every key of one profile is read from the same get line ("get wifi.profile %u").
bool sameProfile(const KeyDef& a, const KeyDef& b) { return a.idx_max && b.idx_max && strcmp(a.get_line, b.get_line) == 0; }

// A value read back from the CLI, in the form the key's set line takes.
bool setForm(const KeyDef& k, const char* text, char* out, size_t cap) {
  if (k.type == K_BOOL) {
    const bool b = strcmp(text, "1") == 0 || strcmp(text, "on") == 0;
    if (!b && strcmp(text, "0") != 0 && strcmp(text, "off") != 0) return false;
    snprintf(out, cap, "%s", (k.flags & KF_ONOFF) ? (b ? "on" : "off") : (b ? "1" : "0"));
    return true;
  }
  if (strlen(text) >= cap) return false;
  strcpy(out, text);
  return true;
}

// Whether a snapshot value is one the key's set line may take: the checks a request's value gets, short of the
// minimum length (a previous value may be empty, as an unset password is).
bool restorable(const KeyDef& k, const char* v) {
  if (!ConfigSnap::valueOk(v, strlen(v))) return false;
  switch (k.type) {
    case K_INT: {
      char* end = nullptr;
      const long n = strtol(v, &end, 10);
      return *v && end && !*end && n >= k.min && n <= k.max;
    }
    case K_BOOL:
      return (k.flags & KF_ONOFF) ? (strcmp(v, "on") == 0 || strcmp(v, "off") == 0) : (strcmp(v, "1") == 0 || strcmp(v, "0") == 0);
    case K_ENUM: {
      const size_t n = strlen(v);
      for (const char* s = k.choices; *s;) {
        const char* e = strchr(s, '|');
        const size_t cn = e ? (size_t)(e - s) : strlen(s);
        if (cn == n && memcmp(s, v, n) == 0) return true;
        s += cn + (e ? 1 : 0);
      }
      return false;
    }
    default:
      return strlen(v) <= (size_t)k.max && (!k.format || checkFormat(k.format, v));
  }
}

// The previous value of one key of a request, into the snapshot. A profile key captures its whole profile, once: every
// field it has (the write-only ones through the role), or the profile's removal when the slot was empty.
bool capture(const ConfigHost* h, const KeyDef* tk, size_t nk, const KeyDef& k, unsigned idx, ConfigSnap& s) {
  char line[LINE_MAX], reply[LINE_MAX], val[VALUE_MAX], form[VALUE_MAX];
  bool ok = false;
  lineFor(line, sizeof(line), k.get_line, idx, nullptr);
  if (!k.idx_max) {
    bool is_null = false;
    ok = h->run(h->user, line, reply, sizeof(reply)) && parseField(k.field, reply, val, sizeof(val), &is_null) &&
         (is_null || (setForm(k, val, form, sizeof(form)) && s.add(ConfigSnap::R_SET, (uint8_t)(&k - tk), 0, form)));
  } else {
    size_t first = 0;   // the profile's first key in the table stands for the profile
    while (first < nk && !sameProfile(tk[first], k)) first++;
    const uint8_t f = (uint8_t)first, ix = (uint8_t)idx;
    if (s.has(ConfigSnap::R_CLEAR, f, ix) || s.has(ConfigSnap::R_SET, f, ix)) return true;   // already captured
    if (!h->run(h->user, line, reply, sizeof(reply)) || strncmp(reply, "> ", 2) != 0) ok = false;
    else if (strstr(reply, ": (not set)")) ok = s.add(ConfigSnap::R_CLEAR, f, ix, nullptr);
    else {
      ok = true;
      for (size_t i = first; ok && i < nk; i++) {
        const KeyDef& kk = tk[i];
        if (!sameProfile(kk, k) || !(kk.flags & KF_WRITABLE)) continue;
        bool is_null = false;
        if (kk.flags & KF_WRITE_ONLY) {
          const ConfirmHost* ch = h->confirm;
          ok = ch->read_secret && ch->read_secret(h->user, kk, idx, val, sizeof(val));
        } else {
          ok = parseField(kk.field, reply, val, sizeof(val), &is_null);
        }
        if (ok && !is_null) ok = setForm(kk, val, form, sizeof(form)) && s.add(ConfigSnap::R_SET, (uint8_t)i, ix, form);
      }
    }
  }
  wipe(val, sizeof(val));
  wipe(form, sizeof(form));
  wipe(reply, sizeof(reply));
  return ok;
}

// The CLI line that puts one snapshot record back, rebuilt from the key table; false for a record that names no key a
// revert may set, or a value its line may not take.
bool restoreLine(const KeyDef* tk, size_t nk, const ConfigSnap::Rec& r, char* line, size_t cap) {
  if (r.key >= nk) return false;
  const KeyDef& k = tk[r.key];
  if (!(k.flags & KF_CONFIRM) || !(k.flags & KF_WRITABLE) || r.idx > k.idx_max) return false;
  if (r.kind == ConfigSnap::R_CLEAR) {
    if (!k.idx_max || strncmp(k.get_line, "get ", 4) != 0) return false;
    char fmt[48];
    snprintf(fmt, sizeof(fmt), "set %s clear", k.get_line + 4);   // "set wifi.profile %u clear"
    lineFor(line, cap, fmt, r.idx, nullptr);
    return true;
  }
  char v[ConfigSnap::VALUE_MAX + 1];
  memcpy(v, r.value, r.len);
  v[r.len] = 0;
  const bool ok = restorable(k, v);
  if (ok) lineFor(line, cap, k.set_line, r.idx, v);
  wipe(v, sizeof(v));
  return ok;
}

const char APPLY_FAILED_REVERTED[] = "{\"error\":\"apply-failed\",\"reverted\":true}";
const char APPLY_FAILED_KEPT[] = "{\"error\":\"apply-failed\",\"reverted\":false}";

#ifdef BATTERY_GUARD_BOARD
// The battery guard answers, for a proposed value, what it would do now, without writing: `get battery.guard.dry <value>`.
// Returns null and fills the reply when the line ran, else the error to give.
const char* guardDry(const ConfigHost* h, const char* value, char* reply, size_t cap) {
  char line[LINE_MAX];
  snprintf(line, sizeof(line), "get battery.guard.dry %s", value);
  const bool ok = h->run(h->user, line, reply, cap);
  wipe(line, sizeof(line));
  if (!ok) return "unsupported";
  if (strncmp(reply, "Err - ", 6) == 0) return reply + 6;
  return strncmp(reply, "> ", 2) == 0 ? nullptr : "unsupported";
}

// The refusal inside a dry answer ("> accepted=no refusal=<reason> ..."), or null when it is accepted.
bool guardRefusal(const char* reply, char* out, size_t cap) {
  if (strstr(reply, " accepted=yes ")) return false;
  if (!tokenAfter(reply, "refusal", out, cap)) copyOut(out, cap, "refused", 7);
  return true;
}

// One of the two refusals that are about the device, not the request, is a refusal of a valid request.
Status guardStatus(const char* why) {
  return strcmp(why, "would-sleep-now") == 0 || strcmp(why, "unsupported") == 0 ? ST_REFUSED : ST_INVALID;
}

// `config.apply` with "dry":true on battery.guard: what the guard would do now with the proposed value, changing nothing.
Status applyDry(OpContext& c, ConfigHost* h, int set) {
  const JsonDoc& d = *c.doc;
  char key[48], val[VALUE_MAX], line[LINE_MAX], reply[LINE_MAX], why[24];
  if (d.tok[set].size != 1 || !jsonGetString(d, set + 1, key, sizeof(key), CS_NAME, 1)) { c.error = "dry-one-key"; return ST_INVALID; }
  if (strcmp(key, "battery.guard") != 0) { c.error = keyError("dry-unsupported", key); return ST_INVALID; }
  size_t nk;
  const KeyDef* tk = tableOf(h, &nk);
  unsigned idx;
  const KeyDef* k = findKey(tk, nk, key, strlen(key), &idx);
  if (!k) { c.error = keyError("unknown-key", key); return ST_INVALID; }
  const char* bad = nullptr;
  if (!cliValue(d, set + 2, *k, val, sizeof(val), &bad)) { c.error = keyError(bad, key); return ST_INVALID; }
  // A dry run changes nothing, so it needs only what a read needs.
  snprintf(line, sizeof(line), "get battery.guard.dry %s", val);
  if (!h->allow(h->user, line)) { c.error = keyError("refused", key); return ST_REFUSED; }
  const char* err = guardDry(h, val, reply, sizeof(reply));
  if (err) { c.error = keyError(err, key); return ST_INVALID; }
  const bool refused = guardRefusal(reply, why, sizeof(why));
  JsonWriter& w = *c.out;
  char lvl[12], sleep[4], reason[24];
  if (!tokenAfter(reply, "level", lvl, sizeof(lvl)) || !tokenAfter(reply, "would_sleep", sleep, sizeof(sleep)) ||
      !tokenAfter(reply, "reason", reason, sizeof(reason))) { c.error = keyError("unreadable", key); return ST_FAILED; }
  w.key("dry"); w.boolean(true);
  w.key("battery_guard"); w.beginObject();
  w.key("accepted"); w.boolean(!refused);
  if (refused) { w.key("refusal"); w.str(why); }
  w.key("level"); w.str(lvl);
  w.key("would_sleep"); w.boolean(strcmp(sleep, "yes") == 0);
  w.key("reason"); w.str(reason);
  w.endObject();
  memset(val, 0, sizeof(val));
  return ST_OK;
}
#endif  // BATTERY_GUARD_BOARD

}  // namespace

bool configRevert(const ConfigHost& h, const Job& j, bool* reboot) {
  *reboot = false;
  const ConfirmHost* ch = h.confirm;
  if (!ch || !ch->snap || !ch->run_as) return false;
  size_t nk;
  const KeyDef* tk = tableOf(&h, &nk);
  uint8_t* buf = static_cast<uint8_t*>(malloc(ConfigSnap::IMAGE_MAX));
  ConfigSnap* s = new (std::nothrow) ConfigSnap();
  bool ok = buf && s;
  if (ok) {
    const size_t n = ch->snap->load(buf, ConfigSnap::IMAGE_MAX);
    ok = n && s->parse(buf, n) && strcmp(s->job(), j.id) == 0;
  }
  ConfigSnap::Rec r;
  char line[LINE_MAX], reply[LINE_MAX];
  PrefsBatch::begin();   // as for the apply: one save after the last line, before the snapshot goes
  for (int i = 0; ok && s->rec(i, &r); i++) {
    // Every record is tried; one that fails leaves the job failed, never pending.
    const bool line_ok = restoreLine(tk, nk, r, line, sizeof(line));
    if (!line_ok || !ch->run_as(h.user, j, line, reply, sizeof(reply)) || !cliOk(reply)) ok = false;
    if (line_ok && (tk[r.key].flags & (KF_REBOOT | KF_RESTARTS))) *reboot = true;
    wipe(line, sizeof(line));
    wipe(reply, sizeof(reply));
  }
  PrefsBatch::end();
  if (buf) { wipe(buf, ConfigSnap::IMAGE_MAX); free(buf); }
  delete s;
  ch->snap->discard();
  return ok;
}

void configConfirmed(const ConfigHost& h) {
  if (h.confirm && h.confirm->snap) h.confirm->snap->discard();
}

void configSnapBoot(const ConfigHost& h) {
  const ConfirmHost* ch = h.confirm;
  if (!ch || !ch->snap) return;
  JobTable* t = ch->jobs ? ch->jobs->peek() : nullptr;   // at boot: no table, no job to keep
  const Job* open = t ? t->openJob() : nullptr;
  bool keep = false;
  if (open && open->state == JOB_AWAITING && strcmp(open->op, "config.apply") == 0) {
    uint8_t* buf = static_cast<uint8_t*>(malloc(ConfigSnap::IMAGE_MAX));
    ConfigSnap* s = new (std::nothrow) ConfigSnap();
    if (buf && s) {
      const size_t n = ch->snap->load(buf, ConfigSnap::IMAGE_MAX);
      keep = n && s->parse(buf, n) && strcmp(s->job(), open->id) == 0;
    }
    if (buf) { wipe(buf, ConfigSnap::IMAGE_MAX); free(buf); }
    delete s;
  }
  if (!keep) ch->snap->discard();   // an orphan of a cut apply, or of a job that ended: it holds old secrets
}

namespace {

}  // namespace

const KeyDef* findKey(const KeyDef* table, size_t n, const char* key, size_t len, unsigned* index) {
  for (size_t i = 0; i < n; i++)
    if (matches(table[i].key, key, len, index) && *index <= table[i].idx_max) return &table[i];
  return nullptr;
}

const KeyDef* findKey(const char* key, size_t len, unsigned* index) { return findKey(KEYS, NKEYS, key, len, index); }

bool parseField(uint8_t field, const char* reply, char* out, size_t cap, bool* is_null) {
  *is_null = false;
  if (strncmp(reply, "> ", 2) != 0) return false;
  const char* body = reply + 2;
  if (field == F_WHOLE) { copyOut(out, cap, body, strlen(body)); return true; }
  const char* colon = strstr(body, ": ");
  if (!colon) return false;
  const char* rest = colon + 2;
  if (strcmp(rest, "(not set)") == 0) {   // an empty profile: no SSID / host, nothing else known
    *is_null = !(field == F_WIFI_SSID || field == F_WIFI_PWD || field == F_MQTT_USER || field == F_MQTT_PWD);
    const char* v = field == F_WIFI_PWD || field == F_MQTT_USER || field == F_MQTT_PWD ? "unset" : "";
    copyOut(out, cap, v, strlen(v));
    return true;
  }
  switch (field) {
    case F_WIFI_SSID: {
      const char* p = strstr(rest, " prio=");
      if (!p) return false;
      copyOut(out, cap, rest, (size_t)(p - rest));
      return true;
    }
    case F_WIFI_PRIO: case F_MQTT_PRIO: return tokenAfter(rest - 1, "prio", out, cap);
    case F_WIFI_PWD: case F_MQTT_PWD: return tokenAfter(rest - 1, "pwd", out, cap);
    case F_MQTT_USER: return tokenAfter(rest - 1, "user", out, cap);
    case F_MQTT_TYPE: {
      const char* sp = strchr(rest, ' ');
      copyOut(out, cap, rest, sp ? (size_t)(sp - rest) : strlen(rest));
      return strcmp(out, "static") == 0 || strcmp(out, "discovery") == 0;
    }
    case F_MQTT_SITE:
      if (strncmp(rest, "discovery ", 10) != 0) { *is_null = true; out[0] = 0; return true; }
      return tokenAfter(rest - 1, "site", out, cap);
    case F_MQTT_TLS:
      if (strncmp(rest, "discovery ", 10) == 0) { copyOut(out, cap, "on", 2); return true; }   // always TLS
      return tokenAfter(rest - 1, "tls", out, cap);
    case F_MQTT_TRANSPORT:   // shown only when ws; a discovery profile is always tcp
      if (strncmp(rest, "static ", 7) == 0 && tokenAfter(rest - 1, "transport", out, cap)) return true;
      copyOut(out, cap, "tcp", 3);
      return true;
    case F_MQTT_HOST: case F_MQTT_PORT: {
      if (strncmp(rest, "static ", 7) != 0) { *is_null = true; out[0] = 0; return true; }
      const char* hp = rest + 7;
      const char* sp = strchr(hp, ' ');
      const size_t n = sp ? (size_t)(sp - hp) : strlen(hp);
      const char* c = nullptr;
      for (size_t i = 0; i < n; i++) if (hp[i] == ':') c = hp + i;
      if (!c) return false;
      if (field == F_MQTT_HOST) copyOut(out, cap, hp, (size_t)(c - hp));
      else copyOut(out, cap, c + 1, (size_t)(hp + n - c - 1));
      return true;
    }
    default: return false;
  }
}

Status opConfigSchema(OpContext& c) {
  int64_t cursor = 0;
  const int ct = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "cursor") : -1;
  size_t nk;
  const KeyDef* tk = tableOf(hostOf(c), &nk);
  if (ct >= 0 && !jsonGetInt(*c.doc, ct, 0, (int64_t)nk, &cursor)) return ST_INVALID;
  JsonWriter& w = *c.out;
  w.key("profile"); w.str("config/1.0");
  w.key("keys"); w.beginArray();
  size_t i = (size_t)cursor;
  // Over LoRa a page also stops when the next key would not leave room for the rest, the signature, and the manager's
  // JSON-escaped copy of the reply in an rf event of at most 1,536 bytes: the margin region.list's pages keep. Elsewhere
  // the page is as it was, so the recorded schemas stand.
  const ConfigHost* ch = hostOf(c);
  const bool air = ch->on_air && ch->on_air(ch->user);
  const size_t DEF_MAX = 220, AFTER = 400;
  for (unsigned n = 0; i < nk && n < SCHEMA_PAGE && (n == 0 || !air || w.size() + DEF_MAX + AFTER <= w.cap()); i++, n++)
    writeDef(w, tk[i]);
  w.endArray();
  w.key("next"); if (i < nk) w.num((int64_t)i); else w.null();
  return ST_OK;
}

Status opConfigGet(OpContext& c) {
  ConfigHost* h = hostOf(c);
  const JsonDoc& d = *c.doc;
  const int keys = c.req->args >= 0 ? jsonFind(d, c.req->args, "keys") : -1;
  if (!isArray(d, keys) || d.tok[keys].size < 1 || (unsigned)d.tok[keys].size > GET_MAX_KEYS) return ST_INVALID;
  static const char* const WHY[] = {nullptr, "unknown-key", "refused", "unreadable"};
  uint8_t why[GET_MAX_KEYS] = {0};
  bool any_error = false;
  JsonWriter& w = *c.out;
  char key[48], line[LINE_MAX], reply[LINE_MAX], val[VALUE_MAX];
  w.key("values"); w.beginObject();
  for (int i = 0; i < d.tok[keys].size; i++) {
    if (!jsonGetString(d, jsonElem(d, keys, i), key, sizeof(key), CS_NAME, 1)) return ST_INVALID;
    unsigned idx;
    bool is_null;
    size_t nk;
    const KeyDef* tk = tableOf(h, &nk);
    const KeyDef* k = findKey(tk, nk, key, strlen(key), &idx);
    if (k) lineFor(line, sizeof(line), k->get_line, idx, nullptr);
    if (!k) why[i] = 1;
    else if (!h->allow(h->user, line)) why[i] = 2;
    else if (!h->run(h->user, line, reply, sizeof(reply)) || !parseField(k->field, reply, val, sizeof(val), &is_null)) why[i] = 3;
    if (why[i]) { any_error = true; continue; }
    w.key(key);
    writeValue(w, *k, val, is_null);
  }
  w.endObject();
  if (any_error) {   // the keys that got no value, each with its reason
    w.key("errors"); w.beginObject();
    for (int i = 0; i < d.tok[keys].size; i++) {
      if (!why[i]) continue;
      jsonGetString(d, jsonElem(d, keys, i), key, sizeof(key), CS_NAME, 1);
      w.key(key); w.str(WHY[why[i]]);
    }
    w.endObject();
  }
  return ST_OK;
}

// The posture runs as the caller's own CLI line, so the table and the rules on it (raising needs an unlock secret once
// enrolled, lowering a cable or a signature) are the ones `set posture` has. The role reboots once it has changed.
// The reason the CLI gate gave for a refused line, read back from the gate's refusal text, so that the answer names it in
// the CLI's words (DEVICE_INTERFACE.md, "every operation and every key"): for instance `no-unlock-secret` for Hardened on
// an enrolled device whose record holds no local unlock secret. Any other refusal, the posture handler's own
// "ERR: not permitted" among them, stays `not-permitted`. The texts are cli/CliEngine.h's refusalText() and the names its
// reasonName(); that header is not included here (on ESP32 it brings FreeRTOS's LINE_MAX), so test_iface_config checks
// every row against both.
const RefusalName REFUSAL_NAMES[] = {
  {"ERR: not permitted remotely", "remote-limited"},
  {"ERR: not permitted in hardened posture", "hardened"},
  {"ERR: remote CLI is off in hardened posture", "remote-cli-off"},
  {"ERR: remote admin is off until the admin password is set on the local console", "default-password"},
  {"ERR: management needs a TLS-verified broker", "broker-not-verified"},
  {"ERR: management is off for this broker profile", "broker-read-only"},
  {"ERR: the Ethernet console is off in hardened posture", "ethernet-console-off"},
  {"ERR: this device belongs to a Deployment; the change must be signed", "enrolled-unsigned"},
  {"ERR: locked: this device needs its local unlock first", "locked"},
  {"ERR: set a local unlock secret before Hardened (the device belongs to a Deployment)", "no-unlock-secret"},
};
const size_t REFUSAL_NAMES_COUNT = sizeof(REFUSAL_NAMES) / sizeof(REFUSAL_NAMES[0]);

const char* refusalReason(const char* reply) {
  for (const RefusalName& r : REFUSAL_NAMES)
    if (strcmp(reply, r.text) == 0) return r.name;
  return "not-permitted";
}

Status opPostureSet(OpContext& c) {
  ConfigHost* h = hostOf(c);
  const JsonDoc& d = *c.doc;
  char want[12];
  if (c.req->args < 0 || !jsonGetString(d, jsonFind(d, c.req->args, "posture"), want, sizeof(want), CS_NAME, 1)) return ST_INVALID;
  const bool hardened = strcmp(want, "hardened") == 0;
  if (!hardened && strcmp(want, "normal") != 0) return ST_INVALID;
  char reply[120];
  reply[0] = 0;
  const bool known = h->run(h->user, hardened ? "set posture hardened" : "set posture normal confirm", reply, sizeof(reply));
  if (!known || !cliOk(reply)) { c.error = known ? refusalReason(reply) : "not-permitted"; return ST_REFUSED; }
  JsonWriter& w = *c.out;
  w.key("posture"); w.str(want);
  return ST_OK;
}

Status opConfigApply(OpContext& c) {
  ConfigHost* h = hostOf(c);
  const JsonDoc& d = *c.doc;
  const int set = c.req->args >= 0 ? jsonFind(d, c.req->args, "set") : -1;
  if (!isObject(d, set) || d.tok[set].size < 1 || (unsigned)d.tok[set].size > GET_MAX_KEYS) return ST_INVALID;
  char key[48], val[VALUE_MAX], line[LINE_MAX], reply[LINE_MAX];
  // "dry":true asks what the battery guard would do now with the proposed value: nothing is written and nothing needs
  // confirming.
#ifdef BATTERY_GUARD_BOARD
  const int dryt = c.req->args >= 0 ? jsonFind(d, c.req->args, "dry") : -1;
  if (dryt >= 0) {
    bool dry;
    if (!jsonGetBool(d, dryt, &dry)) return ST_INVALID;
    if (dry) {
      if (jsonFind(d, c.req->args, "confirm") >= 0) { c.error = "confirm-not-needed"; return ST_INVALID; }
      return applyDry(c, h, set);
    }
  }
#else
  if (c.req->args >= 0 && jsonFind(d, c.req->args, "dry") >= 0) { c.error = "dry-unsupported"; return ST_INVALID; }   // never a write by mistake
#endif
  // "confirm":{"within_s":N} asks for commit-or-revert (OPERATIONS.md 3.4); N from 30 to 900, 300 when absent.
  const ConfirmHost* ch = h->confirm;
  const int conf = jsonFind(d, c.req->args, "confirm");
  int64_t within = 300;
  if (conf >= 0) {
    if (!isObject(d, conf)) return ST_INVALID;
    const int wt = jsonFind(d, conf, "within_s");
    if (wt >= 0 && !jsonGetInt(d, wt, 30, 900, &within)) return ST_INVALID;
  }
  bool needs = false;   // a key that can cut the caller's path
  uint8_t cls = 0;      // every CLI class among the lines, a bit each
  // Checked as a whole first: every key known and writable, every value of its type and range, every line allowed for
  // this caller. Nothing is written unless all of them pass.
  for (int i = 0, t = set + 1; i < d.tok[set].size; i++, t = jsonSkip(d, t + 1)) {
    if (!jsonGetString(d, t, key, sizeof(key), CS_NAME, 1)) return ST_INVALID;
    unsigned idx;
    size_t nk;
    const KeyDef* tk = tableOf(h, &nk);
    const KeyDef* k = findKey(tk, nk, key, strlen(key), &idx);
    const char* why = nullptr;
    if (!k) { c.error = keyError("unknown-key", key); return ST_INVALID; }
    if (!(k->flags & KF_WRITABLE)) { c.error = keyError("read-only", key); return ST_INVALID; }
    // A signed body is in clear to every member of a channel, and a secret never goes on the air on either path (LORA_MANAGEMENT.md
    // section 2). Too late for this one, which has already been sent: refusing it is what keeps a manager from relying on it.
    if ((k->flags & KF_WRITE_ONLY) && h->on_air && h->on_air(h->user)) { c.error = keyError("not-over-lora", key); return ST_REFUSED; }
    if (!cliValue(d, t + 1, *k, val, sizeof(val), &why)) { c.error = keyError(why, key); return ST_INVALID; }
    lineFor(line, sizeof(line), k->set_line, idx, val);
    const bool allowed = h->allow(h->user, line);
    if (ch && ch->line_class) cls |= (uint8_t)(1u << ch->line_class(h->user, line));
    if (k->flags & KF_CONFIRM) needs = true;
#ifdef BATTERY_GUARD_BOARD
    // The battery guard's value is checked as one whole against the device, before any write: its ranges, the order of
    // its thresholds, the board, and a setting that would put it at critical at once.
    const char* guard_err = nullptr;
    char refusal[24];
    if (allowed && strcmp(k->key, "battery.guard") == 0) {
      guard_err = guardDry(h, val, reply, sizeof(reply));
      if (!guard_err && guardRefusal(reply, refusal, sizeof(refusal))) guard_err = refusal;
      if (guard_err) { c.error = keyError(guard_err, key); }
    }
#endif
    memset(val, 0, sizeof(val));
    memset(line, 0, sizeof(line));
    if (!allowed) { c.error = keyError("refused", key); return ST_REFUSED; }
#ifdef BATTERY_GUARD_BOARD
    if (guard_err) return guardStatus(guard_err);
#endif
  }
  // Only the unsigned cable keeps its path whatever it changes; anyone else asks for confirmation, and a confirmation
  // that protects nothing is refused rather than ignored.
  const bool cable = ch && ch->cable && ch->cable(h->user);
  if (needs && conf < 0 && !cable) { c.error = "confirm-required"; return ST_INVALID; }
  if (conf >= 0 && !needs) { c.error = "confirm-not-needed"; return ST_INVALID; }
  Job* job = nullptr;
  JobTable* table = nullptr;
  if (conf >= 0) {
    if (!ch || !ch->jobs || !ch->snap || !ch->run_as || !ch->job_id || !ch->record_caller) {
      c.error = "confirm-unsupported";
      return ST_INVALID;
    }
    char jid[Job::ID_CAP + 1];
    if (!ch->job_id(h->user, *c.req, jid, sizeof(jid))) return ST_INVALID;
    table = ch->jobs->table();
    if (!table) { c.error = "no-memory"; return ST_BUSY; }
    Job* known = nullptr;
    const JobTable::Lookup l = table->find(jid, &known);
    if (l == JobTable::FOUND) { JobService::writeSummary(*c.out, *known); return ST_OK; }   // never a second run
    if (l == JobTable::EXPIRED) { c.error = "result-expired"; return ST_FAILED; }
    if (const Job* open = table->openJob()) {
      snprintf(g_error, sizeof(g_error), "job-open:%s", open->id);
      c.error = g_error;
      return ST_BUSY;
    }
    // The snapshot first, then the job, then the writes: a cut anywhere leaves either nothing applied or a job that
    // reverts, and an orphan snapshot is removed at the next boot.
    ConfigSnap* snap = new (std::nothrow) ConfigSnap();
    uint8_t* img = static_cast<uint8_t*>(malloc(ConfigSnap::IMAGE_MAX));
    bool ok = snap && img;
    if (ok) {
      snap->begin(jid);
      for (int i = 0, t = set + 1; ok && i < d.tok[set].size; i++, t = jsonSkip(d, t + 1)) {
        jsonGetString(d, t, key, sizeof(key), CS_NAME, 1);
        unsigned idx;
        size_t nk;
        const KeyDef* tk = tableOf(h, &nk);
        const KeyDef* k = findKey(tk, nk, key, strlen(key), &idx);
        ok = capture(h, tk, nk, *k, idx, *snap);
      }
    }
    const size_t n = ok ? snap->serialize(img, ConfigSnap::IMAGE_MAX) : 0;
    ok = n && ch->snap->save(img, n);
    if (img) { wipe(img, ConfigSnap::IMAGE_MAX); free(img); }
    delete snap;
    if (ok) {
      job = table->open(jid, "config.apply");
      ok = job != nullptr;
    }
    if (ok) {
      job->cls = cls;
      ch->record_caller(h->user, *job);
      ok = ch->jobs->persist();
      if (!ok) table->setState(job, JOB_FAILED);
    }
    if (!ok) { ch->snap->discard(); c.error = "storage"; return ST_BUSY; }
  }
  JsonWriter& w = *c.out;
  bool reboot = false, restarts = false, all_ok = true;   // what the writes did
  w.key("applied"); w.beginObject();
  PrefsBatch::begin();   // one save of the prefs for the whole apply, after its last line
  for (int i = 0, t = set + 1; i < d.tok[set].size; i++, t = jsonSkip(d, t + 1)) {
    jsonGetString(d, t, key, sizeof(key), CS_NAME, 1);
    unsigned idx;
    size_t nk;
    const KeyDef* tk = tableOf(h, &nk);
    const KeyDef* k = findKey(tk, nk, key, strlen(key), &idx);
    const char* why = nullptr;
    cliValue(d, t + 1, *k, val, sizeof(val), &why);
    lineFor(line, sizeof(line), k->set_line, idx, val);
    const bool ok = h->run(h->user, line, reply, sizeof(reply)) && cliOk(reply);
    memset(val, 0, sizeof(val));   // a secret does not linger on the stack
    memset(line, 0, sizeof(line));
    Debug::Rec(Debug::E_CONFIG_WRITE).str("key", key).boolean("ok", ok);   // which key, never its value
    w.key(key);
    if (ok) {
      w.str("ok");
      reboot |= (k->flags & KF_REBOOT) != 0;
      restarts |= (k->flags & KF_RESTARTS) != 0;
    } else {
      all_ok = false;
      w.str("failed");   // never the reply: it could quote the value back
    }
  }
  w.endObject();
  PrefsBatch::end();
  w.key("complete"); w.boolean(all_ok);   // false: a write the checks allowed still failed; the others stand
  w.key("reboot_needed"); w.boolean(reboot);
  w.key("restarting"); w.boolean(restarts);
  if (job) {
    w.key("job"); w.str(job->id);
    if (!all_ok) {   // a tentative change is all or nothing: what did apply goes back at once
      bool rb;
      const bool back = configRevert(*h, *job, &rb);
      const char* r = back ? APPLY_FAILED_REVERTED : APPLY_FAILED_KEPT;
      table->setState(job, JOB_FAILED, r, strlen(r));
      w.key("job_state"); w.str("failed");   // the key every deferred answer has (OPERATIONS.md 3.1)
      w.key("state"); w.str("failed");
      w.key("reverted"); w.boolean(back);
    } else {
      // A change that takes effect only after a reboot gets that reboot as its first boot.
      table->awaitConfirm(job, (uint32_t)within, !(reboot || restarts));
      w.key("job_state"); w.str("awaiting-confirm");
      w.key("state"); w.str("awaiting-confirm");
      w.key("confirm_left_s"); w.unum((uint32_t)within);
    }
    ch->jobs->persist();
  }
  return ST_OK;
}

}  // namespace Iface
