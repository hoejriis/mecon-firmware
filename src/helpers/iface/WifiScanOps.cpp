#include "WifiScanOps.h"

#include <stdio.h>
#include <string.h>

#include "IfaceJson.h"

#ifdef ENABLE_WIFI_INTERFACE
#include <Arduino.h>
#include "../wifi/WifiController.h"
#endif

namespace Iface {

#ifdef ENABLE_WIFI_INTERFACE

namespace {
// The configured slot whose SSID this is, or -1. A hidden network has no name to match.
int profileOf(const WifiProfiles* p, const char* ssid) {
  if (!p || !ssid[0]) return -1;
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++)
    if (p->configured(i) && strcmp(p->ssid(i), ssid) == 0) return i;
  return -1;
}
}  // namespace

Status opWifiScan(OpContext& c, const char* refusal) {
  if (refusal) { c.error = refusal; return ST_REFUSED; }
  const JsonDoc& d = *c.doc;
  bool fresh = false;
  const int ft = c.req->args >= 0 ? jsonFind(d, c.req->args, "fresh") : -1;
  if (ft >= 0 && !jsonGetBool(d, ft, &fresh)) { c.error = "bad-fresh"; return ST_INVALID; }
  int64_t from = 0;
  const int fr = c.req->args >= 0 ? jsonFind(d, c.req->args, "from") : -1;
  if (fr >= 0 && !jsonGetInt(d, fr, 0, 0x7fffffff, &from)) { c.error = "bad-from"; return ST_INVALID; }
  WifiController& wc = wifiController();
  if (fresh && from == 0) {
    uint32_t wait_s = 0;
    const WifiController::ScanView v = wc.scanView(true, &wait_s);
    if (v == WifiController::ScanView::Off) { c.error = "wifi-off"; return ST_FAILED; }
    if (v == WifiController::ScanView::Wait) { c.error = "scanning"; c.wait_s = wait_s; return ST_BUSY; }
  }
  const WifiCore* core = wc.core();
  const bool known = core->scanKnown();
  const bool ok = known && core->lastScanOk();
  JsonWriter& w = *c.out;
  w.key("ok"); w.boolean(ok);
  w.key("age_s"); if (known) w.unum(core->lastScanAgeMs(millis()) / 1000); else w.null();
  w.key("heard"); w.unum(ok ? core->lastScanHeard() : 0);
  w.key("networks"); w.beginArray();
  const uint32_t count = ok ? wc.scanCount() : 0;
  uint32_t i = (uint32_t)from;
  size_t used = 0;
  uint32_t sent = 0;
  for (; i < count && sent < WIFI_SCAN_PAGE; i++) {
    const WifiController::ScanRecord* r = wc.scanRecord((uint8_t)i);
    char buf[360];
    JsonWriter o(buf, sizeof(buf));
    o.beginObject();
    o.key("ssid"); o.str(r->ssid);
    char mac[18];
    snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", r->bssid[0], r->bssid[1], r->bssid[2], r->bssid[3], r->bssid[4], r->bssid[5]);
    o.key("bssid"); o.str(mac);
    o.key("channel"); if (r->channel) o.unum(r->channel); else o.null();
    o.key("rssi"); o.num(r->rssi);
    const char* auth = WifiCore::authName((WifiAuth)r->auth);
    o.key("auth"); if (auth) o.str(auth); else o.null();
    const int slot = profileOf(wc.profiles(), r->ssid);
    o.key("profile"); if (slot >= 0) o.unum((uint32_t)slot); else o.null();
    o.endObject();
    if (!o.ok()) continue;
    if (used && used + o.size() + 1 > WIFI_SCAN_BUDGET) break;
    w.raw(buf, o.size());
    used += o.size() + 1;
    sent++;
  }
  w.endArray();
  w.key("next"); if (i < count) w.unum(i); else w.null();
  return ST_OK;
}

#else

Status opWifiScan(OpContext& c, const char*) { c.error = "unsupported"; return ST_UNKNOWN_OP; }

#endif

}  // namespace Iface
