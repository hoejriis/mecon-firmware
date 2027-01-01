#include "ConsoleIface.h"
#include "CliRunOps.h"
#include "SharedOps.h"
#include "../HeapFloor.h"
#include "../HeapWatch.h"
#include "../BatterySleepRun.h"
#include <helpers/esp32/NativeUsbTx.h>
#include <helpers/CryptoRNG.h>
#include <helpers/Uptime.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "helpers/MeconVersion.h"
#include <helpers/updates/UpdFeatures.h>
#include <helpers/updates/UpdSlot.h>
#include "helpers/BootTrace.h"
#include "helpers/MemStats.h"
#include "helpers/Posture.h"
#include "helpers/SensorManager.h"
#include "helpers/cli/CliPolicy.h"
#include "helpers/cli/MeconCli.h"
#include "helpers/cli/CliRegistry.h"
#include "helpers/cli/CliCaller.h"
#include "helpers/NrfWorker.h"
#include "Observe.h"
#include "Wipe.h"

#include "helpers/updates/UpdB64.h"

namespace Iface {

namespace {

ConsoleIface* self(OpContext& c) { return static_cast<ConsoleIface*>(c.user); }

// Shared by status.get and the health stream. A server has no contact list, so "contacts" is absent.
// `stream`: the health stream also carries the battery level; status.get does not (its whole answer must fit one signed
// LoRa reply).
void writeHealth(JsonWriter& w, ConsoleIface* m, bool stream = false) {
  const MemStats ms = memStats();
  HealthHead h;
  h.uptime_s = Uptime::secs(millis());
  h.heap_known = ms.known;
  h.free = ms.free; h.largest = ms.largest; h.min_free = ms.min_free; h.loop_stack_free = ms.loop_stack_free;
  h.worker_stack_free = ms.known ? NrfWorker::workerStackFree() : 0;
  h.psram = ms.psram;
  h.battery_mv = m->host().battery_mv(m->host().user);
  writeHealthHead(w, h, m->host().board, stream, strcmp(m->host().role, "repeater") == 0);
}

Status withRegions(OpContext& c, Status (*op)(OpContext&, RegionHost&)) {
  RegionHost h = self(c)->regionHost();
  if (!h.map) return ST_UNKNOWN_OP;   // the role has no region tree
  return op(c, h);
}
Status opRegListW(OpContext& c) { return withRegions(c, opRegionList); }
Status opRegPutW(OpContext& c) { return withRegions(c, opRegionPut); }
Status opRegRemoveW(OpContext& c) { return withRegions(c, opRegionRemove); }
Status opRegFloodW(OpContext& c) { return withRegions(c, opRegionFlood); }
Status opRegHomeW(OpContext& c) { return withRegions(c, opRegionHome); }
Status opRegDefaultW(OpContext& c) { return withRegions(c, opRegionDefault); }
// The remote-admin ACL's roles, as the native permission byte's low two bits (helpers/ClientACL.h).
const char* const ACL_ROLES[] = {"guest", "read-only", "read-write", "admin"};
const unsigned ACL_PAGE = 8;
// acl.list {cursor}: the ACL, 8 entries a page: each client's node key and role, never its shared secret. The entries say
// who may administer the device, so it is private data, decided as the inventory stream that counts them is.
Status opAclList(OpContext& c) {
  ConsoleIface* m = self(c);
  const ConsoleIface::Host& h = m->host();
  if (!h.acl_count || !h.acl_entry) { c.error = "unsupported"; return ST_FAILED; }
  if (!ConsoleIface::streamAllow(m, Cli::C_PRIVATE)) { c.error = "private"; return ST_REFUSED; }
  int64_t cursor = 0;
  const int ct = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "cursor") : -1;
  if (ct >= 0 && !jsonGetInt(*c.doc, ct, 0, 255, &cursor)) return ST_INVALID;
  const int n = h.acl_count(h.user);
  JsonWriter& w = *c.out;
  w.key("clients"); w.beginArray();
  int i = (int)cursor;
  for (unsigned k = 0; i < n && k < ACL_PAGE; i++, k++) {
    uint8_t key[32], perms = 0;
    if (!h.acl_entry(h.user, i, key, &perms)) continue;
    char hex[65];
    hexText(hex, key, 32);
    w.beginObject();
    w.key("key"); w.str(hex);
    w.key("role"); w.str(ACL_ROLES[perms & 3]);
    w.endObject();
  }
  w.endArray();
  w.key("next"); if (i < n) w.num(i); else w.null();
  return ST_OK;
}
// acl.put {key, role}: sets a client's role through the native `setperm` line, so the CLI's gate decides it as this
// caller; a key not in the ACL yet is added, as setperm adds it.
Status opAclPut(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  if (!h.acl_count) { c.error = "unsupported"; return ST_FAILED; }
  char hex[65], role[16];
  if (c.req->args < 0 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "key"), hex, sizeof(hex), CS_NAME, 64) ||
      strlen(hex) != 64 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "role"), role, sizeof(role), CS_NAME, 1))
    return ST_INVALID;
  for (const char* p = hex; *p; p++) if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return ST_INVALID;
  int perms = -1;
  for (int r = 0; r < 4; r++) if (strcmp(role, ACL_ROLES[r]) == 0) perms = r;
  if (perms < 0) return ST_INVALID;
  char line[96], reply[80] = {0};
  snprintf(line, sizeof(line), "setperm %s %d", hex, perms);
  if (!h.run(h.user, line, reply, sizeof(reply)) || strncmp(reply, "OK", 2) != 0) { c.error = "refused"; return ST_FAILED; }
  c.out->key("key"); c.out->str(hex);
  c.out->key("role"); c.out->str(ACL_ROLES[perms]);
  return ST_OK;
}
// password.set {"which": "admin" | "guest", "password"}: the native `password` and `set guest.password` lines. Write-only:
// the answer names which one changed, never the value, and the native reply, which echoes it, is wiped. The console only:
// a broker session does not set it, and the LoRa link carries no write-only setting (LORA_MANAGEMENT section 2). Over
// the air the native remote admin keeps its own `password` line.
Status opPasswordSet(OpContext& c) {
  ConsoleIface* m = self(c);
  if (m->onBroker()) { c.error = "not-over-this-link"; return ST_REFUSED; }
  const ConsoleIface::Host& h = m->host();
  char which[8], pw[24] = {0};
  const bool parsed = c.req->args >= 0 &&
                      jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "which"), which, sizeof(which), CS_NAME, 1) &&
                      jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "password"), pw, sizeof(pw), CS_ANY, 1);
  const bool admin = parsed && strcmp(which, "admin") == 0, guest = parsed && strcmp(which, "guest") == 0;
  if (!admin && !guest) { wipe(pw, sizeof(pw)); return ST_INVALID; }
  if (strlen(pw) > 15) { wipe(pw, sizeof(pw)); c.error = "too-long"; return ST_INVALID; }   // the native field holds 15
  char line[48], reply[160] = {0};
  snprintf(line, sizeof(line), "%s%s", admin ? "password " : "set guest.password ", pw);
  const bool ran = h.run(h.user, line, reply, sizeof(reply));
  const bool ok = ran && (admin ? strncmp(reply, "password now", 12) == 0 : strncmp(reply, "OK", 2) == 0);
  wipe(line, sizeof(line));
  wipe(reply, sizeof(reply));
  wipe(pw, sizeof(pw));
  if (!ok) { c.error = "refused"; return ST_FAILED; }
  c.out->key("which"); c.out->str(admin ? "admin" : "guest");
  return ST_OK;
}
Status opPacketTransmit(OpContext& c) { return self(c)->rawTransmit(c); }
// One action CLI line that answers with ok_prefix when done; `refused` for anything else (the CLI gate, or the line's own
// refusal).
Status actionLine(OpContext& c, const char* line, const char* ok_prefix) {
  const ConsoleIface::Host& h = self(c)->host();
  char reply[160] = {0};
  if (!h.run(h.user, line, reply, sizeof(reply)) || strncmp(reply, ok_prefix, strlen(ok_prefix)) != 0) {
    c.error = "refused";
    return ST_FAILED;
  }
  return ST_OK;
}
// clock.reset: `clkreboot`, the clock set to the CLI's guess (2024-05-15) at once, then the reboot, after the answer.
Status opClockReset(OpContext& c) {
  ConsoleIface* m = self(c);
  if (!m->host().clock_guess) { c.error = "unsupported"; return ST_FAILED; }
  m->host().clock_guess(m->host().user);
  m->rebootSoon();
  return ST_OK;
}
// stats.clear: `clear stats`, the packet and radio counters back to zero.
Status opStatsClear(OpContext& c) { return actionLine(c, "clear stats", "(OK - stats reset)"); }
// log.start, log.stop, log.erase: the packet log's `log start`, `log stop` and `log erase`.
Status opLogStart(OpContext& c) { return actionLine(c, "log start", "   logging on"); }
Status opLogStop(OpContext& c) { return actionLine(c, "log stop", "   logging off"); }
Status opLogErase(OpContext& c) { return actionLine(c, "log erase", "   log erased"); }
// log.read {"offset"}: the packet log's text from offset, at most LOG_PAGE bytes: {"size","offset","text","next"}, next null
// at the end. The CLI's `log` prints the file to the serial port, from the console only (a remote line never runs it), so
// this is of the write class, as that line is, and a broker session is refused.
const size_t LOG_PAGE = 512;
Status opLogRead(OpContext& c) {
  ConsoleIface* m = self(c);
  if (m->onBroker()) {   // as `log`, the console only
    c.error = "not-over-this-link";
    return ST_REFUSED;
  }
  const ConsoleIface::Host& h = m->host();
  if (!h.log_read) { c.error = "unsupported"; return ST_FAILED; }
  int64_t offset = 0;
  const int ot = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "offset") : -1;
  if (ot >= 0 && !jsonGetInt(*c.doc, ot, 0, 0x7FFFFFFF, &offset)) return ST_INVALID;
  uint8_t buf[LOG_PAGE];
  uint32_t size = 0;
  const int n = h.log_read(h.user, (uint32_t)offset, buf, sizeof(buf), &size);
  JsonWriter& w = *c.out;
  if (n < 0) size = 0;   // no log yet: an empty one
  if ((uint32_t)offset > size) { c.error = "bad-offset"; return ST_INVALID; }
  const size_t got = n > 0 ? (size_t)n : 0;
  w.key("size"); w.unum(size);
  w.key("offset"); w.unum((uint32_t)offset);
  w.key("text"); w.str((const char*)buf, got);
  w.key("next"); if ((uint32_t)offset + got < size) w.unum((uint32_t)offset + got); else w.null();
  return ST_OK;
}
// radio.temp {"radio":"freq,bw,sf,cr","minutes"}: `tempradio`, radio settings for that many minutes (1 to 1,440), then the
// saved ones again. Not over LoRa, so the change never cuts its caller's own path; it reverts itself.
Status opRadioTemp(OpContext& c) {
  char radio[41];
  int64_t mins;
  if (c.req->args < 0 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "radio"), radio, sizeof(radio), CS_ANY, 7) ||
      !checkFormat("freq,bw,sf,cr", radio) || !jsonGetInt(*c.doc, jsonFind(*c.doc, c.req->args, "minutes"), 1, 1440, &mins))
    return ST_INVALID;
  char line[64];
  snprintf(line, sizeof(line), "tempradio %s,%u", radio, (unsigned)mins);
  const Status st = actionLine(c, line, "OK - temp params");
  if (st == ST_OK) { c.out->key("radio"); c.out->str(radio); c.out->key("minutes"); c.out->unum((uint32_t)mins); }
  return st;
}
// neighbour.list {"cursor"}: the heard neighbours, newest first as `neighbors` orders them, NEIGHBOUR_PAGE a page, each
// {"key","heard_s_ago","snr"} with the whole node key (the CLI shows four bytes) and the SNR in dB.
const int NEIGHBOUR_PAGE = 8;
Status opNeighbourList(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  if (!h.neighbour) { c.error = "not-on-this-device"; return ST_FAILED; }   // the Room server keeps no neighbour table
  int64_t cursor = 0;
  const int ct = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "cursor") : -1;
  if (ct >= 0 && !jsonGetInt(*c.doc, ct, 0, 255, &cursor)) return ST_INVALID;
  JsonWriter& w = *c.out;
  w.key("neighbours"); w.beginArray();
  int i = (int)cursor, shown = 0;
  uint8_t key[32];
  uint32_t ago;
  int8_t snr4;
  for (; shown < NEIGHBOUR_PAGE && h.neighbour(h.user, i, key, &ago, &snr4); i++, shown++) {
    char hex[65];
    for (int b = 0; b < 32; b++) snprintf(hex + 2 * b, 3, "%02x", key[b]);
    w.beginObject();
    w.key("key"); w.str(hex);
    w.key("heard_s_ago"); w.unum(ago);
    char snr[12];
    snprintf(snr, sizeof(snr), "%.2f", snr4 / 4.0);
    w.key("snr"); w.raw(snr);
    w.endObject();
  }
  w.endArray();
  w.key("next"); if (shown == NEIGHBOUR_PAGE && h.neighbour(h.user, i, key, &ago, &snr4)) w.unum((uint32_t)i); else w.null();
  return ST_OK;
}
// neighbour.remove {"key"}: `neighbor.remove`, one whole node key (the CLI also takes a prefix, which can match several).
Status opNeighbourRemove(OpContext& c) {
  if (!self(c)->host().neighbour) { c.error = "not-on-this-device"; return ST_FAILED; }
  char hex[65];
  if (c.req->args < 0 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "key"), hex, sizeof(hex), CS_NAME, 64))
    return ST_INVALID;
  for (const char* p = hex; *p; p++)
    if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return ST_INVALID;
  char line[90];
  snprintf(line, sizeof(line), "neighbor.remove %s", hex);
  const Status st = actionLine(c, line, "OK");
  if (st == ST_OK) { c.out->key("key"); c.out->str(hex); }
  return st;
}
// neighbour.discover: `discover.neighbors`, a zero-hop discovery request on the air, under the radio's own duty-cycle rules.
Status opNeighbourDiscover(OpContext& c) {
  if (!self(c)->host().neighbour) { c.error = "not-on-this-device"; return ST_FAILED; }
  return actionLine(c, "discover.neighbors", "OK - Discover sent");
}
// room.post {"text"}: `room.post`, a system post to the room's clients. The role's CLI line holds 159 characters, so the
// text holds 149 after "room.post ".
const size_t MAX_ROOM_POST = 149;
Status opRoomPost(OpContext& c) {
  if (strcmp(self(c)->host().role, "room") != 0) { c.error = "not-on-this-device"; return ST_FAILED; }
  char text[MAX_ROOM_POST + 1];
  if (c.req->args < 0 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "text"), text, sizeof(text), CS_ANY, 1))
    return ST_INVALID;
  char line[MAX_ROOM_POST + 16];
  snprintf(line, sizeof(line), "room.post %s", text);
  return actionLine(c, line, "OK");
}
// The text after "> " of a CLI get line run as this caller, or nullptr when the line is refused or answers anything else
// (the board cannot tell, or has no such reading).
const char* cliValue(OpContext& c, const char* line, char* reply, size_t cap) {
  const ConsoleIface::Host& h = self(c)->host();
  reply[0] = 0;
  if (!h.run(h.user, line, reply, cap) || strncmp(reply, "> ", 2) != 0) return nullptr;
  return reply + 2;
}
void strOrNull(JsonWriter& w, const char* key, const char* v) {
  w.key(key);
  if (v) w.str(v); else w.null();
}
// board.get: the board reads of the CLI, `get bootloader.ver`, `get adc.multiplier`, `get pwrmgt.support`,
// `get pwrmgt.source`, `get pwrmgt.bootmv`, `get pwrmgt.bootreason` and `powersaving`, as fields; null where the board
// cannot tell. `power_source` is the board's isExternalPowered(), the power stream's `external`.
Status opBoardGet(OpContext& c) {
  JsonWriter& w = *c.out;
  char r[160];
  strOrNull(w, "bootloader", cliValue(c, "get bootloader.ver", r, sizeof(r)));
  const char* adc = cliValue(c, "get adc.multiplier", r, sizeof(r));
  w.key("adc_multiplier");
  if (adc && *adc >= '0' && *adc <= '9') w.raw(adc); else w.null();   // "%.3f", a JSON number
  const char* mgmt = cliValue(c, "get pwrmgt.support", r, sizeof(r));
  w.key("power_management"); w.boolean(mgmt && strcmp(mgmt, "supported") == 0);
  strOrNull(w, "power_source", cliValue(c, "get pwrmgt.source", r, sizeof(r)));
  const char* mv = cliValue(c, "get pwrmgt.bootmv", r, sizeof(r));
  w.key("boot_mv"); if (mv && *mv >= '0' && *mv <= '9') w.unum(strtoul(mv, nullptr, 10)); else w.null();
  strOrNull(w, "boot_reason", cliValue(c, "get pwrmgt.bootreason", r, sizeof(r)));
  const ConsoleIface::Host& h = self(c)->host();
  r[0] = 0;
  const bool ps_read = h.run(h.user, "powersaving", r, sizeof(r)) && (strcmp(r, "on") == 0 || strcmp(r, "off") == 0);
  w.key("powersaving"); if (ps_read) w.boolean(strcmp(r, "on") == 0); else w.null();
  return ST_OK;
}
// board.adc.set {"multiplier"}: `set adc.multiplier`, a decimal from 0 to 10 with at most three places; 0 is the board's
// default. `unsupported` on a board without an adjustable battery divider.
Status opBoardAdcSet(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  char v[12];
  if (c.req->args < 0 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "multiplier"), v, sizeof(v), CS_ANY, 1) ||
      !checkFormat("multiplier", v))
    return ST_INVALID;
  char line[32], reply[80] = {0};
  snprintf(line, sizeof(line), "set adc.multiplier %s", v);
  if (!h.run(h.user, line, reply, sizeof(reply))) { c.error = "refused"; return ST_FAILED; }
  if (strncmp(reply, "OK", 2) != 0) { c.error = strstr(reply, "unsupported") ? "unsupported" : "refused"; return ST_FAILED; }
  c.out->key("multiplier"); c.out->raw(v);
  return ST_OK;
}
// power.saving.set {"on"}: `powersaving on|off`. `unsupported` where the CLI says the board or a bridge build has none.
Status opPowerSavingSet(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  bool on;
  if (c.req->args < 0 || !jsonGetBool(*c.doc, jsonFind(*c.doc, c.req->args, "on"), &on)) return ST_INVALID;
  char reply[80] = {0};
  if (!h.run(h.user, on ? "powersaving on" : "powersaving off", reply, sizeof(reply))) { c.error = "refused"; return ST_FAILED; }
  if (strncmp(reply, on ? "on" : "off", on ? 2 : 3) != 0) {
    c.error = strstr(reply, "not supported") ? "unsupported" : "refused";
    return ST_FAILED;
  }
  c.out->key("on"); c.out->boolean(on);
  return ST_OK;
}
// sensor.list {"cursor"}: `sensor list <cursor>`, the board's sensor settings from that index, as many as the CLI's page
// holds: {"total","settings":[{"name","value"}],"next"}, `next` null on the last page.
Status opSensorList(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  int64_t cursor = 0;
  const int ct = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "cursor") : -1;
  if (ct >= 0 && !jsonGetInt(*c.doc, ct, 0, 255, &cursor)) return ST_INVALID;
  char line[24], reply[200] = {0};
  snprintf(line, sizeof(line), "sensor list %u", (unsigned)cursor);
  if (!h.run(h.user, line, reply, sizeof(reply))) { c.error = "refused"; return ST_FAILED; }
  JsonWriter& w = *c.out;
  if (strcmp(reply, "no custom var") == 0) {   // the cursor is at or past the end, or there are none
    if (cursor > 0) { c.error = "bad-cursor"; return ST_INVALID; }
    w.key("total"); w.unum(0);
    w.key("settings"); w.beginArray(); w.endArray();
    w.key("next"); w.null();
    return ST_OK;
  }
  char* p = reply;
  const unsigned long total = strtoul(p, &p, 10);
  if (strncmp(p, " vars\n", 6) != 0) { c.error = "unreadable"; return ST_FAILED; }
  p += 6;
  long next = -1;
  w.key("total"); w.unum(total);
  w.key("settings"); w.beginArray();
  while (*p) {
    char* end = strchr(p, '\n');
    if (end) *end = 0;
    if (strncmp(p, "... next:", 9) == 0) next = strtol(p + 9, nullptr, 10);
    else if (char* eq = strchr(p, '=')) {
      *eq = 0;
      w.beginObject(); w.key("name"); w.str(p); w.key("value"); w.str(eq + 1); w.endObject();
    }
    if (!end) break;
    p = end + 1;
  }
  w.endArray();
  w.key("next"); if (next >= 0) w.unum((uint32_t)next); else w.null();
  return ST_OK;
}
// sensor.get {"name"}: `sensor get <name>`; `unknown-setting` when the board has none of that name.
Status opSensorGet(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  char name[24];
  if (c.req->args < 0 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "name"), name, sizeof(name), CS_NAME, 1))
    return ST_INVALID;
  char line[40], reply[160] = {0};
  snprintf(line, sizeof(line), "sensor get %s", name);
  if (!h.run(h.user, line, reply, sizeof(reply))) { c.error = "refused"; return ST_FAILED; }
  if (strncmp(reply, "> ", 2) != 0) { c.error = "unknown-setting"; return ST_FAILED; }
  c.out->key("name"); c.out->str(name);
  c.out->key("value"); c.out->str(reply + 2);
  return ST_OK;
}
// sensor.set {"name","value"}: `sensor set <name> <value>`. The CLI splits the line at spaces, so a value holds none.
Status opSensorSet(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  char name[24], value[64];
  if (c.req->args < 0 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "name"), name, sizeof(name), CS_NAME, 1) ||
      !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "value"), value, sizeof(value), CS_ANY, 1))
    return ST_INVALID;
  if (strchr(value, ' ')) { c.error = "bad-value"; return ST_INVALID; }
  char line[100], reply[80] = {0};
  snprintf(line, sizeof(line), "sensor set %s %s", name, value);
  if (!h.run(h.user, line, reply, sizeof(reply))) { c.error = "refused"; return ST_FAILED; }
  if (strcmp(reply, "ok") != 0) { c.error = "unknown-setting"; return ST_FAILED; }
  c.out->key("name"); c.out->str(name);
  c.out->key("value"); c.out->str(value);
  return ST_OK;
}
#if ENV_INCLUDE_GPS == 1
// A CLI line that answers OK when done (MeshCore 1.19.0 "OK", 1.18.0 "ok"); `no-gps` for anything else (the board has no
// receiver or no GPS toggle: the CLI answers "Error, ...").
Status gpsLine(OpContext& c, const char* line) {
  const ConsoleIface::Host& h = self(c)->host();
  char reply[80] = {0};
  if (!h.run(h.user, line, reply, sizeof(reply))) { c.error = "refused"; return ST_FAILED; }
  if (strncmp(reply, "OK", 2) != 0 && strcmp(reply, "ok") != 0) { c.error = "no-gps"; return ST_FAILED; }
  return ST_OK;
}
// The board's receiver, or null. The fields of gps.get are read from it rather than from the `gps` line's text, whose
// wording MeshCore changes between releases; their meaning is the line's as it was when the contract was written:
// `powered` the receiver is running, `active` the GPS setting asks for it, `fix` a current fix, `sats` the satellites.
static LocationProvider* gpsReceiver(OpContext& c) {
  SensorManager* s = self(c)->host().sensors;
  return s ? s->getLocationProvider() : nullptr;
}
// gps.get: the receiver's state, and `gps advert` and `gps diag` as fields. `receiver` false, and the rest null, on a
// board with no GPS. The CLI classes `gps advert` and `gps diag` with the writes: each runs as this caller, so its gate
// refuses them to a caller limited to reads, and the field is null.
Status opGpsGet(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  char r[160] = {0};
  if (!h.run(h.user, "gps", r, sizeof(r))) { c.error = "refused"; return ST_FAILED; }   // the gate's verdict on a read
  JsonWriter& w = *c.out;
  LocationProvider* loc = gpsReceiver(c);
  const bool receiver = loc != nullptr;
  const bool powered = receiver && loc->isActive();
  w.key("receiver"); w.boolean(receiver);
  w.key("powered"); if (receiver) w.boolean(powered); else w.null();
  w.key("active"); if (powered) w.boolean(loc->isGpsOn()); else w.null();   // the GPS setting (`gps on`)
  w.key("fix"); if (powered) w.boolean(loc->isValid()); else w.null();
  w.key("sats"); if (powered) w.unum((uint32_t)loc->satellitesCount()); else w.null();
  r[0] = 0;
  const bool policy = h.run(h.user, "gps advert", r, sizeof(r)) && strncmp(r, "> ", 2) == 0;
  w.key("advert"); if (policy) w.str(r + 2); else w.null();
  r[0] = 0;
  const bool diag = receiver && h.run(h.user, "gps diag", r, sizeof(r));
  const char* d = strncmp(r, "> ", 2) == 0 ? r + 2 : r;   // 1.19.0 puts "> " before it
  w.key("diag"); if (diag && strncmp(d, "req:", 4) == 0) w.str(d); else w.null();
  return ST_OK;
}
// gps.set {"on"}: `gps on|off`, saved, as the CLI saves it.
Status opGpsSet(OpContext& c) {
  bool on;
  if (c.req->args < 0 || !jsonGetBool(*c.doc, jsonFind(*c.doc, c.req->args, "on"), &on)) return ST_INVALID;
  const Status st = gpsLine(c, on ? "gps on" : "gps off");
  if (st == ST_OK) { c.out->key("on"); c.out->boolean(on); }
  return st;
}
// gps.sync: `gps sync`, the clock set from the receiver's next fix.
Status opGpsSync(OpContext& c) {
  if (gpsReceiver(c) == nullptr) { c.error = "no-gps"; return ST_FAILED; }
  return gpsLine(c, "gps sync");
}
// gps.setloc: `gps setloc`, the receiver's position into the saved lat and lon; the answer is what was saved. Only a fix is
// a position: without one the sensor manager holds 0,0 or an old value, which the CLI line would save all the same (#570).
Status opGpsSetloc(OpContext& c) {
  const ConsoleIface::Host& h = self(c)->host();
  char g[160] = {0};
  if (!h.run(h.user, "gps", g, sizeof(g))) { c.error = "refused"; return ST_FAILED; }   // the gate's verdict
  LocationProvider* loc = gpsReceiver(c);
  if (loc == nullptr) { c.error = "no-gps"; return ST_FAILED; }
  if (!loc->isActive() || !loc->isValid()) { c.error = "no-fix"; return ST_FAILED; }
  const Status st = gpsLine(c, "gps setloc");
  if (st != ST_OK) return st;
  char r[40];
  strOrNull(*c.out, "lat", cliValue(c, "get lat", r, sizeof(r)));
  strOrNull(*c.out, "lon", cliValue(c, "get lon", r, sizeof(r)));
  return ST_OK;
}
// gps.advert.set {"policy"}: `gps advert none|share|prefs`, which position the self advert carries.
Status opGpsAdvertSet(OpContext& c) {
  char p[8];
  if (c.req->args < 0 || !jsonGetString(*c.doc, jsonFind(*c.doc, c.req->args, "policy"), p, sizeof(p), CS_NAME, 1) ||
      (strcmp(p, "none") != 0 && strcmp(p, "share") != 0 && strcmp(p, "prefs") != 0))
    return ST_INVALID;
  char line[24];
  snprintf(line, sizeof(line), "gps advert %s", p);
  const Status st = gpsLine(c, line);
  if (st == ST_OK) { c.out->key("policy"); c.out->str(p); }
  return st;
}
#endif
// The servers' own operations; those the Companion answers too are in SharedOps.h.
const OpEntry OPS[] = {
  {"acl.list", opAclList, PRIV_READ, false},
  {"acl.put", opAclPut, PRIV_WRITE, true},
  {"password.set", opPasswordSet, PRIV_WRITE, true},
  // The role's actions (#492), each of its CLI line's class: none of those lines is registered, so all are writes.
  {"clock.reset", opClockReset, PRIV_WRITE, true},
  {"stats.clear", opStatsClear, PRIV_WRITE, true},
  {"log.start", opLogStart, PRIV_WRITE, true},
  {"log.stop", opLogStop, PRIV_WRITE, true},
  {"log.erase", opLogErase, PRIV_WRITE, true},
  {"log.read", opLogRead, PRIV_WRITE, false},
  {"radio.temp", opRadioTemp, PRIV_WRITE, true},
  {"neighbour.list", opNeighbourList, PRIV_READ, false, OFFER_IF_NEIGHBOURS},   // `neighbors` is registered as a read
  {"neighbour.remove", opNeighbourRemove, PRIV_WRITE, true, OFFER_IF_NEIGHBOURS},
  {"neighbour.discover", opNeighbourDiscover, PRIV_WRITE, true, OFFER_IF_NEIGHBOURS},
  {"room.post", opRoomPost, PRIV_WRITE, true, OFFER_IF_ROOM},
  {"board.get", opBoardGet, PRIV_READ, false},
  {"board.adc.set", opBoardAdcSet, PRIV_WRITE, true},
  {"power.saving.set", opPowerSavingSet, PRIV_WRITE, true},
  {"sensor.list", opSensorList, PRIV_READ, false},
  {"sensor.get", opSensorGet, PRIV_READ, false},
  {"sensor.set", opSensorSet, PRIV_WRITE, true},
#if ENV_INCLUDE_GPS == 1
  {"gps.get", opGpsGet, PRIV_READ, false},
  {"gps.set", opGpsSet, PRIV_WRITE, true},
  {"gps.sync", opGpsSync, PRIV_WRITE, true},
  {"gps.setloc", opGpsSetloc, PRIV_WRITE, true},
  {"gps.advert.set", opGpsAdvertSet, PRIV_WRITE, true},
#endif
  {"packet.transmit", opPacketTransmit, PRIV_WRITE, true, OFFER_IF_RAW_TX},
  // The native region tree; every change confirm-or-revert for anyone but the cable (OPERATIONS.md, "Region scopes").
  {"region.list", opRegListW, PRIV_READ, false, OFFER_IF_REGIONS},
  {"region.put", opRegPutW, PRIV_WRITE, true, OFFER_IF_REGIONS},
  {"region.remove", opRegRemoveW, PRIV_WRITE, true, OFFER_IF_REGIONS},
  {"region.flood", opRegFloodW, PRIV_WRITE, true, OFFER_IF_REGIONS},
  {"region.home", opRegHomeW, PRIV_WRITE, true, OFFER_IF_REGIONS},
  {"region.default", opRegDefaultW, PRIV_WRITE, true, OFFER_IF_REGIONS},
};

}  // namespace

// ---- what the shared operations ask of the server (SharedOps.h)

const OpEntry* ConsoleIface::transportOps(size_t* n) {
  *n = sizeof(OPS) / sizeof(OPS[0]);
  return OPS;
}

bool ConsoleIface::offers(Offer o) const {
  switch (o) {
    case OFFER_IF_RF: return rfBuilt();
    case OFFER_IF_CONTINUITY: return _auth.continuityBuilt();   // the role's main gives its files (#537)
    case OFFER_IF_REGIONS: return hasRegions();
    case OFFER_IF_NEIGHBOURS: return _host.neighbour != nullptr;
    case OFFER_IF_ROOM: return strcmp(_host.role, "room") == 0;
    case OFFER_IF_RAW_TX: return rawTxBuilt();
    default: return false;
  }
}

// The console's longest request line (DEVICE_INTERFACE section 7). After the list, so it does not take the list's room: a
// plain hello stays one page, and its 29 bytes fit the 36 the plain budget leaves under the 1,536-byte result.
void ConsoleIface::helloAfterList(JsonWriter& w) {
  if (onLora() || onBroker()) return;
  w.key("limits"); w.beginObject();
  w.key("line_bytes"); w.unum(ConsoleIface::MAX_LINE);
  w.endObject();
}

void ConsoleIface::writeStatusHealth(JsonWriter& w) { writeHealth(w, this); }

uint32_t ConsoleIface::clockKnown() { return _host.clock_s ? _host.clock_s(_host.user) : 0; }
const char* ConsoleIface::clockForward(uint32_t t, uint32_t* now) {   // the native `time` line, which refuses a time not after the clock's
  char line[24], reply[80] = {0};
  snprintf(line, sizeof(line), "time %lu", (unsigned long)t);
  if (!_host.run(_host.user, line, reply, sizeof(reply))) return "refused";
  if (strncmp(reply, "OK", 2) != 0) return strstr(reply, "backwards") ? "backwards" : "refused";
  *now = clockKnown();
  return nullptr;
}
const char* ConsoleIface::advertise(bool flood) {   // the native CLI line, so the CLI's gate decides it as this caller too
  char reply[64] = {0};
  const bool ran = _host.run(_host.user, flood ? "advert" : "advert.zerohop", reply, sizeof(reply));
  return ran && strncmp(reply, "OK", 2) == 0 ? nullptr : "refused";
}

// The console's stock path is `get prv.key`; the same custody here (KeyExportOps.h), no phone.
KeyExportHost ConsoleIface::keyExportHost() {
  const Dep::Member* member = _auth.signingMember();
  return KeyExportHost{_host.identity, _host.identity != nullptr, false, Cli::principalOf(_ctx),
                       _ctx.posture != Posture::NORMAL, _auth.state(), member ? member->public_key : nullptr,
                       member ? member->instance_id : nullptr, _auth.signingJob()};
}

static bool consoleReset(void* user, ResetScope s, uint8_t caller) {
  const ConsoleIface::Host& h = static_cast<ConsoleIface*>(user)->host();
  return h.reset && h.reset(h.user, s, caller);
}
static void consoleReboot(void* user) { static_cast<ConsoleIface*>(user)->rebootSoon(); }

ResetHost ConsoleIface::resetHost() {
  uint16_t scopes = 0;
  if (_host.reset) {
    scopes = (1u << RS_RADIO) | (1u << RS_FACTORY);
#if defined(ENABLE_WIFI_INTERFACE) || defined(ENABLE_MQTT)
    scopes |= 1u << RS_NETWORK;
#endif
  }
  return ResetHost{scopes, consoleReset, consoleReboot, Cli::auditCaller(Cli::principalOf(_ctx)), this};
}

void ConsoleIface::begin(const Host& host, const uint8_t device_id[16], uint32_t epoch, bool epoch_saved) {
  _host = host;
  hexText(_id_hex, device_id, 16);
  _epoch = epoch;
  _ctx = Cli::Context(Cli::T_USB, Cli::A_CABLE, _host.posture(_host.user));
  Debug::clockUser() = this;
  Debug::clockFn() = [](void* u) -> uint32_t { bool k; return static_cast<ConsoleIface*>(u)->knownSeconds(&k); };
  if (_host.board) {   // the first entry of the boot: how it started
    const uint32_t why = _host.board->getResetReason();
    const char* name = _host.board->getResetReasonString(why);
    Debug::Rec(Debug::E_BOOT_RESET).code((int32_t)why).str("name", name && strcmp(name, "Not available") ? name : nullptr);
  }
  _updates.begin(_host.hardware, _host.role, _host.board ? _host.board->getManufacturerNames() : nullptr);
  if (_host.snap_store)
    _confirm = ConfirmHost{&_jobs, _host.snap_store, confirmCable, confirmLineClass,
                           _host.read_secret ? confirmReadSecret : nullptr, confirmRecordCaller,
                           confirmRunAs, confirmJobId};
  _mgmt_slot.setStore(_host.mgmt_slot);
  mesh::Utils::sha256(_public_fp, MGMT_FP_BYTES, MGMT_PUBLIC_KEY, sizeof(MGMT_PUBLIC_KEY));
  _jobs.setClassCheck(jobClasses, this);
  _jobs.setOnChange(jobChanged, this);
  _updates.setHost(Upd::UpdateService::Host{&_jobs, this, confirmJobId, confirmRecordCaller, updSigned, updReboot, updClock
#ifdef UPD_LORA
                                                , updLoraAnswer
#endif
                                                });
  _jobs.begin(_host.job_store, _host.board && abnormalReset(*_host.board) == 1, jobRevert, jobConfirm, this);
  _updates.bootReconcile();   // an installed image attests, or the bootloader rolled it back
  configSnapBoot(configHost());   // a snapshot no awaiting job owns goes
  mgmtSnapBoot(mgmtHost());       // likewise the management channel's: it holds an old key
  if (hasRegions()) { RegionHost rh = regionHost(); regionSnapBoot(rh); }   // and the region tree's copy
  if (_host.dep_store) {
    DeployAuth::Env env;
    env.store = _host.dep_store;
    env.cont_blob = _host.cont_blob;
    env.cont_key = _host.cont_key;
    env.node_key = _host.node_key;
    env.publish_caller = true;   // the front door, CommonCLI and the Ethernet console read it (Cli::serverCaller)
    env.now_s = _host.clock_s ? authClock : nullptr;
    env.profile_exists = _host.profile_exists ? authProfileExists : nullptr;
    env.user = this;
    _auth.begin(env);
    _prov.begin(_host.identity, &_auth, epoch, epoch_saved);
    Cli::serverCaller().unlocked = consoleUnlocked;   // the console lines of the stock CLI see the unlock too
    Cli::serverCaller().unlocked_user = this;
  }
  observeSink().fn = onObserve;
  observeSink().want = observeWanted;
  observeSink().user = this;
}

uint32_t ConsoleIface::authClock(void* user) {
  const ConsoleIface* s = static_cast<ConsoleIface*>(user);
  return s->_host.clock_s(s->_host.user);
}

bool ConsoleIface::authProfileExists(void* user, uint8_t index) {
  const ConsoleIface* s = static_cast<ConsoleIface*>(user);
  return s->_host.profile_exists(s->_host.user, index);
}

bool ConsoleIface::confirmReadSecret(void* user, const KeyDef& k, unsigned idx, char* out, size_t cap) {
  const ConsoleIface* s = static_cast<ConsoleIface*>(user);
  return s->_host.read_secret(s->_host.user, k, idx, out, cap);
}

RegionHost ConsoleIface::regionHost() {
  return RegionHost{_host.regions, _host.regions_save, _host.regions_default_changed, _host.user, _host.region_snap, &_jobs,
                    confirmCable, confirmRecordCaller, confirmJobId, (uint8_t)(1u << Cli::C_WRITE), this};
}

MgmtHost ConsoleIface::mgmtHost() {
  _chan_host = channelHost();
  return MgmtHost{&_chan_host, _host.mgmt_record, _host.mgmt_snap, &_jobs, mgmtSlotFp, mgmtKeyFp, _public_fp, mgmtReadSlot,
                  confirmCable, confirmRecordCaller, confirmJobId, (uint8_t)(1u << Cli::C_WRITE), this};
}

bool ConsoleIface::mgmtSlotFp(void* user, int slot, uint8_t out[MGMT_FP_BYTES]) {
  char name[CHANNEL_NAME_MAX + 1];
  uint8_t key[CHANNEL_SECRET_BYTES];
  const bool ok = slot == 0 && static_cast<ConsoleIface*>(user)->_mgmt_slot.read(name, key);
  if (ok) mesh::Utils::sha256(out, MGMT_FP_BYTES, key, CHANNEL_SECRET_BYTES);
  wipe(key, sizeof(key));
  return ok;
}

void ConsoleIface::mgmtKeyFp(void*, const uint8_t key[CHANNEL_SECRET_BYTES], uint8_t out[MGMT_FP_BYTES]) {
  mesh::Utils::sha256(out, MGMT_FP_BYTES, key, CHANNEL_SECRET_BYTES);
}

bool ConsoleIface::mgmtReadSlot(void* user, int slot, char name[CHANNEL_NAME_MAX + 1], uint8_t key[CHANNEL_SECRET_BYTES]) {
  return slot == 0 && static_cast<ConsoleIface*>(user)->_mgmt_slot.read(name, key);
}

bool ConsoleIface::readRotation(char* text, size_t tcap, char* sig, size_t scap) {
  return _host.read_rotation && _host.read_rotation(_host.user, text, tcap, sig, scap);
}
int ConsoleIface::rotateKey(uint32_t job, const char** err) { return _host.rotate(_host.user, _id_hex, job, err); }

// Whether the caller may use a stream of this class. The console: the CLI privilege table, as for any console line. The
// broker, as on the Companion: the caller's real context, and a stream beyond read also needs the session itself to be
// allowed it, since a signature authorises the request and not the wire. The logs go to a subscriber a Deployment member
// signed for, over a session that may carry private data; a plain broker login never gets that far.
// The debug ring: the request's context and its transport's own (the cable, or the broker session), DebugOps.h.
const char* ConsoleIface::debugAllow(void* user, uint8_t cls) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  const Cli::Context link = s->_on_mqtt ? s->_link_ctx : Cli::Context(Cli::T_USB, Cli::A_CABLE, s->_host.posture(s->_host.user));
  uint8_t caller = 0;
  const char* why = debugRefusal(s->_ctx, link, s->_auth.enrolled(), cls, &caller);
  if (why) {
    bool known;
    auditDebugRefusal(s->knownSeconds(&known), caller);
  }
  return why;
}

bool ConsoleIface::streamAllow(void* user, uint8_t cls) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  if (s->_on_mqtt) {
    if (!Cli::decide(s->_ctx, cls).allow) return false;
    if (cls == Cli::C_READ || Cli::decide(s->_link_ctx, cls).allow) return true;
    return cls == Cli::C_POSTURE && s->_ctx.auth == Cli::A_SIGNED && Cli::decide(s->_link_ctx, Cli::C_PRIVATE).allow;
  }
  Cli::Context c(Cli::T_USB, Cli::A_CABLE, s->_host.posture(s->_host.user));
  s->_auth.stampContext(c, &s->_unlock);   // enrolled and unlocked, as for every console decision
  return Cli::decide(c, cls).allow;
}

// One received packet, as a console line and on the broker, within the stream's rate. Not on the console while a request
// is being typed: a line never lands inside another, so with no broker subscriber that packet counts as dropped.
bool ConsoleIface::observeWanted(void* user) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  return (s->_subs.s[SID_OBSERVATIONS].active && s->_out) || (s->_mqtt_subs.s[SID_OBSERVATIONS].active && s->_ev_publish);
}

void ConsoleIface::onObserve(void* user, float snr, float rssi, const uint8_t* raw, int len, const ObserveInfo& info) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  const bool con = s->_subs.s[SID_OBSERVATIONS].active && s->_out;
  const bool net = s->_mqtt_subs.s[SID_OBSERVATIONS].active && s->_ev_publish;
  if (!con && !net) return;
  if (s->_collecting && !net) { s->_obs.dropped++; return; }
  if (!s->_obs.take(millis())) return;
  static const size_t CAP = 1024;
  char* ev = static_cast<char*>(malloc(CAP));
  if (!ev) { s->_obs.dropped++; return; }
  bool known;
  const uint32_t ts = s->knownSeconds(&known);
  int n = writeObservation(ev, CAP, s->_clock, s->_epoch, known, ts, snr, rssi, raw, len, info, s->_obs.dropped);
  if (n > 0) n = s->_prov.sign("observations", ev, (size_t)n, CAP);   // -1: not signable, so not sent
  if (n <= 0) s->_obs.dropped++;   // and counted, so the next event tells the manager how many went missing
  if (n > 0) {
    s->_obs.dropped = 0;
    s->emit(SID_OBSERVATIONS, ev, (size_t)n);
  }
  free(ev);
}

bool ConsoleIface::consoleUnlocked(void* self) {
  ConsoleIface* s = static_cast<ConsoleIface*>(self);
  return s->_auth.unlocked(&s->_unlock);
}

uint32_t ConsoleIface::knownSeconds(bool* known) {
  const uint32_t ts = _host.clock_s ? _host.clock_s(_host.user) : 0;
  *known = ts >= 1704067200;   // 2024-01-01: a clock that has never been set reads earlier
  return *known ? ts : 0;
}

// One part of the screen frame in hand. Beside the stream pass, not inside it: a signature on top of its frame would
// overrun the loop stack.
void ConsoleIface::screenTick(uint32_t now) {
  if (!_screen.due(now) || (_collecting && !mqttSubscribed())) return;
  if (!_subs.s[SID_SCREEN].active && !_mqtt_subs.s[SID_SCREEN].active) { _screen.cancel(); return; }
  char* data = static_cast<char*>(malloc(ScreenFeed::DATA_CAP));
  char* ev = static_cast<char*>(malloc(ScreenFeed::EVENT_CAP));
  if (data && ev && _screen.next(now, data, ScreenFeed::DATA_CAP)) {
    bool known;
    const uint32_t ts = knownSeconds(&known);
    int n = writeEvent(ev, ScreenFeed::EVENT_CAP, STREAMS[SID_SCREEN].name, ++_clock.seq[SID_SCREEN], _epoch, known, ts, data);
    if (n > 0) n = _prov.sign(STREAMS[SID_SCREEN].name, ev, (size_t)n, ScreenFeed::EVENT_CAP);
    if (n > 0) emit(SID_SCREEN, ev, (size_t)n);
  } else if (!data || !ev) {
    _screen.cancel();   // no memory for this part: the frame is lost, and the seq gap or missing part shows it
  }
  free(data);
  free(ev);
}

void ConsoleIface::emit(int stream, const char* ev, size_t n) {
  if (_out && !_collecting && _subs.s[stream].active) printLine(*_out, ev, n);
  if (_mqtt_subs.s[stream].active && _ev_publish) _ev_publish(STREAMS[stream].name, ev, n);
}

bool ConsoleIface::mqttSubscribed() const {
  for (int i = 0; i < STREAM_COUNT; i++) if (_mqtt_subs.s[i].active) return true;
  return false;
}

ConfigHost ConsoleIface::configHost() {
  // battery.guard and region.neutral are the last two SERVER_KEYS entries and Repeater settings: any other role lists the
  // table without them.
#ifdef BATTERY_GUARD_BOARD
  const size_t only = 2;   // battery.guard and region.neutral
#else
  const size_t only = 1;   // region.neutral
#endif
  const size_t nkeys = strcmp(host().role, "repeater") == 0 ? N_SERVER_KEYS : N_SERVER_KEYS - only;
  return ConfigHost{cliRun, cliAllow, this, SERVER_KEYS, nkeys, &_confirm,
                    [](void* u) { return static_cast<ConsoleIface*>(u)->onLora(); }};
}

// ---- commit-or-revert (OPERATIONS.md 3.4). The console is the cable: a signed request on it is a signed caller.

bool ConsoleIface::confirmCable(void* user) {
  return Cli::principalOf(static_cast<ConsoleIface*>(user)->_ctx) == Cli::P_CABLE;
}

uint8_t ConsoleIface::confirmLineClass(void*, const char* line) { return Cli::resolve(line, Cli::ROLE_REPEATER).cls; }

void ConsoleIface::confirmRecordCaller(void* user, Job& j) {
  const ConsoleIface* s = static_cast<ConsoleIface*>(user);
  j.who_transport = s->_ctx.transport;
  j.who_auth = s->_ctx.auth;
  j.who_posture = s->_ctx.posture;
  j.who_mgmt = s->_ctx.mgmt ? 1 : 0;
  j.who_audit = 0;
}

// A revert line runs as the console did for the caller who applied it: the signed flag is set again for a signed
// caller, so the CLI decides and audits it as that caller.
bool ConsoleIface::confirmRunAs(void* user, const Job& j, const char* line, char* reply, size_t cap) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  const bool was = Cli::serverCaller().signed_line;
  Cli::serverCaller().signed_line = j.who_auth == Cli::A_SIGNED;
  bool known;
  if (j.who_transport == Cli::T_MQTT) {   // and a broker's caller runs as that session, never as the cable
    const Cli::Context net(j.who_transport, j.who_auth, s->_host.posture(s->_host.user), j.who_mgmt != 0);
    const Cli::NetLineScope scope(net);
    known = s->_host.run(s->_host.user, line, reply, cap);
  } else {
    known = s->_host.run(s->_host.user, line, reply, cap);
  }
  Cli::serverCaller().signed_line = was;
  return known;
}

bool ConsoleIface::confirmJobId(void* user, const Request& req, char* out, size_t cap) {
  return JobService::identity(&static_cast<ConsoleIface*>(user)->_auth.answering(), req, out, cap);
}

bool ConsoleIface::jobRevert(void* user, Job& j) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  if (Upd::UpdateService::owns(j)) return s->_updates.jobRevert(j);
  if (mgmtOwnsJob(j)) {   // the management channel's ops, by exact name
    if (!mgmtRevert(s->mgmtHost(), j)) return false;
    s->_lora_key_dirty = true;
    s->_jobs.table()->setState(&j, JOB_REVERTED);
    return true;
  }
  if (regionOwnsJob(j) && s->hasRegions()) {
    RegionHost rh = s->regionHost();
    if (!regionRevert(rh, j)) return false;
    s->_jobs.table()->setState(&j, JOB_REVERTED);
    return true;
  }
  if (strcmp(j.op, "packet.transmit") == 0) {   // cut while queued: the queue is gone, and whether it went out is not known
    static const char UNKNOWN[] = "{\"outcome\":\"unknown\"}";
    s->_jobs.table()->setState(&j, JOB_FAILED, UNKNOWN, sizeof(UNKNOWN) - 1);
    return true;
  }
  if (strcmp(j.op, "config.apply") != 0) return false;
  bool reboot = false;
  if (!configRevert(s->configHost(), j, &reboot)) return false;
  s->_jobs.table()->setState(&j, JOB_REVERTED);
  // The servers apply the radio only at boot, so a restored radio needs one more reboot, at boot too.
  if (reboot) s->_reboot_at = millis() + 1500;
  return true;
}

bool ConsoleIface::jobConfirm(void* user, Job& j) {
  if (Upd::UpdateService::owns(j)) return static_cast<ConsoleIface*>(user)->_updates.jobConfirm(j);
  if (mgmtOwnsJob(j)) {
    mgmtConfirmed(static_cast<ConsoleIface*>(user)->mgmtHost());
    return true;
  }
  if (regionOwnsJob(j) && static_cast<ConsoleIface*>(user)->hasRegions()) {
    RegionHost rh = static_cast<ConsoleIface*>(user)->regionHost();
    regionConfirmed(rh);
    return true;
  }
  if (strcmp(j.op, "config.apply") != 0) return false;
  configConfirmed(static_cast<ConsoleIface*>(user)->configHost());
  return true;
}

bool ConsoleIface::updSigned(void* user) { return static_cast<ConsoleIface*>(user)->_auth.isSigned(); }

bool ConsoleIface::updClock(void* user, uint32_t* unix_s) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  *unix_s = s->_host.clock_s ? s->_host.clock_s(s->_host.user) : 0;
  return *unix_s != 0;
}

// After the answer has gone out: an activated image boots, or a reverted one goes back to the previous image.
void ConsoleIface::updReboot(void* user) { static_cast<ConsoleIface*>(user)->_reboot_at = millis() + 1500; }

// The console is one link, and its caller may always read: each change of a job's state is a line on it, unless a
// request is being typed (then it is still in job.get and job.list). The broker session gets it too, once it has been
// allowed to read.
void ConsoleIface::jobChanged(void* user, const Job& j) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  const bool con = s->_out && !s->_collecting;
  const bool net = s->_mqtt_may_read && s->_ev_publish && s->_ev_up && s->_ev_up();
  if (!con && !net) return;
  // On the heap: a job opens from inside a request, already deep in the loop's stack.
  const size_t cap = 512 + Job::RESULT_CAP;
  char* ev = static_cast<char*>(malloc(cap));
  if (!ev) return;   // job.get and job.list still have it
  const uint32_t ts = s->_host.clock_s ? s->_host.clock_s(s->_host.user) : 0;
  int n = s->_jobs.writeEvent(ev, cap, s->_epoch, ts != 0, ts, j);
  if (n > 0) n = s->_prov.sign("job", ev, (size_t)n, cap);
  if (n > 0 && con) s->printLine(*s->_out, ev, (size_t)n);
  if (n > 0 && net) s->_ev_publish("job", ev, (size_t)n);
  free(ev);
}

bool ConsoleIface::jobClasses(void* user, uint8_t cls) {
  const ConsoleIface* s = static_cast<ConsoleIface*>(user);
  for (uint8_t c = 0; c < Cli::C_COUNT; c++)
    if ((cls & (1u << c)) && !Cli::decide(s->_ctx, c).allow) return false;
  return true;
}

bool ConsoleIface::cliRun(void* user, const char* line, char* reply, size_t cap) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  return s->_host.run(s->_host.user, line, reply, cap);
}

// cli.run: the line is decided as the role's console decides it for this caller (Cli::withServerCaller: the signed
// principal while a signed request runs, the broker session's context over MQTT), and run by the role's handler.
Status ConsoleIface::cliRunOp(OpContext& c) {
  const ConfigHost ch = configHost();
  CliRunHost h = {cliRun, this, Cli::ROLE_REPEATER,
                  Cli::withServerCaller(Cli::Context(Cli::T_USB, Cli::A_CABLE, postureNow())), ch.keys, ch.nkeys,
                  _auth.signingIssuer(), _host.clock_s ? _host.clock_s(_host.user) : 0};
  return opCliRun(c, h);
}

uint8_t ConsoleIface::auditCaller() const {
  return Cli::decide(Cli::withServerCaller(Cli::Context(Cli::T_USB, Cli::A_CABLE, postureNow())), Cli::C_READ).caller;
}

bool ConsoleIface::cliAllow(void* user, const char* line) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  const Cli::Resolved r = Cli::resolve(line, Cli::ROLE_REPEATER);
  return Cli::decide(s->_ctx, r.cls, r.flags).allow;
}

bool ConsoleIface::authorize(void* user, const OpEntry& op, const Request&) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  s->_deny = nullptr;
  switch (s->_auth.preAuthorize(op, &s->_deny)) {
    case DeployAuth::PRE_ALLOW: return true;
    case DeployAuth::PRE_DENY: return false;
    case DeployAuth::PRE_TABLE: break;
  }
  const uint8_t cls = op.priv == PRIV_READ    ? Cli::C_READ
                      : op.priv == PRIV_WRITE  ? Cli::C_WRITE
                      : op.priv == PRIV_UPDATE ? Cli::C_UPDATE
                      : op.priv == PRIV_REBOOT ? Cli::C_REBOOT
                      : op.priv == PRIV_DESTRUCTIVE ? Cli::C_DESTRUCTIVE
                                               : Cli::C_POSTURE;
  Cli::Context ctx = s->_ctx;
  // Beyond reads and a reboot, preAuthorize and the handlers have decided. A reboot is left to the table, which keeps it for
  // an unsigned local caller on an enrolled device and refuses it to an unsigned remote one.
  ctx.enrolled = (cls == Cli::C_READ || cls == Cli::C_REBOOT || cls == Cli::C_DESTRUCTIVE) && s->_auth.enrolled();
  const Cli::Verdict v = Cli::decide(ctx, cls, strcmp(op.name, "hello") == 0 ? Cli::F_IDENTIFY : 0);   // a refusal says why, as on the Companion
  if (!v.allow) s->_deny = Cli::reasonName(v.reason);
  return v.allow;
}

const char* ConsoleIface::denyReason(void* user) { return static_cast<ConsoleIface*>(user)->_deny; }

// One request through the dispatcher as the caller ctx: the cable or the broker session, or the signed principal on
// either. The posture is read again each time, so a posture change takes effect on the next line.
int ConsoleIface::run(const Cli::Context& ctx, const char* msg, size_t len, char* out, size_t cap, ResultCache* cache) {
  HeapScope hs("request");
  _ctx = ctx;
  _ctx.posture = _host.posture(_host.user);
  _auth.setLink(_on_mqtt ? &_mqtt_unlock : &_unlock);
  _auth.stampContext(_ctx, _on_mqtt ? nullptr : &_unlock);   // the cable's unlock reaches the table as a flag
  _auth.setContext(_ctx);
  if (_on_mqtt) _mqtt_may_read = Cli::decide(ctx, Cli::C_READ).allow;
  size_t shared, own;
  const OpEntry* const ops = SharedOps<ConsoleIface>::table(&shared);
  Dispatcher d(ops, shared, authorize, this, this);
  const OpEntry* const more = transportOps(&own);
  d.setMoreOps(more, own);
  d.setDenyReason(denyReason);
  d.setAnswering(&_auth.answering());
  d.setCaller((uint8_t)Cli::principalOf(_ctx));   // one console, one broker session: the principal tells them apart
  if (_on_lora) d.setOpFilter(_lora_channel ? loraChannelOpAllowed : loraOpAllowed);
  if (mgmtMayChangeBinding(msg, len)) _lora_key_dirty = true;
  return d.handle(msg, len, out, cap, cache);
}

int ConsoleIface::runSigned(void* user, const Cli::Context& ctx, const char* body, size_t len, char* out, size_t cap) {
  return static_cast<ConsoleIface*>(user)->run(ctx, body, len, out, cap, nullptr);   // job ids guard replay; no id cache
}

// One request over the broker, on the same worker as a console line. While it runs, the role's command handlers see the
// session (Cli::NetLineScope), so a line it causes is decided and audited as that caller.
__attribute__((noinline)) int ConsoleIface::computeMqtt(const Cli::Context& ctx, const char* msg, size_t len, char* out, size_t cap) {
  _on_mqtt = true;
  _link_ctx = ctx;
  const Cli::NetLineScope scope(_link_ctx);
  if (!_env_checked) refreshEnvironment(millis());
  if (!_cache) _cache = new (std::nothrow) ResultCache();
  _auth.answering().clear();
  const bool was_enrolled = _auth.enrolled();
  int n;
  if (!_cache) {
    n = writeResult(out, cap, "", ST_BUSY, nullptr, "no-memory");
  } else {
    if (!_mqtt_nonce[0]) DeployAuth::issueNonce(_mqtt_nonce);   // issued when the session's first request arrives
    if (DeployAuth::isWrapper(msg, len))
      n = _auth.dispatchSigned(ctx, _mqtt_nonce, msg, len, _cache, runSigned, this, out, cap);
    else
      n = run(ctx, msg, len, out, cap, _cache);
  }
  if (n > 0) n = _prov.signResult(out, (size_t)n, cap, _old_id, &_auth.answering(), was_enrolled);
  if (_old_id) { wipe(_old_id, sizeof(*_old_id)); delete _old_id; _old_id = nullptr; }
  _auth.answering().clear();
  _on_mqtt = false;
  return n;
}

namespace {
struct MqttJob {
  ConsoleIface* s;
  const Cli::Context* ctx;
  const char* msg;
  size_t len;
  char* out;
  size_t cap;
  int n;
};
__attribute__((noinline)) void mqttJob(void* p) {
  MqttJob* j = static_cast<MqttJob*>(p);
  j->n = j->s->computeMqtt(*j->ctx, j->msg, j->len, j->out, j->cap);
}
}  // namespace

size_t ConsoleIface::onMqtt(const Cli::Context& ctx, const uint8_t* msg, size_t len, char* out, size_t cap) {
  MqttJob job = {this, &ctx, reinterpret_cast<const char*>(msg), len, out, cap, -1};
  if (NrfWorker::run(mqttJob, &job, 15000)) {
    _updates.replyWritten(millis());   // the reply goes out on this pass: a DFU reset the request asked for waits for it
    return job.n > 0 ? (size_t)job.n : 0;
  }
  static const char W[] = "{\"v\":1,\"id\":\"\",\"status\":\"busy\",\"error\":\"worker\",\"unsigned\":\"worker\"}";
  if (cap <= sizeof(W)) return 0;
  memcpy(out, W, sizeof(W));
  return sizeof(W) - 1;
}

void ConsoleIface::startLine() {
  _collecting = true;
  _overflow = false;
  _len = 0;
  if (!_line) _line = static_cast<char*>(malloc(MAX_LINE + 1));
  if (!_line) _overflow = true;   // nothing to collect into: answered with busy at the end of the line
}

void ConsoleIface::feed(char c, Print& out) {
  if (!_collecting) return;
  if (c == '\r' || c == '\n') {
    answer(out);
    return;
  }
  if (_overflow) return;
  if (_len >= MAX_LINE) { _overflow = true; return; }
  _line[_len++] = c;
}

void ConsoleIface::printLine(Print& out, const char* msg, size_t len) {
  out.print(PREFIX);
  out.write(reinterpret_cast<const uint8_t*>(msg), len);
  out.print("\r\n");
}

// Whether the environment stream has anything to report: rechecked once a minute, and before the first request is
// answered (a request can arrive before the first loop pass).
void ConsoleIface::refreshEnvironment(uint32_t now) {
  if (!_host.sensors || (_env_checked && now - _env_at < 60000)) return;
  _env_ok = countEnvironment(*_host.sensors, *_host.board) > 0;
  _loc_ok = _host.sensors->getLocationProvider() != nullptr;
  _env_checked = true;
  _env_at = now;
}

// The request's whole work, from the parse to the signed result, on the nRF52 worker's stack (NrfWorker.h, #158): the
// loop task only prints the line. res is OUT_MAX bytes, or null when it could not be allocated (then the small
// no-memory answer is written into small).
__attribute__((noinline)) int ConsoleIface::compute(char* res, char* small, size_t small_cap) {
  bool was_enrolled = false;   // whether a record existed when the request began
  int n;
  if (!res) {
    n = writeResult(small, small_cap, "", ST_BUSY, nullptr, "no-memory");
    if (n > 0) n = _prov.signResult(small, (size_t)n, small_cap);
    return n;
  }
  {
    if (_overflow) {
      n = writeResult(res, OUT_MAX, "", ST_BUSY, nullptr, _line ? "line-too-long" : "no-memory");
    } else {
      if (!_cache) _cache = new (std::nothrow) ResultCache();
      _auth.answering().clear();
      if (!_cache) {
        n = writeResult(res, OUT_MAX, "", ST_BUSY, nullptr, "no-memory");
      } else {
        was_enrolled = _auth.enrolled();
        if (!_nonce[0]) DeployAuth::issueNonce(_nonce);   // issued when the link's first request arrives
        const Cli::Context cable(Cli::T_USB, Cli::A_CABLE, _host.posture(_host.user));
        if (DeployAuth::isWrapper(_line, _len))
          n = _auth.dispatchSigned(cable, _nonce, _line, _len, _cache, runSigned, this, res, OUT_MAX);
        else
          n = run(cable, _line, _len, res, OUT_MAX, _cache);
      }
    }
    if (n > 0) n = _prov.signResult(res, (size_t)n, OUT_MAX, _old_id, &_auth.answering(), was_enrolled);
    if (_old_id) { wipe(_old_id, sizeof(*_old_id)); delete _old_id; _old_id = nullptr; }   // the retired key: gone after this one result
    _auth.answering().clear();
  }
  return n;
}

namespace {
struct AnswerJob {
  ConsoleIface* s;
  char* res;
  char* small;
  size_t small_cap;
  int n;
};
__attribute__((noinline)) void answerJob(void* p) {
  AnswerJob* j = static_cast<AnswerJob*>(p);
  j->n = j->s->compute(j->res, j->small, j->small_cap);
}
}  // namespace

void ConsoleIface::answer(Print& out) {
  _collecting = false;
  if (!_env_checked) refreshEnvironment(millis());
  out.print("\r\n");   // ends the console's echo of the prefix, as the stock console ends an echoed line
  char* res = static_cast<char*>(malloc(OUT_MAX));
  static char small[320];
  AnswerJob job = {this, res, small, sizeof(small), -1};
  if (NrfWorker::run(answerJob, &job, 15000)) {
    if (job.n > 0) printLine(out, res ? res : small, (size_t)job.n);
    _updates.replyWritten(millis());   // a DFU reset the request asked for waits for its reply
  } else {
    // The worker could not be created (no memory): nothing runs on the small loop stack, not even a signature, so the
    // refusal goes out unsigned and says why. (A job that overran would have reset the device instead.)
    static const char W[] = "{\"v\":1,\"id\":\"\",\"status\":\"busy\",\"error\":\"worker\",\"unsigned\":\"worker\"}";
    printLine(out, W, sizeof(W) - 1);
  }
  free(res);
  if (_line) {
    wipe(_line, MAX_LINE + 1);   // a write may have carried a secret; a plain memset before free can be dropped
    free(_line);
    _line = nullptr;
  }
  _len = 0;
}

bool ConsoleIface::writeStream(int s, JsonWriter& w) {
  w.beginObject();
  switch (s) {
    case SID_HEALTH: writeHealth(w, this, true); break;
    case SID_RADIO: {
      RadioCounts counts;
      if (_host.radio_counts) _host.radio_counts(_host.user, &counts);
      if (_standing.begun()) { counts.now_known = true; counts.report_now_expired = _standing.nowExpired(); }
      writeRadio(w, *_host.dispatcher, *_host.radio, counts);
      break;
    }
    case SID_POWER: writePower(w, *_host.board); break;
    case SID_RUNTIME:   // heap_low absent where the build does not check (HeapFloor.h: ESP32 only)
      writeRuntime(w, *_host.board, _gap, heapFloor().enabled() ? (heapFloor().low() ? 1 : 0) : -1, &Posture::staleLogins());
      break;
    case SID_ENVIRONMENT:
      if (!_host.sensors || writeEnvironment(w, *_host.sensors, *_host.board) == 0) return false;
      break;
    case SID_LOCATION: {
      LocationFix fix;
      if (!_host.sensors || !readLocation(_host.sensors->getLocationProvider(), fix)) return false;
      writeLocation(w, fix);
      break;
    }
    case SID_INVENTORY:
      if (!_host.inventory) return false;
      _host.inventory(_host.user, w);
      break;
    case SID_CONNECTIVITY:
      if (!_conn_write) return false;
      _conn_write(w);
      break;
    default: return false;
  }
  w.endObject();
  return w.ok();
}

void ConsoleIface::onLoraFrame(void* user, const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len,
                               const uint8_t* frame, size_t n) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
#ifdef UPD_LORA
  if (loraRoute(frame, n, false) == ROUTE_BULK) { s->onBulkFrame(key, secret, path, path_len, frame, n); return; }
#endif
  s->_lora.feed(key, secret, path, path_len, frame, n, LORA_REQ_PAYLOAD, millis());
}

#ifdef UPD_LORA
void ConsoleIface::onBulkFrame(const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len, const uint8_t* frame,
                               size_t n) {
  _bulk_cand.set(key, secret, path, path_len);
  _bulk_in = true;
  const bool ok = _updates.loraFrame(frame, n, millis());
  _bulk_in = false;
  if (ok) _bulk_peer = _bulk_cand;   // a good tag: this is where the manager is now
  _bulk_cand.clear();
}

// A block answer, as one packet to the peer the frames came from, if the duty window has room for it.
int ConsoleIface::updLoraAnswer(void* user, const uint8_t* answer, size_t n) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  const BulkPeer& b = s->_bulk_in ? s->_bulk_cand : s->_bulk_peer;
  if (!b.valid || !s->_lora_send) return -1;
  if (s->_host.dispatcher && s->_host.radio &&
      s->_host.dispatcher->getRemainingTxBudget() < s->_host.radio->getEstAirtimeFor((int)n + 40)) return 0;
  LoraLink::Peer p;
  memset(&p, 0, sizeof(p));
  memcpy(p.key, b.key, 32);
  memcpy(p.secret, b.secret, 32);
  memcpy(p.path, b.path, sizeof(p.path));
  p.path_len = b.path_len;
  p.used = true;
  // A good tag authenticates the manager to this transfer, so an answer may flood when no way back is known, as a verified result may.
  return s->_lora_send(s->_lora_send_user, p, answer, n, true) ? 1 : 0;
}
#endif

void ConsoleIface::setReportSend(ReportSendFn fn, void* user, SnapStore* store, KeptStore* kept) {
  _report_send = fn;
  _report_user = user;
  _standing.begin(ReportHost{reportSend, reportProduced, reportMayRead, reportIssuer, reportIssuerValid, reportRandom, reportAirtimeOk, store, this,
                             kept, reportPageBudget, 0, reportAirtimeWaitMs, reportCanSend},
                  millis());
}

// What a report.list result may fill: over LoRa a whole reply is LORA_MSG_MAX with its signed envelope, about 230 bytes, in it.
size_t ConsoleIface::reportPageBudget(void* user) { return static_cast<ConsoleIface*>(user)->onLora() ? 760 : 1100; }

uint8_t ConsoleIface::reportProduced(void* user) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  LocationFix f;
  const bool loc = s->_host.sensors && readLocation(s->_host.sensors->getLocationProvider(), f);
  ReportData probe;
  return RF_HEALTH | RF_RADIO | RF_COUNTERS | (loc ? RF_LOCATION : 0) | (fillReportConnectivity(probe) ? RF_CONNECTIVITY : 0);
}

bool ConsoleIface::reportMayRead(void* user) { return streamAllow(user, Cli::C_PRIVATE); }
const char* ConsoleIface::reportIssuer(void* user) { return static_cast<ConsoleIface*>(user)->_auth.signingIssuer(); }
bool ConsoleIface::reportIssuerValid(void* user, const char* issuer) { return static_cast<ConsoleIface*>(user)->_auth.issuerValid(issuer); }

// Room for the largest report, as an anonymous datagram with its packet's headers.
bool ConsoleIface::reportAirtimeOk(void* user) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  if (!s->_host.dispatcher || !s->_host.radio) return true;
  return s->_host.dispatcher->getRemainingTxBudget() >= s->_host.radio->getEstAirtimeFor((int)REPORT_MAX + 40);
}

// A channel report goes on the bound management channel: none bound, none sent.
bool ConsoleIface::reportCanSend(void* user, const uint8_t* to, int slot) {
  return slot >= 0 ? static_cast<ConsoleIface*>(user)->_lora_key_ok : to != nullptr;
}

uint32_t ConsoleIface::reportAirtimeWaitMs(void* user) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  if (!s->_host.dispatcher || !s->_host.radio) return 0;
  return s->_host.dispatcher->getDutyWaitMs(s->_host.radio->getEstAirtimeFor((int)REPORT_MAX + 40));
}

uint32_t ConsoleIface::reportRandom(void*) {
  CryptoRNG rng;
  uint32_t v = 0;
  rng.random(reinterpret_cast<uint8_t*>(&v), sizeof(v));
  return v;
}

bool ConsoleIface::reportSend(void* user, uint8_t fields, const uint8_t* to, int slot, uint32_t* seq, uint8_t* built, size_t* built_len) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  if (!s->_report_send) return false;
  ReportData d;
  fillReportCommon(d, *s->_host.board, Uptime::secs(millis()));
  if (s->_host.battery_mv) { const uint16_t mv = s->_host.battery_mv(s->_host.user); if (mv) d.battery_mv = mv; }
  RadioCounts counts;
  if (s->_host.radio_counts) s->_host.radio_counts(s->_host.user, &counts);
  fillReportRadio(d, *s->_host.dispatcher, *s->_host.radio, counts);
  fillReportCounters(d, *s->_host.dispatcher);
  if ((fields & RF_CONNECTIVITY) && !fillReportConnectivity(d)) return false;
  if (fields & RF_LOCATION) {
    LocationFix f;
    if (!s->_host.sensors || !readLocation(s->_host.sensors->getLocationProvider(), f)) return false;
    fillReportLocation(d, f);
  }
  bool known;
  const uint32_t ts = s->knownSeconds(&known);
  uint8_t b[REPORT_MAX];
  const size_t n = s->_prov.makeReport(b, sizeof(b), fields, d, known ? ts : 0, seq);
  if (n && built) { memcpy(built, b, n); *built_len = n; }
  return n && s->_report_send(s->_report_user, to, slot, b, n);
}

// The bound channel's key, or false: a stale or absent binding takes nothing (MANAGEMENT_CHANNEL.md section 2). The mesh asks on
// every group packet it hears, and a file read here holds the radio's next packet, so it answers from what loraKeyRefresh read.
bool ConsoleIface::loraChannelKey(void* user, uint8_t out[16]) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  if (s->_lora_key_ok) memcpy(out, s->_lora_key, 16);
  return s->_lora_key_ok;
}

// On the main pass, never on a received packet: at boot, after a request that may have changed the binding, and when a lapsed
// confirmation reverts it. Never on a timer: a read holds the loop for about 0.9 s on an ESP32.
void ConsoleIface::loraKeyRefresh() {
  if (_lora_key_read && !_lora_key_dirty) return;
  _lora_key_read = true;
  _lora_key_dirty = false;
  _lora.noteBindingRead();
  MgmtHost h = mgmtHost();
  MgmtRecord rec;
  char name[CHANNEL_NAME_MAX + 1];
  _lora_key_ok = mgmtState(h, &rec) == MGMT_BOUND && _mgmt_slot.read(name, _lora_key);
}

// A channel ping is answered only by an enrolled device whose management channel is bound (read on the main pass).
bool ConsoleIface::loraPingOk(void* user) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  return s->_lora_key_ok && s->_auth.enrolled();
}

bool ConsoleIface::onLoraChannelFrame(void* user, const uint8_t* data, size_t n) {
  ConsoleIface* s = static_cast<ConsoleIface*>(user);
  if (n <= LORA_CH_ADDR + LORA_HDR || !s->_host.node_key || memcmp(data, s->_host.node_key, LORA_CH_PREFIX) != 0) return false;
#ifdef UPD_LORA
  if (loraRoute(data + LORA_CH_ADDR, n - LORA_CH_ADDR, true) == ROUTE_DROP_GROUP_BULK) { s->_lora.noteGroupBulk(); return true; }   // point to point only
#endif
  s->_lora.feedChannel(data + LORA_CH_PREFIX, data + LORA_CH_ADDR, n - LORA_CH_ADDR, millis());
  return true;
}

// One complete message on this pass, then its reply a frame at a time. Over LoRa only a signed request runs (section 2).
void ConsoleIface::loraTick(uint32_t now) {
  if (!_lora_send) return;
  loraKeyRefresh();
  if (LoraLink::Peer* p = _lora.nextComplete()) {
    char* res = static_cast<char*>(malloc(LORA_MSG_MAX + 1));
    if (res) {
      const char* msg = LoraLink::message(*p);
      const size_t len = LoraLink::messageLen(*p);
      int n;
      bool verified = false;
      if (DeployAuth::isWrapper(msg, len)) {
        _on_lora = true;
        _lora_channel = p->channel;
        const Cli::Context ctx(Cli::T_LORA, Cli::A_NONE, _host.posture(_host.user));
        n = (int)onMqtt(ctx, reinterpret_cast<const uint8_t*>(msg), len, res, LORA_MSG_MAX + 1);
        _on_lora = false;
        verified = _auth.lastVerified();
      } else {
        n = writeResult(res, LORA_MSG_MAX + 1, "", ST_REFUSED, nullptr, "unauthenticated");
      }
      // A result that came out empty or past the LoRa bound is answered, not dropped: the manager learns why, at once.
      if (n <= 0 || (size_t)n > LORA_MSG_MAX) { n = writeResult(res, LORA_MSG_MAX + 1, "", ST_BUSY, nullptr, "too-large"); verified = false; }
      if (n > 0) _lora.queueReply(*p, res, (size_t)n, verified, now);
      free(res);
    }
    _lora.release(*p);
  }
  _lora.tick(now, _lora_send, _lora_send_user, _duty_wait, _duty_user);
}

void ConsoleIface::loop(uint32_t now, Print& out) {
  _out = &out;
  nativeUsbTxNudge(now);
  loraTick(now);
  _standing.tick(now);
  if (!cableLineUp()) _unlock.clear();   // the cable's host went (AUTHORITY.md section 10)
  _gap.tick(now);
  tickBatteryLevel(now, _host.board);
#ifdef BATTERY_SLEEP
  if (strcmp(_host.role, "repeater") == 0)   // the protective sleep (helpers/BatterySleep.h): the Repeater only here
    BatterySleep::loopTick(now, batteryLevel(), _host.board, [](void* u, bool emergency) {
      ConsoleIface* self = static_cast<ConsoleIface*>(u);
      return BatterySleep::busyOf(self->_jobs, self->_updates, emergency);
    }, this, nullptr);
#endif
  _jobs.tick(now);
  rawTick(now);   // a held packet.transmit, when the duty window has room (#537)
  rfTick(now);    // rf.request's next frame
  _rf.expireReplies(now);   // a reply still missing frames at its deadline is counted and freed
  _auth.continuityReconcile(Posture::isHardened(_host.posture(_host.user)));   // Hardened holds no package (#118)
  _updates.loop(now);
  if (_reboot_at && (int32_t)(now - _reboot_at) >= 0 && _host.board) { KeptReports::flushAll(); _host.board->reboot(); }
  refreshEnvironment(now);
  if (_ev_up && !_ev_up()) {
    _mqtt_subs.clear();   // a subscription made over the broker lapses with the session
    _mqtt_nonce[0] = 0;   // and so does the session's channel nonce
  }
  if (_conn_sig) {   // a link changed state: the connectivity stream sends an event now
    const uint32_t sig = _conn_sig();
    if (sig != _conn_last) {
      _conn_last = sig;
      _clock.scheduleNow(SID_CONNECTIVITY, now);
    }
  }
  screenTick(now);
  if (_collecting && !mqttSubscribed()) return;   // an event never lands in the middle of a request being typed
  SubSet* sets[2] = { &_subs, &_mqtt_subs };
  const uint32_t due = _clock.due(sets, 2, now);
  bool known;
  const uint32_t ts = knownSeconds(&known);
  for (int s = 0; s < STREAM_COUNT; s++) {
    if (!(due & (1u << s))) continue;
    if (s == SID_SCREEN) { _screen.start(now); continue; }   // in parts: screenTick sends it
    // static: the loop's stack has no room for both next to the signer, as on the Companion (#517); loop only
    static char data[STREAM_DATA_BYTES];
    JsonWriter w(data, sizeof(data));
    if (!writeStream(s, w)) {
      // never silently: a snapshot that outgrew its buffer says so on a trace build (the stream name and the room needed)
      if (!w.ok()) MECON_TRACE("stream %s did not fit: needs %u of %u bytes", STREAMS[s].name, (unsigned)w.wanted(), (unsigned)sizeof(data));
      continue;
    }
    static char ev[STREAM_EVENT_BYTES];   // the event around the longest data, and its signature
    static_assert(sizeof(ev) >= EVENT_ENVELOPE_FIXED + STREAM_NAME_MAX + sizeof(data) - 1 + EVENT_SIGN_ROOM,
                  "the event buffer holds the longest data, its envelope and its signature");
    int n = writeEvent(ev, sizeof(ev), STREAMS[s].name, ++_clock.seq[s], _epoch, known, ts, data);
    if (n > 0) n = _prov.sign(STREAMS[s].name, ev, (size_t)n, sizeof(ev));   // -1: not signable, so not sent
    if (n > 0) emit(s, ev, (size_t)n);
  }
  if (_boot_pending && (due & (1u << SID_RUNTIME))) {   // once per epoch, right after the first runtime snapshot
    _boot_pending = false;
    if (_subs.s[SID_RUNTIME].active || _mqtt_subs.s[SID_RUNTIME].active) {
      _boot_sent = true;
      // static: the loop task's stack has no room for these next to the signer (the stack gate, #234); loop only
      static char data[384];
      JsonWriter w(data, sizeof(data));
      w.beginObject();
      writeBoot(w, *_host.board, _host.role, _host.hardware);
      w.endObject();
      static char ev[640];   // the event and its signature
      int n = w.ok() ? writeEvent(ev, sizeof(ev), STREAMS[SID_RUNTIME].name, ++_clock.seq[SID_RUNTIME], _epoch, known, ts, data) : -1;
      if (n > 0) n = _prov.sign(STREAMS[SID_RUNTIME].name, ev, (size_t)n, sizeof(ev));   // signed like every event (#234)
      if (n > 0) emit(SID_RUNTIME, ev, (size_t)n);
    }
  }
  if (!_subs.s[SID_LOGS].active && !_mqtt_subs.s[SID_LOGS].active) {
    _logs.skip(Posture::audit());
  } else {
    Posture::AuditEntry a[Posture::AuditRing::CAPACITY];
    uint32_t dropped = 0;
    const int k = _logs.poll(now, Posture::audit(), a, &dropped);
    for (int j = 0; j < k; j++) {
      static char ev[480];   // the event and its signature; static for the loop task's stack (#234), loop only
      int n = writeLog(ev, sizeof(ev), _clock, _epoch, known, ts, a[j], j == 0 ? dropped : 0);
      if (n > 0) n = _prov.sign(STREAMS[SID_LOGS].name, ev, (size_t)n, sizeof(ev));   // signed like every event (#234)
      if (n > 0) emit(SID_LOGS, ev, (size_t)n);
    }
  }
  if (!_subs.s[SID_DEBUG].active && !_mqtt_subs.s[SID_DEBUG].active) {
    _debug.skip();
  } else {
    for (int j = 0; j < 4; j++) {   // a few a pass, so a replay does not hold the loop
      bool history;
      uint32_t dropped;
      const Debug::Entry* e = _debug.poll(now, &history, &dropped);
      if (!e) break;
      // static for the loop task's stack, as the logs' (#234); loop only
      static char data[DEBUG_DATA_MAX];
      static char ev[EVENT_ENVELOPE_FIXED + STREAM_NAME_MAX + DEBUG_DATA_MAX + EVENT_SIGN_ROOM];
      int n = formatDebugData(data, sizeof(data), *e, history, dropped);
      if (n > 0) n = writeEvent(ev, sizeof(ev), STREAMS[SID_DEBUG].name, ++_clock.seq[SID_DEBUG], _epoch, known, ts, data);
      if (n > 0) n = _prov.sign(STREAMS[SID_DEBUG].name, ev, (size_t)n, sizeof(ev));
      if (n > 0) emit(SID_DEBUG, ev, (size_t)n);
    }
  }
}

// ---- packet.transmit (OPERATIONS.md, "Packet transmission")

bool ConsoleIface::rawTake(uint32_t now) {
  const uint32_t full = RAW_BURST * 1000;
  if (!_raw_tok_init) { _raw_tok_init = true; _raw_tok_ms = now; _raw_tokens = full; }
  const uint32_t dt = now - _raw_tok_ms;
  _raw_tok_ms = now;
  const uint64_t add = (uint64_t)dt * RAW_RATE_PER_MIN * 1000 / 60000;
  _raw_tokens = _raw_tokens + add > full ? full : _raw_tokens + (uint32_t)add;
  if (_raw_tokens < 1000) return false;
  _raw_tokens -= 1000;
  return true;
}

Status ConsoleIface::rawTransmit(OpContext& c) {
  if (!rawTxBuilt()) { c.error = "not-on-this-device"; return ST_FAILED; }
  // RF injection takes the Deployment's authority: no caller is trusted for it by its link alone, the cable included.
  if (_ctx.auth != Cli::A_SIGNED) { c.error = "signature-required"; return ST_REFUSED; }
  const JsonDoc& d = *c.doc;
  const int tp = c.req->args >= 0 ? jsonFind(d, c.req->args, "packet") : -1;
  if (tp < 0) return ST_INVALID;
  char b64[348];
  if (!jsonGetString(d, tp, b64, sizeof(b64), CS_ANY, 4)) return ST_INVALID;
  uint8_t raw[MAX_TRANS_UNIT + 2];
  const long n = Upd::base64Decode(b64, strlen(b64), raw, sizeof(raw));
  if (n <= 0) { c.error = "malformed"; return ST_INVALID; }
  int64_t within = 60;
  const int tw = jsonFind(d, c.req->args, "within_s");
  if (tw >= 0 && !jsonGetInt(d, tw, 5, 120, &within)) return ST_INVALID;
  mesh::Packet pkt;
  RawPacketInfo info;
  if (const char* e = checkRawPacket(raw, (size_t)n, &info, &pkt)) { c.error = e; return ST_INVALID; }
  // The same signed job id never reaches here: DeployAuth answers it from the result cache, or duplicate/replay. Kept for
  // a job id the table still holds after its cached result is gone, which must get its job and no second send.
  char jid[Job::ID_CAP + 1];
  if (!confirmJobId(this, *c.req, jid, sizeof(jid))) return ST_INVALID;
  JobTable* t = _jobs.table();
  if (!t) { c.error = "no-memory"; return ST_BUSY; }
  Job* known = nullptr;
  const JobTable::Lookup l = t->find(jid, &known);
  if (l == JobTable::FOUND) { JobService::writeSummary(*c.out, *known); return ST_OK; }
  if (l == JobTable::EXPIRED) { c.error = "result-expired"; return ST_FAILED; }
  rawDropCancelled();   // a held packet whose job was cancelled no longer holds the slot
  if (t->openJob() || _raw_p.active) { c.error = "queue-full"; return ST_BUSY; }
  const uint32_t now = millis();
  if (_raw.seen(_raw.user, pkt)) { c.error = "already-heard"; return ST_REFUSED; }
  const uint32_t est = _raw.airtime_ms(_raw.user, (size_t)n);
  if (est > _raw.limit_ms(_raw.user)) { c.error = "over-duty-limit"; return ST_REFUSED; }
  if (!rawTake(now)) { c.error = "rate"; return ST_BUSY; }
  Job* j = t->open(jid, "packet.transmit");
  if (!j) { c.error = "storage"; return ST_BUSY; }
  j->cls = (uint8_t)(1u << Cli::C_WRITE);
  confirmRecordCaller(this, *j);
  if (!_jobs.persist()) { t->setState(j, JOB_FAILED); c.error = "storage"; return ST_BUSY; }
  _raw_p.active = true;
  _raw_p.submitted = false;
  _raw_p.held = false;
  _raw_p.pkt = pkt;
  _raw_p.raw_len = (size_t)n;
  _raw_p.pkt.calculatePacketHash(_raw_p.hash);
  _raw_p.deadline = now + (uint32_t)within * 1000;
  snprintf(_raw_p.job, sizeof(_raw_p.job), "%s", jid);
  const uint32_t budget = _raw.budget_ms(_raw.user);
  JsonWriter& w = *c.out;
  w.key("job"); w.str(jid);
  w.key("job_state"); w.str("accepted");
  char hex[17];
  for (int i = 0; i < 8; i++) snprintf(hex + 2 * i, 3, "%02x", _raw_p.hash[i]);
  w.key("hash"); w.str(hex);
  w.key("est_airtime_ms"); w.unum(est);
  w.key("duty_held"); w.boolean(budget < est);
  rawTick(now);   // at once when the window allows
  return ST_OK;
}

// The held packet goes when the duty window has room for it now and the pool can spare a packet, or its job ends.
// A held packet whose job was cancelled (job.cancel) is dropped before it reaches the radio, so a cancelled send never
// goes on the air. Once submitted to the send queue it can't be recalled, and job.cancel refuses it (JobService::opCancel).
void ConsoleIface::rawDropCancelled() {
  if (!_raw_p.active || _raw_p.submitted) return;
  JobTable* t = _jobs.table();
  Job* j = nullptr;
  if (t && t->find(_raw_p.job, &j) == JobTable::FOUND && j->state != JOB_CANCELLED) return;
  _raw_p.active = false;
  memset(&_raw_p.pkt, 0, sizeof(_raw_p.pkt));
}

void ConsoleIface::rawTick(uint32_t now) {
  rawDropCancelled();
  if (!_raw_p.active) return;
  if (_raw_p.submitted) {   // queued: logTx ends it; a queue that dropped it says nothing, so it ends unknown after a grace
    // Never twice: a job ends only when its packet can no longer go on air. Past its deadline, or held for airtime beyond
    // it, the packet is taken out of the send queue first and the job ends expired. A packet not in the queue is on the
    // air now (logTx ends it) or was dropped without a word (unknown, after the grace).
    const bool late = (int32_t)(now - _raw_p.deadline) >= 0;
    const bool held_past = _raw_p.held && (int32_t)(_raw_p.held_until - _raw_p.deadline) > 0;
    if ((late || held_past) && _raw.cancel && _raw.cancel(_raw.user, _raw_p.hash)) { rawFinish(JOB_FAILED, "expired"); return; }
    if ((int32_t)(now - _raw_p.deadline - RAW_SENT_GRACE_MS) >= 0) rawFinish(JOB_FAILED, "unknown");
    return;
  }
  if ((int32_t)(now - _raw_p.deadline) >= 0) { rawFinish(JOB_FAILED, "expired"); return; }
  if (_raw.budget_ms(_raw.user) < _raw.airtime_ms(_raw.user, _raw_p.raw_len)) return;
  if (_raw.free_packets(_raw.user) < (int)RAW_MIN_FREE) return;   // repeating keeps its packets
  if (!_raw.send(_raw.user, _raw_p.pkt)) return;
  _raw_p.submitted = true;
  JobTable* t = _jobs.table();
  Job* j = nullptr;
  if (t && t->find(_raw_p.job, &j) == JobTable::FOUND) { t->setState(j, JOB_PROGRESS); _jobs.persist(); }
}

// The job stays progress while its packet waits for airtime; rawTick takes the packet out if the wait passes the deadline.
void ConsoleIface::onRawHeld(const mesh::Packet* p, uint32_t wait_ms) {
  if (!_raw_p.active || !_raw_p.submitted || !p) return;
  uint8_t h[8];
  const_cast<mesh::Packet*>(p)->calculatePacketHash(h);
  if (memcmp(h, _raw_p.hash, 8) != 0) return;
  _raw_p.held = true;
  _raw_p.held_until = millis() + wait_ms;
}

void ConsoleIface::onRawTx(const mesh::Packet* p, bool ok) {
  if (!_raw_p.active || !_raw_p.submitted || !p) return;
  uint8_t h[8];
  const_cast<mesh::Packet*>(p)->calculatePacketHash(h);
  if (memcmp(h, _raw_p.hash, 8) != 0) return;
  rawFinish(ok ? JOB_APPLIED : JOB_FAILED, ok ? "transmitted" : "failed");
}

// transmitted is on the air, never delivered or acknowledged: those are the native receiver's and the manager's.
void ConsoleIface::rawFinish(uint8_t state, const char* outcome) {
  JobTable* t = _jobs.table();
  Job* j = nullptr;
  if (t && t->find(_raw_p.job, &j) == JobTable::FOUND) {
    char r[40];
    const int n = snprintf(r, sizeof(r), "{\"outcome\":\"%s\"}", outcome);
    t->setState(j, state, r, (size_t)n);
    _jobs.persist();
  }
  _raw_p.active = false;
  _raw_p.submitted = false;
  _raw_p.held = false;
  memset(&_raw_p.pkt, 0, sizeof(_raw_p.pkt));
}

// ---- rf.request (OPERATIONS.md; LORA_MANAGEMENT.md): this Repeater as a manager's radio, point to point

// {"to":"<node key hex>","message":"<the signed request, as text>"[,"xid":n]}, for a signed caller only: the airtime is the
// Repeater's own, from its duty window, so no link's caller has it by its link alone. The message is carried as it came, and
// the target verifies it. Replies come back on the rf stream.
Status ConsoleIface::rfRequest(OpContext& c) {
  if (!rfBuilt()) { c.error = "not-on-this-device"; return ST_FAILED; }
  // A signed caller: only an enrolled device verifies one, so only an enrolled Repeater relays.
  const bool signed_caller = _ctx.auth == Cli::A_SIGNED;
  if (!signed_caller) { c.error = "signature-required"; return ST_REFUSED; }
  if (_rf_out) { c.error = "rf-busy"; return ST_BUSY; }
  const JsonDoc& d = *c.doc;
  if (c.req->args < 0) return ST_INVALID;
  if (jsonFind(d, c.req->args, "slot") >= 0) { c.error = "unsupported"; return ST_INVALID; }   // point to point only
  char hex[65];
  if (!jsonGetString(d, jsonFind(d, c.req->args, "to"), hex, sizeof(hex), CS_NAME, 64)) return ST_INVALID;
  uint8_t to[32];
  for (int i = 0; i < 32; i++) {
    unsigned v;
    if (sscanf(hex + 2 * i, "%2x", &v) != 1) return ST_INVALID;
    to[i] = (uint8_t)v;
  }
  if (memcmp(to, _host.node_key, 32) == 0) { c.error = "self"; return ST_INVALID; }   // its own requests come by its own links
  char* msg = static_cast<char*>(malloc(LORA_MSG_MAX + 1));
  if (!msg) { c.error = "no-memory"; return ST_BUSY; }
  if (!jsonGetString(d, jsonFind(d, c.req->args, "message"), msg, LORA_MSG_MAX + 1, CS_ANY, 1)) {
    free(msg);
    c.error = "too-large";
    return ST_INVALID;
  }
  // A retry of a message whose frames did not all arrive names its xid: the target keeps what it has, and this fills the gap.
  const int xt = jsonFind(d, c.req->args, "xid");
  int64_t xv = 0;
  if (xt >= 0 && !jsonGetInt(d, xt, 0, 255, &xv)) { free(msg); return ST_INVALID; }
  // The whole message's airtime against the duty window before anything is kept: frames that drip out past the target's
  // reassembly window are lost together. Nothing is queued when it does not fit.
  if (_duty_wait) {
    uint32_t wait_s;
    const RfAdmit a = rfAdmit(_duty_wait(_duty_user, rfRequestPacketBytes(), rfFrameCount(strlen(msg))), &wait_s);
    if (a != RF_FITS) {
      wipe(msg, strlen(msg));
      free(msg);
      if (a == RF_NEVER) { c.error = "too-large"; return ST_INVALID; }
      c.error = "duty";
      c.wait_s = wait_s;
      return ST_BUSY;
    }
  }
  memcpy(_rf_to, to, 32);
  _rf_out = reinterpret_cast<uint8_t*>(msg);
  _rf_len = strlen(msg);
  _rf_off = 0;
  _rf_idx = 0;
  if (xt >= 0) _rf_xid = (uint8_t)xv;
  else _rf_xid++;
  _rf_count = (uint8_t)((_rf_len + LORA_REQ_PAYLOAD - 1) / LORA_REQ_PAYLOAD);
  _rf_next = millis();
  JsonWriter& w = *c.out;
  w.key("xid"); w.num(_rf_xid);
  w.key("frames"); w.num(_rf_count);
  return ST_OK;
}

void ConsoleIface::rfTick(uint32_t now) {
  if (!_rf_out || (int32_t)(now - _rf_next) < 0) return;
  uint8_t f[LORA_HDR + LORA_REQ_PAYLOAD];
  const size_t take = _rf_len - _rf_off < LORA_REQ_PAYLOAD ? _rf_len - _rf_off : LORA_REQ_PAYLOAD;
  f[0] = LORA_MARKER; f[1] = _rf_xid; f[2] = _rf_idx; f[3] = _rf_count;
  memcpy(f + LORA_HDR, _rf_out + _rf_off, take);
  if (!_rf_send(_rf_send_user, _rf_to, f, LORA_HDR + take)) { _rf_next = now + 200; return; }   // no packet free: try again
  _rf_off += take;
  _rf_idx++;
  _rf_next = now + LORA_FRAME_GAP_MS;
  if (_rf_off >= _rf_len) {
    wipe(_rf_out, _rf_len);
    free(_rf_out);
    _rf_out = nullptr;
  }
}

void ConsoleIface::onRfReply(const uint8_t* key, const uint8_t* frame, size_t n) {
  if (n <= LORA_REPLY_HDR) return;
  uint8_t* f = static_cast<uint8_t*>(malloc(n));
  if (!f) return;
  memcpy(f, frame + 3, n - 3);   // the three bytes before the xid become the header's marker
  f[0] = LORA_MARKER;
  static const uint8_t NO_SECRET[32] = {0};
  const LoraLink::Feed r = _rf.feed(key, NO_SECRET, nullptr, LoraLink::PATH_UNKNOWN, f, n - 3, LORA_REPLY_PAYLOAD, millis());
  free(f);
  if (r != LoraLink::F_COMPLETE) return;
  LoraLink::Peer* p = _rf.nextComplete();
  if (!p) return;
  char* data = static_cast<char*>(malloc(OUT_MAX));
  char* ev = static_cast<char*>(malloc(OUT_MAX));
  if (data && ev) {
    char hex[65];
    hexText(hex, key, 32);
    bool known = false;
    const uint32_t ts = knownSeconds(&known);
    const uint32_t seq = ++_clock.seq[SID_RF];
    int m = -1;
    JsonWriter w(data, OUT_MAX);
    w.beginObject();
    w.key("from"); w.str(hex);
    w.key("xid"); w.num(p->xid);
    w.key("message"); w.str(LoraLink::message(*p));
    w.endObject();
    if (w.ok()) {
      m = writeEvent(ev, OUT_MAX, STREAMS[SID_RF].name, seq, _epoch, known, ts, data);
      if (m > 0) m = _prov.sign(STREAMS[SID_RF].name, ev, (size_t)m, OUT_MAX);
    }
    if (m <= 0) {   // the reply, escaped, outgrew the event: say so, with its size, rather than send nothing
      JsonWriter e(data, OUT_MAX);
      e.beginObject();
      e.key("from"); e.str(hex);
      e.key("xid"); e.num(p->xid);
      e.key("error"); e.str("too-large");
      e.key("size"); e.unum(LoraLink::messageLen(*p));
      e.endObject();
      if (e.ok()) {
        m = writeEvent(ev, OUT_MAX, STREAMS[SID_RF].name, seq, _epoch, known, ts, data);
        if (m > 0) m = _prov.sign(STREAMS[SID_RF].name, ev, (size_t)m, OUT_MAX);
      }
    }
    if (m > 0) emit(SID_RF, ev, (size_t)m);
  }
  free(data);
  free(ev);
  _rf.release(*p);
}

}  // namespace Iface
