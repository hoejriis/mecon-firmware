#include "MeconIface.h"
#include <helpers/BleEvents.h>
#include <helpers/BleStart.h>
#include <helpers/Uptime.h>
#include <helpers/BatterySleepRun.h>
#include <helpers/BootTrace.h>
#include <helpers/iface/DevIdHello.h>
#include <helpers/iface/Wipe.h>
#ifdef ENABLE_MECON_IFACE
#include "MyMesh.h"
#include <helpers/MeconVersion.h>
#include <helpers/MemStats.h>
#include <helpers/NrfWorker.h>
#include <helpers/HeapFloor.h>
#include <helpers/HeapWatch.h>
#include <helpers/Posture.h>
#include <helpers/cli/CliPolicy.h>
#include <helpers/cli/MeconCli.h>
#include <helpers/cli/CliRegistry.h>
#include <helpers/BaseSerialInterface.h>
#include <helpers/ArduinoSerialInterface.h>
#include <helpers/CryptoRNG.h>
#include <helpers/iface/IfaceConfig.h>
#include <helpers/iface/AuditOps.h>
#include <helpers/iface/CliRunOps.h>
#include <helpers/iface/Streams.h>
#include <helpers/iface/Observe.h>
#include <helpers/updates/UpdB64.h>
#include <helpers/updates/UpdFeatures.h>
#include <helpers/updates/UpdSlot.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace Iface;

namespace {

MeconIface* self(OpContext& c) { return static_cast<MeconIface*>(c.user); }

void hexOf(char* out, const uint8_t* b, size_t n) {
  static const char H[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) { out[2 * i] = H[b[i] >> 4]; out[2 * i + 1] = H[b[i] & 15]; }
  out[2 * n] = 0;
}

// Where hello stops adding capabilities, as the size of the result so far: the result limit (1,536 bytes), less the
// signature (99), the op and counters it adds (about 60), the closing of the array and result and a `next` member.
const size_t HELLO_SIGNED_BUDGET = 1350;
const size_t HELLO_PLAIN_BUDGET = 1500;
// Over LoRa a whole reply is at most LORA_MSG_MAX (1,024 bytes): the signed envelope, about 230 bytes without a nonce,
// leaves this much for the hello's body before it pages.
const size_t HELLO_LORA_BUDGET = 700;

const char* const CAPABILITIES[] = {"hello", "status.get", "config.schema", "config.get", "config.apply",
                                    "sub.start", "sub.stop", "posture.set", "rf.request", "rf.bulk", "rf.status", "report.now", "standing.put", "standing.list", "standing.remove", "report.list", "report.ack", "deployment.get", "deployment.provision",
                                    "deployment.authority_update", "deployment.reset", "deployment.set_unlock", "deployment.continuity.put", "deployment.continuity.export",
                                    "deployment.unlock_challenge", "deployment.unlock", "identity.rotate", "identity.rotation", "identity.get", "clock.get", "clock.set", "clock.back", "advert.send", "device.reboot", "device.reset", "identity.key.export",
                                    "job.get", "job.list", "job.ack", "job.cancel", "job.confirm",
                                    "update.manifest", "update.status", "update.offer", "update.chunk",
                                    "contact.list", "contact.get", "contact.put", "contact.remove", "contact.protect", "contact.capacity",
                                    "message.send", "message.get", "message.list", "message.ack",
                                    "inbox.list", "inbox.ack", "message.deliver", "lora.trace",
                                    "identity.delegate.put", "identity.delegate.delete", "identity.delegate.list",
                                    "scope.default.get", "scope.default.set", "scope.default.clear", "audit.list", "debug.list"
                                    , "cli.run"
#ifdef UPD_LORA
                                    , "update.manifest.part"
#endif
#ifdef UPD_FLOOR_RECOVER
                                    , "update.floor.recover"
#endif
#if defined(BLE_PIN_CODE)
                                    , "ble.bonds", "ble.pin.get", "ble.pin.set"
#endif
#ifdef ENABLE_WIFI_INTERFACE
                                    , "diag.wifi.scan"
#endif
#if defined(ENABLE_WIFI_INTERFACE) || defined(ENABLE_MQTT)
                                    , "net.profile.clear", "net.restart"
#endif
#ifdef ENABLE_MQTT
                                    , "mqtt.profile.anchor"
#endif
#ifdef MAX_GROUP_CHANNELS
                                    , "channel.list", "channel.get", "channel.put", "channel.remove",
                                    "mgmt.channel.get", "mgmt.channel.bind", "mgmt.channel.rotate", "mgmt.channel.unbind"
#endif
                                    };

Status opHello(OpContext& c);
Status opIdentityGet(OpContext& c);
Status opClockGet(OpContext& c);
Status opClockSet(OpContext& c);
Status opAdvertSend(OpContext& c);
Status opDeviceReboot(OpContext& c);
Status opDeviceResetW(OpContext& c);
Status opBleBonds(OpContext& c);
Status opAuditListW(OpContext& c);
Status opDebugListW(OpContext& c);
Status opWifiScanW(OpContext& c);
Status opCliRunW(OpContext& c);
Status opNetClear(OpContext& c);
Status opNetAnchor(OpContext& c);
Status opNetRestartW(OpContext& c);
Status opBlePin(OpContext& c);
Status opBlePinSet(OpContext& c);
Status opClockBack(OpContext& c);
Status opContactCapacity(OpContext& c);
Status opKeyExportW(OpContext& c);
Status opStatus(OpContext& c);
Status opLoraTrace(OpContext& c);
Status opMsgSend(OpContext& c);
Status opMsgGet(OpContext& c);
Status opMsgList(OpContext& c);
Status opMsgAck(OpContext& c);
Status opInbList(OpContext& c);
Status opInbAck(OpContext& c);
Status opMsgDeliver(OpContext& c);
Status opSchema(OpContext& c);
Status opGet(OpContext& c);
Status opApply(OpContext& c);
Status opRfRequest(OpContext& c);
Status opRfBulk(OpContext& c);
Status opRfStatus(OpContext& c);
Status opReportNow(OpContext& c);
Status opStandingPut(OpContext& c);
Status opStandingList(OpContext& c);
Status opStandingRemove(OpContext& c);
Status opReportList(OpContext& c);
Status opReportAck(OpContext& c);
Status opPostureW(OpContext& c);
Status opSubStart(OpContext& c);
Status opSubStop(OpContext& c);
Status opJobGet(OpContext& c) { return self(c)->jobs().opGet(c); }
Status opJobList(OpContext& c) { return self(c)->jobs().opList(c); }
Status opJobAck(OpContext& c) { return self(c)->jobs().opAck(c); }
Status opJobCancel(OpContext& c) { return self(c)->jobs().opCancel(c); }
Status opJobConfirm(OpContext& c) { return self(c)->jobs().opConfirm(c); }
Status opUpdManifest(OpContext& c) { return self(c)->updates().opManifest(c, millis()); }
Status opUpdStatus(OpContext& c) { return self(c)->updates().opStatus(c); }
Status opUpdOffer(OpContext& c) { return self(c)->updates().opOffer(c, millis()); }
Status opUpdChunk(OpContext& c) { return self(c)->updates().opChunk(c, millis()); }
#ifdef UPD_FLOOR_RECOVER
Status opUpdFloorRecover(OpContext& c) { return self(c)->updates().opFloorRecover(c, self(c)->auditCaller()); }
#endif
#ifdef UPD_LORA
Status opUpdManifestPart(OpContext& c) { return self(c)->updates().opManifestPart(c, millis()); }
#endif
#if defined(SIM_FREE_HEAP) && defined(UPD_LORA)
// Only in the simulator, until a later slice wires the LoRa link: one bulk frame, as hex, as the target heard it at this
// moment, and the answer the transfer gave to it (hex, or null). No frame: only the answer that is waiting.
Status opUpdLoraFrame(OpContext& c) {
  uint8_t f[Iface::BULK_ROOM + 8];
  size_t n = 0;
  char text[2 * sizeof(f) + 1];
  const int t = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "frame") : -1;
  if (t >= 0) {
    if (!jsonGetString(*c.doc, t, text, sizeof(text), CS_ANY, 2) || strlen(text) % 2) return ST_INVALID;
    for (n = 0; text[2 * n]; n++) {
      unsigned v;
      if (sscanf(text + 2 * n, "%2x", &v) != 1) return ST_INVALID;
      f[n] = (uint8_t)v;
    }
    self(c)->updates().loraFrame(f, n, millis());
  }
  uint8_t a[Iface::ANSWER_LEN];
  JsonWriter& w = *c.out;
  w.key("answer");
  if (self(c)->updates().loraAnswer(a)) { char h[2 * sizeof(a) + 1]; hexOf(h, a, sizeof(a)); w.str(h); } else w.null();
  return ST_OK;
}
#endif
Status opContList(OpContext& c);
Status opContGet(OpContext& c);
Status opContPut(OpContext& c);
Status opContRemove(OpContext& c);
Status opContProtect(OpContext& c);
Status opChanList(OpContext& c);
Status opChanGet(OpContext& c);
Status opChanPut(OpContext& c);
Status opChanRemove(OpContext& c);
Status opMgmtGetW(OpContext& c);
Status opMgmtBindW(OpContext& c);
Status opMgmtRotateW(OpContext& c);
Status opMgmtUnbindW(OpContext& c);
Status opScopeGetW(OpContext& c);
Status opScopeSetW(OpContext& c);
Status opScopeClearW(OpContext& c);

// The operation's class is the least it needs; each config key is decided again by its own CLI line (IfaceConfig).
const OpEntry OPS[] = {
  {"hello", opHello, PRIV_READ, false},
  {"status.get", opStatus, PRIV_READ, false},
  {"lora.trace", opLoraTrace, PRIV_READ, false},
  {"config.schema", opSchema, PRIV_READ, false},
  {"config.get", opGet, PRIV_READ, false},
  {"config.apply", opApply, PRIV_WRITE, true},
  {"rf.request", opRfRequest, PRIV_WRITE, false},
  {"rf.bulk", opRfBulk, PRIV_WRITE, false},
  {"rf.status", opRfStatus, PRIV_READ, false},
  {"report.now", opReportNow, PRIV_WRITE, false},
  {"standing.put", opStandingPut, PRIV_WRITE, true},
  {"standing.list", opStandingList, PRIV_READ, false},
  {"standing.remove", opStandingRemove, PRIV_WRITE, true},
  {"report.list", opReportList, PRIV_READ, false},
  {"report.ack", opReportAck, PRIV_WRITE, false},
  // The default flood scope (frames 63 and 64); a change confirm-or-revert for anyone but the cable.
  {"scope.default.get", opScopeGetW, PRIV_READ, false},
  {"scope.default.set", opScopeSetW, PRIV_WRITE, true},
  {"scope.default.clear", opScopeClearW, PRIV_WRITE, true},
  {"posture.set", opPostureW, PRIV_WRITE, true},
  {"sub.start", opSubStart, PRIV_READ, false},
  {"sub.stop", opSubStop, PRIV_READ, false},
  {"deployment.get", MeconIface::opDeployGet, PRIV_READ, false},
  {"deployment.provision", MeconIface::opDeployProvision, PRIV_WRITE, true},
  {"deployment.authority_update", MeconIface::opDeployUpdate, PRIV_WRITE, true},
  {"deployment.reset", MeconIface::opDeployReset, PRIV_WRITE, true},
  {"deployment.set_unlock", MeconIface::opDeploySetUnlock, PRIV_WRITE, true},
  {"deployment.continuity.put", MeconIface::opContinuityPut, PRIV_WRITE, true},
  {"deployment.continuity.export", MeconIface::opContinuityExport, PRIV_READ, false},   // never cached
  // The handshake is never cached: a stored "unlocked" must not answer a request after the unlock has lapsed.
  {"deployment.unlock_challenge", MeconIface::opDeployUnlockChallenge, PRIV_WRITE, false},
  {"deployment.unlock", MeconIface::opDeployUnlock, PRIV_WRITE, false},
  {"identity.rotate", MeconIface::opIdentityRotate, PRIV_WRITE, false},   // never answered from the cache: it must run once
  {"identity.rotation", MeconIface::opIdentityRotation, PRIV_READ, false},
  {"identity.get", opIdentityGet, PRIV_READ, false},
  {"clock.get", opClockGet, PRIV_READ, false},
  {"clock.set", opClockSet, PRIV_WRITE, true},
  // The cable alone (owner, 2026-11-04): the handler checks, since a signature passes the destructive class.
  {"clock.back", opClockBack, PRIV_DESTRUCTIVE, true},
  {"advert.send", opAdvertSend, PRIV_WRITE, true},
  {"device.reboot", opDeviceReboot, PRIV_REBOOT, true},
  {"device.reset", opDeviceResetW, PRIV_DESTRUCTIVE, true},
  {"ble.bonds", opBleBonds, PRIV_READ, false},
  // The posture class (the CLI's `get audit`, the logs stream) is checked in the handler, as for sub.start logs.
  {"audit.list", opAuditListW, PRIV_READ, false},
  {"debug.list", opDebugListW, PRIV_READ, false},   // a key to the device, on a link that may carry it: checked in the handler
#ifdef ENABLE_WIFI_INTERFACE
  {"diag.wifi.scan", opWifiScanW, PRIV_READ, false},   // as debug.list, with the private class (DEBUG.md section 1)
#endif
  // One console line, signed (CliRunOps.h): the handler refuses an unsigned caller, the line is decided by the table.
  {"cli.run", opCliRunW, PRIV_WRITE, true},
#if defined(ENABLE_WIFI_INTERFACE) || defined(ENABLE_MQTT)
  {"net.profile.clear", opNetClear, PRIV_WRITE, true},
  {"net.restart", opNetRestartW, PRIV_REBOOT, true},   // the reboot class: it interrupts the links, as a reboot does (#800)
#endif
#ifdef ENABLE_MQTT
  {"mqtt.profile.anchor", opNetAnchor, PRIV_WRITE, true},
#endif
  // Never answered from the cache: a PIN must not sit in the result cache for a later caller's retry.
  {"ble.pin.get", opBlePin, PRIV_READ, false},
  // Never answered from the cache either: a retry must not be told a PIN was set by an earlier caller's request.
  {"ble.pin.set", opBlePinSet, PRIV_WRITE, false},
  // The handler decides who may have it (KeyExportOps.h), so it is never answered from the cache.
  {"identity.key.export", opKeyExportW, PRIV_READ, false},
  // Reading a job and acknowledging its result are of the read class (the result belongs to whoever may read it);
  // cancelling and confirming change the device. The three that change something keep their result (OPERATIONS.md 5.1).
  {"job.get", opJobGet, PRIV_READ, false},
  {"job.list", opJobList, PRIV_READ, false},
  {"job.ack", opJobAck, PRIV_READ, true},
  {"job.cancel", opJobCancel, PRIV_WRITE, true},
  {"job.confirm", opJobConfirm, PRIV_WRITE, true},
  // Staging a manifest changes nothing persistent; it is for any caller with read (UPDATES.md section 8).
  {"update.manifest", opUpdManifest, PRIV_READ, false},
#ifdef UPD_LORA
  {"update.manifest.part", opUpdManifestPart, PRIV_READ, false},
#endif
#if defined(SIM_FREE_HEAP) && defined(UPD_LORA)
  {"update.lora.frame", opUpdLoraFrame, PRIV_READ, false},
#endif
  {"update.status", opUpdStatus, PRIV_READ, false},
  // The offer is of the update class and keeps its result: a retry gets the same job and transfer token back. A chunk
  // is authorised by that token (DeployAuth::preAuthorize lets it through to the handler) and is not kept: its answer
  // is the offset expected next, which a retry asks again.
  {"update.offer", opUpdOffer, PRIV_UPDATE, true},
  {"update.chunk", opUpdChunk, PRIV_READ, false},
#ifdef UPD_FLOOR_RECOVER
  // Signed only (the handler refuses any other caller), at once, and kept like the offer: the same signed bytes get the
  // same answer back and never run twice.
  {"update.floor.recover", opUpdFloorRecover, PRIV_UPDATE, true},
#endif
#ifdef MAX_GROUP_CHANNELS
  // The native contact table (OPERATIONS.md section 5.1): no shared secret in a read, no grant in a write.
  {"contact.list", opContList, PRIV_READ, false},
  {"contact.get", opContGet, PRIV_READ, false},
  {"contact.put", opContPut, PRIV_WRITE, true},
  {"contact.remove", opContRemove, PRIV_WRITE, true},
  {"contact.protect", opContProtect, PRIV_WRITE, true},
  {"contact.capacity", opContactCapacity, PRIV_READ, false},
  // Native messages (OPERATIONS.md section 6): a read of the outcomes shows who a message went to, so it is private.
  {"message.send", opMsgSend, PRIV_WRITE, true},
  {"message.get", opMsgGet, PRIV_READ, false},
  {"message.list", opMsgList, PRIV_READ, false},
  {"message.ack", opMsgAck, PRIV_READ, false},
  // Received messages (section 6.4): their text and sender are private, and neither read touches the native queue.
  {"inbox.list", opInbList, PRIV_READ, false},
  {"inbox.ack", opInbAck, PRIV_READ, false},
  // A write, and kept by id: a retry whose reply was lost is the same delivery (section 6.5).
  {"message.deliver", opMsgDeliver, PRIV_WRITE, true},
  // Delegated receive identities (AUTHORITY.md section 10b): the sealed key is never kept in the result cache, and a list
  // reads public keys only.
  {"identity.delegate.put", MeconIface::opDelegatePut, PRIV_WRITE, false},
  {"identity.delegate.delete", MeconIface::opDelegateDelete, PRIV_WRITE, true},
  {"identity.delegate.list", MeconIface::opDelegateList, PRIV_READ, false},
  // The native channel table; the secret is written, never read (OPERATIONS.md section 5.1).
  {"channel.list", opChanList, PRIV_READ, false},
  {"channel.get", opChanGet, PRIV_READ, false},
  {"channel.put", opChanPut, PRIV_WRITE, true},
  {"channel.remove", opChanRemove, PRIV_WRITE, true},
  // The management channel binding (MANAGEMENT_CHANNEL.md); bind, rotate and unbind confirm-or-revert for a remote caller.
  {"mgmt.channel.get", opMgmtGetW, PRIV_READ, false},
  {"mgmt.channel.bind", opMgmtBindW, PRIV_WRITE, true},
  {"mgmt.channel.rotate", opMgmtRotateW, PRIV_WRITE, true},
  {"mgmt.channel.unbind", opMgmtUnbindW, PRIV_WRITE, true},
#endif
};

}  // namespace

// ---- operations

namespace {

// identity.get: the node key and device id, with the device id's signature, as hello gives them (OPERATIONS.md 5.1).
Status opIdentityGet(OpContext& c) {
  MeconIface* m = self(c);
  MyMesh* mesh = m->mesh();
  JsonWriter& w = *c.out;
  char nk[2 * PUB_KEY_SIZE + 1];
  hexOf(nk, mesh->self_id.pub_key, PUB_KEY_SIZE);
  w.key("device_id"); w.str(m->deviceIdHex());
  w.key("node_key"); w.str(nk);
  return writeDeviceIdSig(c, mesh->self_id, m->deviceIdHex());
}
// clock.get: wall-clock seconds; null while the clock is not set.
Status opClockGet(OpContext& c) {
  const uint32_t t = self(c)->mesh()->getRTCClock()->knownTime();
  c.out->key("epoch"); if (t) c.out->unum(t); else c.out->null();
  return ST_OK;
}
// clock.set: {"epoch": n}, forward only, as CMD_SET_DEVICE_TIME; the answer is the clock after it.
Status opClockSet(OpContext& c) {
  int64_t t;
  if (c.req->args < 0 || !jsonGetInt(*c.doc, jsonFind(*c.doc, c.req->args, "epoch"), 1, 0xFFFFFFFFLL, &t)) return ST_INVALID;
  MyMesh* mesh = self(c)->mesh();
  if (!mesh->setClockForward((uint32_t)t)) { c.error = "backwards"; return ST_FAILED; }
  c.out->key("epoch"); c.out->unum(mesh->getRTCClock()->getCurrentTime());
  return ST_OK;
}
// advert.send: {"flood": true} floods the self advert in the default scope; without it, zero hop. As CMD_SEND_SELF_ADVERT.
Status opAdvertSend(OpContext& c) {
  bool flood = false;
  const int tf = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "flood") : -1;
  if (tf >= 0 && !jsonGetBool(*c.doc, tf, &flood)) return ST_INVALID;
  if (!self(c)->mesh()->sendSelfAdvert(flood)) { c.error = "busy"; return ST_FAILED; }   // no packet to build it in
  c.out->key("flood"); c.out->boolean(flood);
  return ST_OK;
}
// device.reboot: answered first, then the reboot (1.5 s, or the LoRa delay so that the answer goes out).
Status opDeviceReboot(OpContext& c) { self(c)->rebootSoon(); return ST_OK; }
// ble.bonds: how many centrals the BLE stack holds a bond for, null while the stack is not running (Wi-Fi mode, or
// Hardened with the default PIN), and whether a clear asked for by device.reset bonds still waits for a BLE start.
Status opBleBonds(OpContext& c) {
  MeconIface* m = self(c);
  if (!m->bleBonds()) { c.error = "no-ble"; return ST_FAILED; }
  const int n = m->bleBonds()();
  JsonWriter& w = *c.out;
  w.key("count"); if (n >= 0) w.unum((uint32_t)n); else w.null();
  w.key("clear_pending"); w.boolean(m->mesh()->bondsClearPending());
  return ST_OK;
}

// ble.pin.get: the BLE passkey in use (SECURITY_AND_AUTHORITY: physical USB and authenticated management). The cable may
// read it on any device, enrolled or not (owner, 2026-11-09: a person at the device needs it to pair a phone); a member's
// signed request may, with its nonce (DepWrapper: sensitive); a verified broker session only on a device with no
// Deployment record. Every other caller, a paired phone among them, is refused.
Status opBlePin(OpContext& c) {
  MeconIface* m = self(c);
  const Cli::Principal p = Cli::principalOf(m->callerContext());
  const bool ok = p == Cli::P_CABLE || p == Cli::P_SIGNED || (p == Cli::P_MQTT && !m->enrolled());
  if (!ok) { c.error = "not-over-this-link"; return ST_REFUSED; }
  JsonWriter& w = *c.out;
  w.key("pin"); w.unum(m->mesh()->getBLEPin());
  return ST_OK;
}

// ble.pin.set {"pin"}: the CLI's `set pin` and CMD_SET_DEVICE_PIN, of the write class, so the privilege table keeps a
// phone paired with a published default PIN out. The answer never carries the PIN.
Status opBlePinSet(OpContext& c) {
  int64_t pin;
  if (c.req->args < 0 || !jsonGetInt(*c.doc, jsonFind(*c.doc, c.req->args, "pin"), 0, 999999, &pin)) return ST_INVALID;
  if (!self(c)->mesh()->setStoredBlePin((uint32_t)pin)) { c.error = "bad-pin"; return ST_INVALID; }
  c.out->key("reboot_needed"); c.out->boolean(true);
  return ST_OK;
}

// clock.back {"epoch"}: the CLI's `clock back`, from the cable only, as decided on 2026-11-04; audited as clock-back.
Status opClockBack(OpContext& c) {
  MeconIface* m = self(c);
  if (Cli::principalOf(m->callerContext()) != Cli::P_CABLE) { c.error = "cable-only"; return ST_REFUSED; }
  int64_t t;
  if (c.req->args < 0 || !jsonGetInt(*c.doc, jsonFind(*c.doc, c.req->args, "epoch"), 1, 0xFFFFFFFFLL, &t)) return ST_INVALID;
  MyMesh* mesh = m->mesh();
  const uint32_t before = mesh->getRTCClock()->getCurrentTime();
  if (!mesh->setClockBack((uint32_t)t, m->auditCaller())) { c.error = "not-earlier"; return ST_FAILED; }
  c.out->key("epoch"); c.out->unum((uint32_t)t);
  c.out->key("back_s"); c.out->unum(before - (uint32_t)t);
  return ST_OK;
}

// contact.capacity: every figure of `get contacts.capacity` (docs/CONTACTS.md), in its names.
Status opContactCapacity(OpContext& c) {
  MyMesh* mesh = self(c)->mesh();
  const ContactStoreStats st = mesh->contactStore().stats();
  JsonWriter& w = *c.out;
  w.key("store"); w.str(st.persistent ? "adaptive" : "ram-only");
  w.key("used"); w.unum(st.used);
  w.key("capacity"); w.unum(st.capacity);
  w.key("cache_used"); w.unum(st.cache_used);
  w.key("cache_slots"); w.unum(st.cache_slots);
  w.key("pinned"); w.unum(st.pinned);
  w.key("favourites"); w.unum(st.favourites);
  w.key("evicted"); w.unum(st.evictions);
  w.key("refused_full"); w.unum(st.refused_full);
  w.key("refused_all_favourites"); w.unum(st.refused_all_favourites);
  w.key("loads"); w.unum(st.loads);
  w.key("damaged"); w.unum(st.damaged);
  w.key("write_errors"); w.unum(st.write_errors);
  w.key("ram_bytes"); w.unum(st.ram_bytes);
  w.key("unmigrated"); w.unum(mesh->unmigratedContacts());
  return ST_OK;
}

Status opKeyExportW(OpContext& c) {
  MeconIface* m = self(c);
  const Cli::Context& ctx = m->callerContext();
  const Dep::Member* member = m->authState().signingMember();
#if ENABLE_PRIVATE_KEY_EXPORT
  const bool allowed = true;
#else
  const bool allowed = false;
#endif
  KeyExportHost h{&m->mesh()->self_id, allowed, true, Cli::principalOf(ctx), ctx.posture != Posture::NORMAL,
                  m->authState().state(), member ? member->public_key : nullptr, member ? member->instance_id : nullptr,
                  m->authState().signingJob()};
  return Iface::opKeyExport(c, h);
}

Status opDeviceResetW(OpContext& c) {
  ResetHost h = self(c)->resetHost();
  return opDeviceReset(c, h);
}

Status opAuditListW(OpContext& c) { return opAuditList(c, MeconIface::streamAllow, self(c)); }
Status opDebugListW(OpContext& c) { return opDebugList(c, MeconIface::debugAllow(self(c), Cli::C_POSTURE)); }
Status opWifiScanW(OpContext& c) { return opWifiScan(c, MeconIface::debugAllow(self(c), Cli::C_PRIVATE)); }
Status opCliRunW(OpContext& c) { return self(c)->cliRunOp(c); }
Status opNetClear(OpContext& c) {
  NetProfileHost h = self(c)->netHost();
  return opNetProfileClear(c, h);
}
Status opNetAnchor(OpContext& c) {
  NetProfileHost h = self(c)->netHost();
  return opMqttAnchor(c, h);
}
Status opNetRestartW(OpContext& c) {
  NetProfileHost h = self(c)->netHost();
  return opNetRestart(c, h);
}

Status opHello(OpContext& c) {
  MeconIface* m = self(c);
  MyMesh* mesh = m->mesh();
  JsonWriter& w = *c.out;
  char key[2 * PUB_KEY_SIZE + 1];
  hexOf(key, mesh->self_id.pub_key, PUB_KEY_SIZE);
  w.key("interface"); w.str("1.0");
  w.key("device_id"); w.str(m->deviceIdHex());
  w.key("node_key"); w.str(key);
  const Status ds = writeDeviceIdSig(c, mesh->self_id, m->deviceIdHex());
  if (ds != ST_OK) return ds;
  w.key("role"); w.str("companion");
  w.key("hardware"); w.str(mesh->hardwareName());
  w.key("firmware"); w.str(mecon::versionFull());
  w.key("variant"); w.str(MECON_VARIANT);
  w.key("upstream"); w.str(MECON_UPSTREAM_BASE);
  w.key("epoch"); w.unum(m->epoch());
#ifdef MECON_IFACE_SERIAL_RX
  if (m->curLinkIsCable()) {   // what a request may take on the wire and still arrive whole (DEVICE_INTERFACE section 2)
    w.key("limits"); w.beginObject();
    w.key("rx_bytes"); w.unum(MECON_IFACE_SERIAL_RX - (MAX_FRAME_SIZE + 3));   // the ring less one frame and its header
    w.endObject();
  }
#endif
  m->updates().writeAttestation(w);   // the image of an update job, while it awaits confirmation (UPDATES.md section 7)
  // The channel nonce of the link this reply goes to, only once a Deployment record exists (AUTHORITY.md section 7.1).
  const char* nonce = m->helloNonce();
  if (nonce && nonce[0]) { w.key("channel_nonce"); w.str(nonce); }
  // The list is paged (`cursor` in, `next` out, as DEVICE_INTERFACE.md says) once it would not leave room for the
  // signature: an enrolled device signs the result, and a nonce adds a second device-id signature, which together
  // outgrew the 1,536-byte result on a build with every stream. Most hellos fit in one page and carry no `next`.
  int64_t from = 0;
  const int ct = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "cursor") : -1;
  if (ct >= 0 && !jsonGetInt(*c.doc, ct, 0, 255, &from)) return ST_INVALID;
  const size_t room = m->onLora() ? HELLO_LORA_BUDGET : m->enrolled() ? HELLO_SIGNED_BUDGET : HELLO_PLAIN_BUDGET;
  unsigned idx = 0;
  int next = -1;
  const bool lora = m->onLora();
  // `feature`: a capability that names no operation (UPD_LORA_DEFLATE_CAPABILITY), listed on every link.
  auto add = [&](const char* cap, bool feature = false) {
    if (lora && !feature && !loraOpAllowed(cap)) return;   // an operation or stream this link does not carry is not offered on it
    if (idx++ < (unsigned)from || next >= 0) return;
    if (w.size() + strlen(cap) + 3 > room) { next = (int)idx - 1; return; }
    w.str(cap);
  };
  w.key("capabilities"); w.beginArray();
  // hello and the streams first, so a manager reading only the first page still has what it subscribes to.
  add(CAPABILITIES[0]);
  const size_t hello_first = 1;
  const uint32_t streams = m->streamsProduced();
  for (int sid = 0; sid < STREAM_COUNT; sid++) {
    if (!(streams & (1u << sid))) continue;
    char cap[24];
    snprintf(cap, sizeof(cap), "stream.%s", STREAMS[sid].name);
    add(cap);
  }
  for (size_t i = hello_first; i < sizeof(CAPABILITIES) / sizeof(CAPABILITIES[0]); i++) add(CAPABILITIES[i]);
#ifdef UPD_LORA_DEFLATE_CAPABILITY
  add(UPD_LORA_DEFLATE_CAPABILITY, true);   // takes a manifest that names a deflate transfer (LORA_UPDATES.md section 6)
#endif
  if (Upd::slotIsLoaderBoard()) add(UPD_STAGE_APPLY_CAPABILITY, true);   // applies a stage image (UPDATES.md section 3.1)
  w.endArray();
  if (next >= 0) { w.key("next"); w.num(next); }
  return ST_OK;
}

// The health fields, shared by status.get and the health stream so the two never disagree.
// `stream`: the health stream also carries the battery level; status.get does not (its whole answer must fit one signed
// LoRa reply).
void writeHealth(JsonWriter& w, MyMesh* mesh, bool stream = false) {
  const MemStats ms = memStats();
  HealthHead h;
  h.uptime_s = Uptime::secs(millis());
  h.heap_known = ms.known;
  h.free = ms.free; h.largest = ms.largest; h.min_free = ms.min_free; h.loop_stack_free = ms.loop_stack_free;
  h.worker_stack_free = ms.known ? NrfWorker::workerStackFree() : 0;
  h.psram = ms.psram;
  h.battery_mv = mesh->batteryMilliVolts();
  writeHealthHead(w, h, &board, stream);
  writeContactCounts(w, mesh->getNumContacts(), mesh->getContactCapacity());
}

// status.get's "lora_tx", once a LoRa management frame has been queued here: a message's first frame apart from the rest,
// queued and on air, then those that failed or waited for airtime, and any the trace lost track of.
void writeLoraTx(JsonWriter& w, const Iface::LoraTxTrace& t) {
  if (!t.any()) return;
  const Iface::LoraTxTrace::Counts& c = t.counts();
  w.key("lora_tx"); w.beginObject();
  w.key("first_queued"); w.unum(c.first_queued);
  w.key("first_sent"); w.unum(c.first_sent);
  w.key("rest_queued"); w.unum(c.rest_queued);
  w.key("rest_sent"); w.unum(c.rest_sent);
  w.key("failed"); w.unum(c.failed);
  w.key("held"); w.unum(c.held);
  w.key("untracked"); w.unum(c.untracked);
  w.endObject();
}

// lora.trace: the frame timing, apart from status.get (#542).
Status opLoraTrace(OpContext& c) {
  self(c)->writeLoraTrace(*c.out);
  return ST_OK;
}

Status opStatus(OpContext& c) {
  MeconIface* m = self(c);
  MyMesh* mesh = m->mesh();
  JsonWriter& w = *c.out;
  w.key("device_id"); w.str(m->deviceIdHex());
  w.key("epoch"); w.unum(m->epoch());
  writeHealth(w, mesh);
#ifdef ENABLE_CONNMODE
  w.key("connectivity"); w.str(mesh->getConnectivityMode() == ConnMode::WIFI ? "wifi" : "ble");
#endif
  if (BleStart::state() != BleStart::NOT_TRIED) { w.key("ble_started"); w.boolean(BleStart::state() == BleStart::STARTED); }
  w.key("posture"); w.str(Posture::isHardened(mesh->postureValue()) ? "hardened" : "normal");
  m->writeDeploymentStatus(w, Posture::isHardened(mesh->postureValue()));
  m->jobs().writeStatus(w);
  m->lora().writeCounts(w);
  if (!m->onLora()) {   // over LoRa the whole status is near what one signed reply carries: these would tip it over (#539)
    m->writeRfCounts(w);   // the manager side: replies to this Companion's rf.request (#531)
    writeLoraTx(w, mesh->loraTx());   // what became of the LoRa management frames this node queued (#542)
    if (const uint32_t d = m->eventsDropped()) { w.key("events_dropped"); w.unum(d); }   // a usig_seq gap's cause (#536)
    if (const uint32_t d = ArduinoSerialInterface::txDropped()) { w.key("cable_dropped"); w.unum(d); }   // a host that stopped reading (#550)
    writeLastHang(w);   // what the loop was doing when the last boot ended in a watchdog reset (HangCrumb.h)
  }
  w.key("messages"); w.beginObject();   // a manager that reconnects learns there are outcomes to collect
  w.key("open"); w.num(m->messages() ? m->messages()->open() : 0);
  w.key("owed"); w.num(m->messages() ? m->messages()->owed() : 0);
  w.endObject();
  w.key("inbox"); w.beginObject();      // the same for what was received, counted even while no slots exist
  w.key("received"); w.unum(m->inbox().received());
  w.key("unread"); w.num(m->inbox().unread());
  w.key("lost"); w.unum(m->inbox().lost());
  w.endObject();
  m->updates().writeAttestation(w);
  return ST_OK;
}

// sub.start / sub.stop on the calling transport (Streams.h): the stream table decides names, bounds and the reply.
Status opSubStart(OpContext& c) {
  MeconIface* m = self(c);
  int started;
  const uint32_t now = millis();
  Iface::SubSet* set = m->currentSubs();
  const bool had_debug = set && set->s[SID_DEBUG].active;
  Status st = subStart(c, set, m->streamsProduced(), now, &started, MeconIface::streamAllow, m, MeconIface::debugAllow);
  m->scheduleStream(started, now);
  if (st == ST_OK && set && !had_debug && set->s[SID_DEBUG].active) m->debugReplay();   // the history first (DEBUG.md)
  return st;
}

Status opSubStop(OpContext& c) { return subStop(c, self(c)->currentSubs(), self(c)->streamsProduced()); }


// Settings run as the caller's own CLI lines (design section 5): one store, and the CLI engine authorizes and audits
// each line exactly as it would a CMD_RUN_CLI_COMMAND frame from the same transport.
Status withConfig(OpContext& c, Status (*op)(OpContext&)) {
  ConfigHost host = self(c)->configHost();
  OpContext cc = c;
  cc.user = &host;
  Status st = op(cc);
  c.error = cc.error;
  return st;
}
Status opSchema(OpContext& c) { return withConfig(c, opConfigSchema); }
Status opGet(OpContext& c) { return withConfig(c, opConfigGet); }
Status opApply(OpContext& c) { return withConfig(c, opConfigApply); }
Status opRfRequest(OpContext& c) { return self(c)->rfRequest(c); }
Status opRfBulk(OpContext& c) { return self(c)->rfBulk(c); }
Status opRfStatus(OpContext& c) { return self(c)->rfStatus(c); }
Status opReportNow(OpContext& c) { return self(c)->standing().opNow(c, millis()); }
Status opStandingPut(OpContext& c) { return self(c)->standing().opPut(c, millis()); }
Status opStandingList(OpContext& c) { return self(c)->standing().opList(c); }
Status opStandingRemove(OpContext& c) { return self(c)->standing().opRemove(c); }
Status opReportList(OpContext& c) { return self(c)->standing().opReportList(c); }
Status opReportAck(OpContext& c) { return self(c)->standing().opReportAck(c); }
Status opPostureW(OpContext& c) {
  MeconIface* m = self(c);
  const uint8_t before = m->postureNow();
  const Status st = withConfig(c, opPostureSet);
  if (st == ST_OK && m->postureNow() != before) m->rebootSoon();   // what starts in each posture is decided at boot
  return st;
}

Status withChannels(OpContext& c, Status (*op)(OpContext&)) {
  ChannelHost host = self(c)->channelHost();
  OpContext cc = c;
  cc.user = &host;
  Status st = op(cc);
  c.error = cc.error;
  return st;
}
// A list of contacts or channels is private data, as the inventory stream that carries the same entries (TELEMETRY.md):
// the op runs at read, as sub.start does, so an enrolled device's plain-read rule still applies, and the private class
// is then decided here, for the caller and for the link the answer goes out on.
__attribute__((noinline)) bool mayReadPrivate(OpContext& c) {
  if (MeconIface::streamAllow(self(c), Cli::C_PRIVATE)) return true;
  c.error = "private";
  return false;
}

Status withContacts(OpContext& c, Status (*op)(OpContext&)) {
  ContactHost host = self(c)->contactHost();
  OpContext cc = c;
  cc.user = &host;
  Status st = op(cc);
  c.error = cc.error;
  return st;
}
Status opContList(OpContext& c) { return mayReadPrivate(c) ? withContacts(c, opContactList) : ST_REFUSED; }
Status opContGet(OpContext& c) { return mayReadPrivate(c) ? withContacts(c, opContactGet) : ST_REFUSED; }
// A confirmed write to the contact or channel table is followed by a fresh inventory snapshot now, not at the next
// period (#826). Only ST_OK counts: a refused or failed write leaves the table, and so the stored list, as it was.
// Writes close together schedule the same stream slot: one snapshot, and one more if the build in progress is still running.
Status inventoryAfterWrite(OpContext& c, Status st) {
  if (st == ST_OK) self(c)->scheduleStream(SID_INVENTORY, millis());
  return st;
}
Status opContPut(OpContext& c) { return inventoryAfterWrite(c, withContacts(c, opContactPut)); }
Status opContRemove(OpContext& c) { return inventoryAfterWrite(c, withContacts(c, opContactRemove)); }
Status opContProtect(OpContext& c) { return withContacts(c, opContactProtect); }

__attribute__((noinline)) Status withMessages(OpContext& c, Status (*op)(OpContext&), bool create) {
  MessageHost host = self(c)->messageHost(create);
  OpContext cc = c;
  cc.user = &host;
  Status st = op(cc);
  c.error = cc.error;
  return st;
}
Status opMsgSend(OpContext& c) { return withMessages(c, opMessageSend, true); }
Status opMsgGet(OpContext& c) { return mayReadPrivate(c) ? withMessages(c, opMessageGet, false) : ST_REFUSED; }
Status opMsgList(OpContext& c) { return mayReadPrivate(c) ? withMessages(c, opMessageList, false) : ST_REFUSED; }
Status opMsgAck(OpContext& c) { return mayReadPrivate(c) ? withMessages(c, opMessageAck, false) : ST_REFUSED; }

__attribute__((noinline)) Status withInbox(OpContext& c, Status (*op)(OpContext&)) {
  if (!mayReadPrivate(c)) return ST_REFUSED;
  InboxHost host = self(c)->inboxHost();
  OpContext cc = c;
  cc.user = &host;
  Status st = op(cc);
  c.error = cc.error;
  return st;
}
Status opInbList(OpContext& c) { return withInbox(c, opInboxList); }
Status opInbAck(OpContext& c) { return withInbox(c, opInboxAck); }
Status opMsgDeliver(OpContext& c) {
  InboxHost host = self(c)->inboxHost();
  OpContext cc = c;
  cc.user = &host;
  Status st = opMessageDeliver(cc);
  c.error = cc.error;
  return st;
}

Status opChanList(OpContext& c) { return mayReadPrivate(c) ? withChannels(c, opChannelList) : ST_REFUSED; }
Status opChanGet(OpContext& c) { return mayReadPrivate(c) ? withChannels(c, opChannelGet) : ST_REFUSED; }
// A write to the management channel's own slot goes through the binding: confirm-or-revert for a remote caller.
Status opChanPut(OpContext& c) {
  MgmtHost h = self(c)->mgmtHost();
  return inventoryAfterWrite(c, mgmtGuardChannel(c, h, opChannelPut, "channel.put"));
}
Status opChanRemove(OpContext& c) {
  MgmtHost h = self(c)->mgmtHost();
  return inventoryAfterWrite(c, mgmtGuardChannel(c, h, opChannelRemove, "channel.remove"));
}

Status withMgmt(OpContext& c, Status (*op)(OpContext&)) {
  MgmtHost host = self(c)->mgmtHost();
  OpContext cc = c;
  cc.user = &host;
  Status st = op(cc);
  c.error = cc.error;
  return st;
}
Status opMgmtGetW(OpContext& c) { return withMgmt(c, opMgmtGet); }
Status opMgmtBindW(OpContext& c) { return withMgmt(c, opMgmtBind); }
// rotate may rename the slot, so it changes what the inventory lists; unbind does only when it removes the slot's channel.
// bind records the binding and leaves the channel table as it was. A change that is later reverted schedules again (jobRevert).
Status opMgmtRotateW(OpContext& c) { return inventoryAfterWrite(c, withMgmt(c, opMgmtRotate)); }
Status opMgmtUnbindW(OpContext& c) {
  bool remove = false;
  const int rt = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "remove") : -1;
  if (rt >= 0) jsonGetBool(*c.doc, rt, &remove);
  const Status st = withMgmt(c, opMgmtUnbind);
  return remove ? inventoryAfterWrite(c, st) : st;
}
Status withScope(OpContext& c, Status (*op)(OpContext&, ScopeHost&)) {
  ScopeHost h = self(c)->scopeHost();
  return op(c, h);
}
Status opScopeGetW(OpContext& c) { return withScope(c, opScopeGet); }
Status opScopeSetW(OpContext& c) { return withScope(c, opScopeSet); }
Status opScopeClearW(OpContext& c) { return withScope(c, opScopeClear); }

}  // namespace

// ---- contacts: the native table

static MessageSend msgDirect(void* user, const uint8_t key[32], uint32_t ts, uint8_t attempt, const char* text,
                             const SendScope& scope, MessageSent& out) {
  return static_cast<MeconIface*>(user)->mesh()->messageSendDirect(key, ts, attempt, text, scope, out);
}
static MessageSend msgChannel(void* user, int slot, uint32_t ts, const char* text, size_t len, const SendScope& scope,
                              MessageSent& out) {
  return static_cast<MeconIface*>(user)->mesh()->messageSendChannel(slot, ts, text, len, scope, out);
}
static uint32_t msgClock(void* user) { return static_cast<MeconIface*>(user)->mesh()->getRTCClock()->getCurrentTimeUnique(); }

static DeliverResult msgDeliver(void* user, const uint8_t* from, int channel, uint32_t ts, const char* text, size_t len) {
  return static_cast<MeconIface*>(user)->mesh()->messageDeliver(from, channel, ts, text, len);
}

static bool resetScope(void* user, ResetScope s, uint8_t caller) {
  return static_cast<MeconIface*>(user)->mesh()->resetScope(s, caller);
}
static void resetReboot(void* user) { static_cast<MeconIface*>(user)->rebootSoon(); }

ResetHost MeconIface::resetHost() {
  uint16_t scopes = (1u << RS_RADIO) | (1u << RS_CONTACTS) | (1u << RS_FACTORY);
#ifdef MAX_GROUP_CHANNELS
  scopes |= 1u << RS_CHANNELS;
#endif
#if defined(BLE_PIN_CODE)
  scopes |= 1u << RS_BONDS;
#endif
#if defined(ENABLE_WIFI_INTERFACE) || defined(ENABLE_MQTT)
  scopes |= 1u << RS_NETWORK;
#endif
  return ResetHost{scopes, resetScope, resetReboot, Cli::auditCaller(Cli::principalOf(_ctx)), this};
}

InboxHost MeconIface::inboxHost() {
#ifdef MAX_GROUP_CHANNELS
  const bool channels = true;
#else
  const bool channels = false;
#endif
  return InboxHost{&_inbox, _epoch, (uint32_t)millis(), msgDeliver, channels, this};
}

MessageHost MeconIface::messageHost(bool create) {
  if (create && !_messages) _messages = new (std::nothrow) MessageTable();
#ifdef MAX_GROUP_CHANNELS
  const bool channels = true;
#else
  const bool channels = false;
#endif
  return MessageHost{_messages, MAX_TEXT_LEN, channels, msgDirect, msgChannel, msgClock, confirmJobId, scopeOf, _epoch, millis(), this};
}

// A message event goes where a job event goes: its data names no recipient and no text. One a pass, on the loop's own
// stack, since a signed event is not small; a change while this waits is told once, in its latest state.
void MeconIface::tellMessages() {
  if (!_messages) return;
  const uint32_t now = millis();
  _messages->tick(now);
  if (_msg_pend) {   // one outcome at a time, so a later state never overtakes an earlier one
    msgPendingTick(now);
    if (_msg_pend) return;
  }
  const MessageEntry* e = _messages->nextToTell();
  if (!e) return;
  char data[96];
  if (!writeMessageEventData(data, sizeof(data), *e)) return;
  char* ev = static_cast<char*>(malloc(RESULT_MAX));
  if (!ev) return;   // the state is still in message.get and message.list
  const uint32_t ts = _mesh->getRTCClock()->knownTime();
  int n = writeEvent(ev, RESULT_MAX, "message", ++_msg_ev_seq, _epoch, ts != 0, ts, data);
  if (n > 0) n = _prov.sign("message", ev, (size_t)n, RESULT_MAX);
  if (n <= 0) { free(ev); return; }
  if (_mqtt_may_read && _ev_publish && _ev_up && _ev_up()) _ev_publish("message", ev, (size_t)n);
  applyHolds(false);
  const bool fits = jobFitsAll((size_t)n);   // the readers tellReaders writes to: a reading, connected link
  applyHolds(true);
  if (fits) {
    jobSend(ev, (size_t)n);
    free(ev);
    return;
  }
  // #621: a full queue would drop it, and MessageTable tells each state once. Held until it fits, as a job event.
  char* held = static_cast<char*>(realloc(ev, (size_t)n));
  _msg_pend = held ? held : ev;
  _msg_pend_len = (size_t)n;
  _msg_pend_until = now + JOB_PEND_MS;
  applyHolds(true);
}

void MeconIface::msgPendingTick(uint32_t now) {
  if (!_msg_pend) return;
  applyHolds(false);
  if (jobFitsAll(_msg_pend_len)) {
    jobSend(_msg_pend, _msg_pend_len);
  } else if ((int32_t)(now - _msg_pend_until) >= 0) {
    _held_lost++;   // given up: its state is still in message.get and message.list
  } else {
    applyHolds(true);
    return;
  }
  free(_msg_pend);
  _msg_pend = nullptr;
  applyHolds(true);
}

// An inbox event says only that something arrived, so it goes where a job event goes, and many receptions in one pass are
// told once. A device with no Deployment gets its slots on the first inbox.list, and is told nothing until then.
void MeconIface::tellInbox() {
  if (!_inbox.ready() && !_inbox_tried && _auth.enrolled()) {
    _inbox_tried = true;
    _inbox.alloc();
  }
  if (!_inbox.ready() || _inbox_told == _inbox.received()) return;
  _inbox_told = _inbox.received();
  char data[64];
  if (writeInboxEventData(data, sizeof(data), _inbox)) tellReaders("inbox", ++_inbox_ev_seq, data);
}

// One event to every link that may read and to the broker, on the loop's own stack, since a signed event is not small.
void MeconIface::tellReaders(const char* ev_name, uint32_t seq, const char* data) {
  char* ev = static_cast<char*>(malloc(RESULT_MAX));
  if (!ev) return;
  const uint32_t ts = _mesh->getRTCClock()->knownTime();
  int n = writeEvent(ev, RESULT_MAX, ev_name, seq, _epoch, ts != 0, ts, data);
  if (n > 0) n = _prov.sign(ev_name, ev, (size_t)n, RESULT_MAX);
  if (n > 0) {
    for (Link& l : _links) {
      if (!l.src || !l.may_read || !l.src->isConnected() || !ensureQueue(l)) continue;
      l.q->push(OutQueue::EVENT, reinterpret_cast<const uint8_t*>(ev), (size_t)n);
    }
    if (_mqtt_may_read && _ev_publish && _ev_up && _ev_up()) _ev_publish(ev_name, ev, (size_t)n);
  }
  free(ev);
}

ContactHost MeconIface::contactHost() {
  return ContactHost{_mesh->getContactCapacity(), _mesh->getNumContacts(), contGet, contNext, contPut, contRemove,
                     contProtect, this};
}

static void toRec(const ContactInfo& c, ContactRec& out) {
  memcpy(out.key, c.id.pub_key, 32);
  memcpy(out.name, c.name, CONTACT_NAME_MAX);
  out.name[CONTACT_NAME_MAX] = 0;
  out.type = c.type;
  out.fav = c.isFav();
  out.last_advert = c.last_advert_timestamp;
  out.hops = c.out_path_len == OUT_PATH_UNKNOWN ? -1 : (int16_t)(c.out_path_len & 63);
  out.has_pos = c.gps_lat != 0 || c.gps_lon != 0;
  out.lat_e6 = c.gps_lat;
  out.lon_e6 = c.gps_lon;
}

bool MeconIface::contGet(void* user, const uint8_t* key, ContactRec& out) {
  const ContactInfo* c = static_cast<MeconIface*>(user)->_mesh->contactStore().find(key, PUB_KEY_SIZE);   // stored contacts only
  if (!c) return false;
  toRec(*c, out);
  return true;
}

bool MeconIface::contNext(void* user, int& cursor, ContactRec& out) {
  ContactInfo c;
  if (!static_cast<MeconIface*>(user)->_mesh->contactStore().next(cursor, c)) return false;
  toRec(c, out);
  wipe(&c, sizeof(c));   // the copy may hold a cached shared secret
  return true;
}

// As CMD_ADD_UPDATE_CONTACT: an update rewrites the named fields in place, a new contact goes through addContact (so a
// full table evicts or refuses exactly as for the app), and the lazy save is scheduled. Flags and path are the contact's
// own: a put never grants telemetry or the remote CLI.
ContactWrite MeconIface::contPut(void* user, const ContactRec& in) {
  MyMesh* mesh = static_cast<MeconIface*>(user)->_mesh;
  ContactInfo* have = mesh->contactStore().find(in.key, PUB_KEY_SIZE);
  const uint32_t now = mesh->getRTCClock()->getCurrentTime();
  if (have) {
    memset(have->name, 0, sizeof(have->name));
    memcpy(have->name, in.name, strlen(in.name));
    have->type = in.type;
    have->gps_lat = in.has_pos ? in.lat_e6 : 0;
    have->gps_lon = in.has_pos ? in.lon_e6 : 0;
    have->lastmod = now;
    mesh->markContactsDirty();
    return CW_OK;
  }
  ContactInfo fresh;
  memset(&fresh, 0, sizeof(fresh));
  memcpy(fresh.id.pub_key, in.key, PUB_KEY_SIZE);
  memcpy(fresh.name, in.name, strlen(in.name));
  fresh.type = in.type;
  fresh.out_path_len = OUT_PATH_UNKNOWN;
  fresh.gps_lat = in.has_pos ? in.lat_e6 : 0;
  fresh.gps_lon = in.has_pos ? in.lon_e6 : 0;
  fresh.lastmod = now;
  const bool added = mesh->addContact(fresh);
  wipe(&fresh, sizeof(fresh));
  if (!added) return CW_FULL;
  mesh->markContactsDirty();
  return CW_OK;
}

int MeconIface::contRemove(void* user, const uint8_t* key) {
  MyMesh* mesh = static_cast<MeconIface*>(user)->_mesh;
  ContactInfo* have = mesh->contactStore().find(key, PUB_KEY_SIZE);
  if (!have || !mesh->removeContact(*have)) return 0;
  mesh->deleteContactBlob(key);
  mesh->markContactsDirty();
  return 1;
}

int MeconIface::contProtect(void* user, const uint8_t* key, bool on) {
  MyMesh* mesh = static_cast<MeconIface*>(user)->_mesh;
  ContactInfo* have = mesh->contactStore().find(key, PUB_KEY_SIZE);
  if (!have) return -1;
  if (have->isFav() == on) return 0;
  have->flags = on ? (uint8_t)(have->flags | 0x01) : (uint8_t)(have->flags & ~0x01);
  mesh->markContactsDirty();
  return 1;
}

// ---- channels: the native table

ChannelHost MeconIface::channelHost() {
#ifdef MAX_GROUP_CHANNELS
  return ChannelHost{MAX_GROUP_CHANNELS, chanGet, chanSet, chanFind, this};
#else
  return ChannelHost{0, chanGet, chanSet, chanFind, this};
#endif
}

bool MeconIface::chanGet(void* user, int slot, ChannelInfo& out) {
  ChannelDetails ch;
  if (!static_cast<MeconIface*>(user)->_mesh->getChannel(slot, ch)) return false;
  memcpy(out.name, ch.name, CHANNEL_NAME_MAX);
  out.name[CHANNEL_NAME_MAX] = 0;
  out.hash = ch.channel.hash[0];
  static const uint8_t ZERO[16] = {0};
  out.key_bytes = memcmp(&ch.channel.secret[16], ZERO, 16) == 0 ? 16 : 32;   // as setChannel() hashes it
  out.keyed = memcmp(ch.channel.secret, ZERO, 16) != 0 || out.key_bytes == 32;
  out.favourite = ch.favourite != 0;
  wipe(&ch, sizeof(ch));
  return true;
}

// Writes the slot and saves the table, as the native CMD_SET_CHANNEL frame does. When the save fails, the slot's
// previous contents go back into RAM, so RAM and flash agree and a removed key cannot return after a reboot. An
// empty name with an all-zero key is how the app clears a slot.
bool MeconIface::chanSet(void* user, int slot, const char* name, const uint8_t* secret, int favourite) {
  MyMesh* mesh = static_cast<MeconIface*>(user)->_mesh;
  ChannelDetails ch, before;
  if (!mesh->getChannel(slot, before)) return false;
  memset(&ch, 0, sizeof(ch));
  StrHelper::strncpy(ch.name, name, sizeof(ch.name));
  memcpy(ch.channel.secret, secret, CHANNEL_SECRET_BYTES);
  ch.favourite = favourite < 0 ? before.favourite : (favourite ? 1 : 0);   // FAV_KEEP leaves the mark; else as asked
  bool ok = mesh->setChannel(slot, ch);
  if (ok && !mesh->saveChannels()) {
    mesh->setChannel(slot, before);
    ok = false;
  }
  wipe(&ch, sizeof(ch));
  wipe(&before, sizeof(before));
  return ok;
}

int MeconIface::chanFind(void* user, const uint8_t* secret) {
  mesh::GroupChannel g;
  memset(&g, 0, sizeof(g));
  memcpy(g.secret, secret, CHANNEL_SECRET_BYTES);
  const int slot = static_cast<MeconIface*>(user)->_mesh->findChannelIdx(g);
  wipe(&g, sizeof(g));
  return slot;
}

// ---- settings: the caller's CLI

bool MeconIface::cliRun(void* user, const char* line, char* reply, size_t cap) {
  MeconIface* self = static_cast<MeconIface*>(user);
  MyMesh* mesh = self->_mesh;
  mesh->setCliCaller(self->_ctx, self->_caller);
  char buf[sizeof(mesh->reply_buf)];
  buf[0] = 0;
  // The CLI gate takes "remote" from the timestamp (a remote caller always has a non-zero one), as runMqttCli does.
  const bool known = mesh->handleCommand(line, self->_ctx.remote ? 1 : 0, buf);
  mesh->setCliCaller(Cli::Context(), Posture::CALLER_NET);   // no context outlives the line
  snprintf(reply, cap, "%s", buf);
  memset(buf, 0, sizeof(buf));
  return known;
}

// cli.run: the line is decided with the context MyMesh::handleCommand gives it, the caller of this request with the
// device's posture, its record and whether the record holds a local unlock secret.
Iface::Status MeconIface::cliRunOp(Iface::OpContext& c) {
  Cli::Context ctx = _ctx;
  ctx.posture = postureNow(); ctx.enrolled = _auth.enrolled(); ctx.has_unlock_secret = _auth.hasUnlockSecret();
  Iface::CliRunHost h = {cliRun, this, Cli::ROLE_COMPANION, ctx, Iface::KEYS, Iface::NKEYS, _auth.signingIssuer(),
                         _mesh->getRTCClock()->getCurrentTime()};
  return Iface::opCliRun(c, h);
}


bool MeconIface::cliAllow(void* user, const char* line) {
  const Cli::Resolved r = Cli::resolve(line, Cli::ROLE_COMPANION);
  return Cli::decide(static_cast<MeconIface*>(user)->_ctx, r.cls, r.flags).allow;
}

// ---- transport glue

bool MeconIface::authorize(void* user, const OpEntry& op, const Request&) {
  MeconIface* self = static_cast<MeconIface*>(user);
  self->_deny = nullptr;
  // Open to any caller that can reach the interface: the read of the stored set (it reveals nothing secret), and the
  // DAK-signed authority update (it carries its own proof; AUTHORITY.md sections 6.2 and 6.3). identity.rotation is not:
  // the rotation statement names device_id, which an untrusted link must not learn (section 3.5).
  if (strcmp(op.name, "deployment.get") == 0 || strcmp(op.name, "deployment.authority_update") == 0) return true;
  // Once a device holds a record, a transport is not authority: an unsigned request may read, and nothing more. A first
  // or repeated provisioning is decided by its handler (it knows the transport and the stored record).
  // Likewise the reset, whose handler knows the record's state, the transport and the posture (section 11).
  switch (self->_auth.preAuthorize(op, &self->_deny)) {
    case Iface::DeployAuth::PRE_ALLOW: return true;
    case Iface::DeployAuth::PRE_DENY: return false;
    case Iface::DeployAuth::PRE_TABLE: break;
  }
  const uint8_t cls = op.priv == PRIV_READ    ? Cli::C_READ
                      : op.priv == PRIV_WRITE  ? Cli::C_WRITE
                      : op.priv == PRIV_UPDATE ? Cli::C_UPDATE
                      : op.priv == PRIV_REBOOT ? Cli::C_REBOOT
                      : op.priv == PRIV_DESTRUCTIVE ? Cli::C_DESTRUCTIVE
                                               : Cli::C_POSTURE;
  // A refusal says why, in the CLI's words (broker-not-verified, untrusted-transport, enrolled-unsigned, ...): a bare
  // "refused" cannot be told from any other.
  Cli::Context ctx = self->_ctx;
  // Beyond reads and a reboot, preAuthorize and the handlers have decided. A reboot is left to the table, which keeps it for
  // an unsigned local caller on an enrolled device and refuses it to an unsigned remote one.
  ctx.enrolled = (cls == Cli::C_READ || cls == Cli::C_REBOOT || cls == Cli::C_DESTRUCTIVE) && self->_auth.enrolled();
  const Cli::Verdict v = Cli::decide(ctx, cls, strcmp(op.name, "hello") == 0 ? Cli::F_IDENTIFY : 0);
  if (!v.allow) self->_deny = Cli::reasonName(v.reason);
  return v.allow;
}

const char* MeconIface::denyReason(void* user) { return static_cast<MeconIface*>(user)->_deny; }

int MeconIface::runDispatch(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg, size_t len, char* out,
                            size_t cap, ResultCache* cache) {
  _ctx = ctx;
  _auth.setLink(link ? &link->unlock : &_mqtt_unlock);
  _auth.stampContext(_ctx, link ? &link->unlock : nullptr);   // the cable link's unlock reaches the table as a flag
  _auth.setContext(_ctx);
  _caller = caller;
  _cur_link = link;
  (link ? link->may_read : _mqtt_may_read) = Cli::decide(ctx, Cli::C_READ).allow;
  Dispatcher d(OPS, sizeof(OPS) / sizeof(OPS[0]), authorize, this, this);
  d.setDenyReason(denyReason);
  d.setAnswering(&_auth.answering());
  d.setCaller((uint8_t)(Cli::principalOf(ctx) << 4 | (link ? (link - _links) + 1 : 0)));   // the broker: no link
  if (_on_lora) d.setOpFilter(_lora_channel ? loraChannelOpAllowed : loraOpAllowed);
  if (mgmtMayChangeBinding(msg, len)) _lora_bound_dirty = true;
  return d.handle(msg, len, out, cap, cache);
}

// Every result of the interface is signed while a record exists (AUTHORITY.md section 3.4), whichever path produced it.
namespace {
struct DispatchJob {
  MeconIface* m;
  const Cli::Context* ctx;
  uint8_t caller;
  void* link;
  const char* msg;
  size_t len;
  char* out;
  size_t cap;
  int n;
};
}  // namespace

// The request's whole work runs on the nRF52 worker's stack (helpers/NrfWorker.h, #158); elsewhere it runs inline.
__attribute__((noinline)) void MeconIface::dispatchJob(void* p) {
  DispatchJob* j = static_cast<DispatchJob*>(p);
  j->n = j->m->dispatchNow(*j->ctx, j->caller, static_cast<Link*>(j->link), j->msg, j->len, j->out, j->cap);
}

int MeconIface::dispatch(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg, size_t len, char* out,
                         size_t cap) {
  DispatchJob j = {this, &ctx, caller, link, msg, len, out, cap, -1};
  if (NrfWorker::run(dispatchJob, &j, 15000)) {
#ifdef ENABLE_CONNMODE
    // The reply is written and goes out on this pass: a restart the request asked for (connectivity.mode) counts its
    // 1.5 s from here, not from the line inside the request. A nine-key config.apply took 5.6 s on a Heltec V3.
    _mesh->restartConnectivityClock();
#endif
    _updates.replyWritten(millis());   // the reply goes out on this pass: a DFU reset the request asked for waits for it
    return j.n;
  }
  // The worker could not be created (no memory): nothing runs on the small loop stack, not even a signature.
  static const char W[] = "{\"v\":1,\"id\":\"\",\"status\":\"busy\",\"error\":\"worker\",\"unsigned\":\"worker\"}";
  if (cap <= sizeof(W)) return -1;
  memcpy(out, W, sizeof(W));
  return (int)sizeof(W) - 1;
}

__attribute__((noinline)) int MeconIface::dispatchNow(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg,
                                                      size_t len, char* out, size_t cap) {
  HeapScope hs("request");   // the envelope, the signature check and the signed result, around the operation's own scope
  _auth.answering().clear();
  const bool was_enrolled = _auth.enrolled();
  int n = dispatchInner(ctx, caller, link, msg, len, out, cap);
  if (n > 0) n = _prov.signResult(out, (size_t)n, cap, _old_id, &_auth.answering(), was_enrolled);
  _auth.answering().clear();
  if (_old_id) { Iface::wipe(_old_id, sizeof(*_old_id)); delete _old_id; _old_id = nullptr; }   // the retired key lives for one result
  return n;
}

int MeconIface::dispatchInner(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg, size_t len, char* out,
                              size_t cap) {
  _link_ctx = ctx;   // the transport's own context, before any signature replaces it
  _ctx = ctx;
  _auth.setContext(ctx);
  _caller = caller;
  _cur_link = link;
  if (!_env_checked) refreshEnvironment(millis());
  if (!_cache) _cache = new (std::nothrow) ResultCache();   // 3.1 KB, only once the interface is used
  if (!_cache) return writeResult(out, cap, "", ST_BUSY, nullptr, "no-memory");
  char* nonce = nonceOf(link);
  if (!nonce[0]) Iface::DeployAuth::issueNonce(nonce);   // issued when the link's first request arrives
  if (Iface::DeployAuth::isWrapper(msg, len)) return dispatchSigned(ctx, caller, link, msg, len, out, cap);
  return runDispatch(ctx, caller, link, msg, len, out, cap, _cache);
}

size_t MeconIface::onMqtt(const Cli::Context& ctx, const uint8_t* msg, size_t len, char* out, size_t cap) {
  const int n = dispatch(ctx, Posture::CALLER_MQTT, nullptr, reinterpret_cast<const char*>(msg), len, out, cap);
  return n > 0 ? (size_t)n : 0;
}

void MeconIface::begin(MyMesh* mesh, const uint8_t device_id[16], uint32_t epoch, bool epoch_saved) {
  _mesh = mesh;
  Debug::clockUser() = mesh;
  Debug::clockFn() = [](void* u) -> uint32_t { return static_cast<MyMesh*>(u)->getRTCClock()->knownTime(); };
  {   // the first entry of the boot: how it started
    const uint32_t why = board.getResetReason();
    const char* name = board.getResetReasonString(why);
    Debug::Rec(Debug::E_BOOT_RESET).code((int32_t)why).str("name", name && strcmp(name, "Not available") ? name : nullptr);
  }
  hexOf(_id_hex, device_id, 16);
  // the management channel's waits follow the radio in use (#81): a channel reply here, and the window for rf.request's replies on a slot
  _lora.setAirtime([](void*, size_t bytes) { return radio_driver.getEstAirtimeFor((int)bytes); }, nullptr);
  _rf.setAirtime([](void*, size_t bytes) { return radio_driver.getEstAirtimeFor((int)bytes); }, nullptr);
  _epoch = epoch;
  deployLoad();
  _prov.begin(&_mesh->self_id, &_auth, epoch, epoch_saved);
  _updates.begin(_mesh->hardwareName(), "companion", _mesh->hardwareNames());
  observeSink().fn = onObserve;
  observeSink().want = observeWanted;
  observeSink().user = this;
  loraSink().fn = onLoraFrame;
  loraSink().user = this;
#ifdef ENABLE_CONNMODE
  // In Wi-Fi mode the long-lived tables are made now, before Wi-Fi and TLS take their buffers. Made on first use in the
  // middle of a session, each split what was left of the largest free block, and a TLS reconnect needs about 16 KB of
  // it in one piece (#513). In BLE mode they are still made on first use: there is no TLS session to keep room for.
  if (_mesh->getConnectivityMode() == ConnMode::WIFI) {
    if (!_cache) _cache = new (std::nothrow) ResultCache();
    _jobs.table();
    _inbox.alloc();
    if (!_messages) _messages = new (std::nothrow) MessageTable();
  }
#endif
}

// Whether the caller of the request being handled may use a stream of this class: the CLI privilege table with its
// real context, as for the CLI line the data would come from.
// A stream beyond read (logs, the private streams) also needs the link that will carry it to be allowed it by itself: a
// signature authorises the request, not the wire, so a signed sub.start on the open TCP port or a default-PIN BLE link
// does not send positions or contacts over that link.
// The debug ring: the request's context and the link's own, as for the streams beyond read (DebugOps.h).
const char* MeconIface::debugAllow(void* user, uint8_t cls) {
  MeconIface* m = static_cast<MeconIface*>(user);
  uint8_t caller = 0;
  const char* why = debugRefusal(m->_ctx, m->_link_ctx, m->_auth.enrolled(), cls, &caller);
  if (why) auditDebugRefusal(m->_mesh ? m->_mesh->getRTCClock()->knownTime() : 0, caller);
  return why;
}

bool MeconIface::streamAllow(void* user, uint8_t cls) {
  MeconIface* m = static_cast<MeconIface*>(user);
  if (!Cli::decide(m->_ctx, cls).allow) return false;
  if (cls == Cli::C_READ || Cli::decide(m->_link_ctx, cls).allow) return true;
  // The logs (class posture) to a subscriber a Deployment member signed for, over a link that may carry private data:
  // the owner's decision of 2026-11-01. A plain broker login never gets this far, it fails the first check.
  return cls == Cli::C_POSTURE && m->_ctx.auth == Cli::A_SIGNED && Cli::decide(m->_link_ctx, Cli::C_PRIVATE).allow;
}

// One received packet: an observations event to every transport subscribed, within the stream's rate.
bool MeconIface::observeWanted(void* user) {
  MeconIface* m = static_cast<MeconIface*>(user);
  bool any = m->_mqtt_subs.s[SID_OBSERVATIONS].active;
  for (Link& l : m->_links) any = any || l.subs.s[SID_OBSERVATIONS].active;
  return any;
}

void MeconIface::onObserve(void* user, float snr, float rssi, const uint8_t* raw, int len, const ObserveInfo& info) {
  MeconIface* m = static_cast<MeconIface*>(user);
  bool any = m->_mqtt_subs.s[SID_OBSERVATIONS].active;
  for (Link& l : m->_links) any = any || l.subs.s[SID_OBSERVATIONS].active;
  if (!any) return;
  const uint32_t now = millis();
  if (!m->_obs.take(now)) return;
  char* ev = static_cast<char*>(malloc(RESULT_MAX));
  if (!ev) { m->_obs.dropped++; return; }
  const uint32_t ts = m->_mesh->getRTCClock()->knownTime();
  int n = writeObservation(ev, RESULT_MAX, m->_clock, m->_epoch, ts != 0, ts, snr, rssi, raw, len, info,
                                 m->_obs.dropped);
  if (n > 0) n = m->_prov.sign("observations", ev, (size_t)n, RESULT_MAX);   // -1: not signable, so not sent
  if (n <= 0) m->_obs.dropped++;   // and counted, so the next event tells the manager how many went missing
  if (n > 0) {
    m->_obs.dropped = 0;
    for (Link& l : m->_links) {
      if (!l.subs.s[SID_OBSERVATIONS].active || !m->ensureQueue(l)) continue;
      l.q->push(OutQueue::EVENT, reinterpret_cast<const uint8_t*>(ev), (size_t)n);
    }
    if (m->_mqtt_subs.s[SID_OBSERVATIONS].active && m->_ev_publish) m->_ev_publish("observations", ev, (size_t)n);
  }
  free(ev);
}

MeconIface::Link* MeconIface::linkFor(const BaseSerialInterface* src, bool create) {
  for (Link& l : _links) if (l.src == src && src) return &l;
  if (!create) return nullptr;
  for (Link& l : _links) if (!l.src) { l.src = src; return &l; }
  return nullptr;
}

bool MeconIface::ensureQueue(Link& l) {
  if (l.q) return true;
  uint8_t* store = static_cast<uint8_t*>(malloc(QUEUE_BYTES));
  if (!store) return false;
  l.q = new (std::nothrow) OutQueue(store, QUEUE_BYTES);
  if (!l.q) free(store);
  return l.q != nullptr;
}

bool MeconIface::queueResult(Link& l, const char* msg, size_t len) {
  if (!ensureQueue(l)) return false;
  if (l.q->push(OutQueue::RESULT, reinterpret_cast<const uint8_t*>(msg), len) == OutQueue::PUSH_OK) return true;
  char busy[320];   // signed, still well inside what events must leave free (RESULT_RESERVE)
  // Under this result's own id: with an empty one, a client takes it as the answer to whatever it is waiting for now.
  char id[ID_MAX + 1];
  resultIdOf(msg, len, id);
  int n = writeResult(busy, sizeof(busy), id, ST_BUSY, nullptr, "queue-full");
  if (n > 0) n = _prov.signResult(busy, (size_t)n, sizeof(busy));
  return n > 0 && l.q->push(OutQueue::RESULT, reinterpret_cast<const uint8_t*>(busy), (size_t)n) == OutQueue::PUSH_OK;
}

// A short result the interface itself raises (no request ran): signed like any other.
void MeconIface::sendSmall(Link& l, Status st, const char* error) {
  char msg[320];
  int n = writeResult(msg, sizeof(msg), "", st, nullptr, error);
  if (n > 0) n = _prov.signResult(msg, (size_t)n, sizeof(msg));
  if (n > 0) queueResult(l, msg, (size_t)n);
}

// One lost byte throws the frame reader out of step, and each frame it then misreads looks like a new message, dropping the
// one before. Answered once a second: otherwise one lost request reads to the client as many.
void MeconIface::sendIncomplete(Link& l, uint32_t now) {
  if (l.incomplete_sent && (uint32_t)(now - l.incomplete_ms) < INCOMPLETE_QUIET_MS) return;
  l.incomplete_sent = true;
  l.incomplete_ms = now;
  sendSmall(l, ST_INVALID, "incomplete");
}

void MeconIface::onFrame(const BaseSerialInterface* src, const uint8_t* frame, size_t len, uint32_t now) {
  Link* l = linkFor(src, true);
  if (!l) return;
  RxResult r = l->rx.feed(frame, len, now);
  uint8_t xid;
  if (l->rx.takeDiscard(&xid)) sendIncomplete(*l, now);
  if (r == RX_NOMEM) {
    sendSmall(*l, ST_BUSY, "no-memory");
    return;
  }
  if (r != RX_COMPLETE) return;
  char* out = static_cast<char*>(malloc(RESULT_MAX + 1));
  if (out) {
    const Cli::Context ctx = _mesh->serialContext();
    const uint8_t caller = ctx.transport == Cli::T_USB ? Posture::CALLER_CABLE : Posture::CALLER_BLE;
    int n = dispatch(ctx, caller, l, reinterpret_cast<const char*>(l->rx.data()), l->rx.size(), out, RESULT_MAX + 1);
    if (n > 0) queueResult(*l, out, (size_t)n);
  } else {
    sendSmall(*l, ST_BUSY, "no-memory");
  }
  free(out);
  l->rx.release();
}

// Whether the environment stream has anything to report: rechecked once a minute (sensors start after the mesh), and
// before the first request is answered (a request can arrive before the first loop pass).
void MeconIface::refreshEnvironment(uint32_t now) {
  if (_env_checked && now - _env_at < 60000) return;
  _env_ok = countEnvironment(sensors, board) > 0;
  _loc_ok = sensors.getLocationProvider() != nullptr;   // the location stream: a build with a GNSS provider
  _env_checked = true;
  _env_at = now;
}

SubSet* MeconIface::currentSubs() { return _cur_link ? &_cur_link->subs : &_mqtt_subs; }

// The data of one stream's event (TELEMETRY.md section 3); false when it could not be built.
bool MeconIface::writeStream(int s, JsonWriter& w) {
  w.beginObject();
  switch (s) {
    case SID_HEALTH: writeHealth(w, _mesh, true); break;
    case SID_RADIO: {
      RadioCounts counts;
      counts.known = true;
      counts.rx_total = radio_driver.getPacketsRecv();
      counts.tx_total = radio_driver.getPacketsSent();
      counts.rx_errors = radio_driver.getPacketsRecvErrors();
      if (_standing.begun()) { counts.now_known = true; counts.report_now_expired = _standing.nowExpired(); }
      writeRadio(w, *_mesh, radio_driver, counts);
      break;
    }
    case SID_POWER: writePower(w, board); break;
    case SID_RUNTIME:
      writeRuntime(w, board, _gap, heapFloor().enabled() ? (heapFloor().low() ? 1 : 0) : -1);   // absent where the build does not check
      break;
    case SID_ENVIRONMENT:
      if (writeEnvironment(w, sensors, board) == 0) return false;   // nothing to report this time
      break;
    case SID_LOCATION: {
      LocationFix fix;
      if (!readLocation(sensors.getLocationProvider(), fix)) return false;
      writeLocation(w, fix);
      break;
    }
    case SID_INVENTORY: return false;   // paged: streamTick hands it to startInventory, and inventoryTick builds the pages
    case SID_SCREEN: return false;      // in parts: streamTick hands it to the feed, and screenTick sends them
    case SID_CONNECTIVITY:
      if (!_conn_write) return false;
      _conn_write(w);
      break;
    default: return false;
  }
  w.endObject();
  return w.ok();
}

// Lapses expired subscriptions, then builds each stream that is due once and sends the same bytes to every transport
// subscribed. A full queue drops the event on that transport only; the receiver sees the gap in seq.
void MeconIface::streamTick(uint32_t now) {
  if (!_ev_up || !_ev_up()) {
    _mqtt_subs.clear();   // a subscription made over MQTT lapses with the session
    _mqtt_nonce[0] = 0;   // and so does the session's channel nonce
  }
  refreshEnvironment(now);
  if (_conn_sig) {   // a link changed state: the connectivity stream sends an event now
    const uint64_t sig = _conn_sig();
    if (sig != _conn_last) {
      _conn_last = sig;
      _clock.scheduleNow(SID_CONNECTIVITY, now);
    }
  }
  SubSet* sets[LINKS + 1];
  for (int i = 0; i < LINKS; i++) sets[i] = &_links[i].subs;
  sets[LINKS] = &_mqtt_subs;
  const uint32_t due = _clock.due(sets, LINKS + 1, now);
  if (!due && !_boot_pending) return;
  HeapScope hs("stream");   // only on a pass that sends: a look at the heap may walk it (HeapWatch.h)
  const uint32_t ts = _mesh->getRTCClock()->knownTime();
  const bool ts_known = ts != 0;
  for (int s = 0; s < STREAM_COUNT; s++) {
    if (!(due & (1u << s))) continue;
    if (s == SID_INVENTORY) { startInventory(now); continue; }   // paged: inventoryTick sends it
    if (s == SID_SCREEN) { _screen.start(now); continue; }       // in parts: screenTick sends it
    // static: 1.3 KB next to the signer took an nRF52 loop stack to 424 B free (#517), as the boot event below (#234); loop only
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
    int n = writeEvent(ev, sizeof(ev), STREAMS[s].name, ++_clock.seq[s], _epoch, ts_known, ts, data);
    if (n > 0) n = _prov.sign(STREAMS[s].name, ev, (size_t)n, sizeof(ev));   // -1: not signable, so not sent
    if (n <= 0) continue;
    sendEvent(s, ev, (size_t)n);
  }
  if (_boot_pending && (due & (1u << Iface::SID_RUNTIME))) {   // once per epoch, right after the first runtime snapshot
    _boot_pending = false;
    bool any = _mqtt_subs.s[SID_RUNTIME].active;
    for (Link& l : _links) any = any || l.subs.s[SID_RUNTIME].active;
    if (any) {
      _boot_sent = true;
      // static: the loop task's stack has no room for these next to the signer (the stack gate, #234); loop only
      static char data[384];
      JsonWriter w(data, sizeof(data));
      w.beginObject();
      writeBoot(w, board, "companion", _mesh->hardwareName());
      w.endObject();
      static char ev[640];   // the event and its signature
      int n = w.ok() ? writeEvent(ev, sizeof(ev), STREAMS[SID_RUNTIME].name, ++_clock.seq[SID_RUNTIME], _epoch, ts_known, ts, data) : -1;
      if (n > 0) n = _prov.sign(STREAMS[SID_RUNTIME].name, ev, (size_t)n, sizeof(ev));   // signed like every event (#234)
      if (n > 0) sendEvent(SID_RUNTIME, ev, (size_t)n);
    }
  }
}

// One built event to every transport subscribed to its stream. A full queue drops it on that transport only.
void MeconIface::sendEvent(int s, const char* ev, size_t n) {
  for (Link& l : _links) {
    if (!l.subs.s[s].active || !ensureQueue(l)) continue;
    l.q->push(OutQueue::EVENT, reinterpret_cast<const uint8_t*>(ev), n);
  }
  if (_mqtt_subs.s[s].active && _ev_publish) {
    HeapScope hs("mqtt.publish");
    _ev_publish(STREAMS[s].name, ev, n);
  }
}

// The audit entries queued since the last pass, as logs events (their own early return in streamTick: there is no
// periodic clock for them).
void MeconIface::drainLogs() {
  bool any = _mqtt_subs.s[SID_LOGS].active;
  for (Link& l : _links) any = any || l.subs.s[SID_LOGS].active;
  if (!any) {
    _logs.skip(Posture::audit());   // what is recorded while nobody listens is history
    return;
  }
  Posture::AuditEntry a[Posture::AuditRing::CAPACITY];
  uint32_t dropped = 0;
  const int k = _logs.poll(millis(), Posture::audit(), a, &dropped);
  if (!k) return;
  HeapScope hs("stream.logs");
  const uint32_t ts = _mesh->getRTCClock()->knownTime();
  for (int j = 0; j < k; j++) {
    static char ev[480];   // the event and its signature; static for the loop task's stack (#234), loop only
    int n = writeLog(ev, sizeof(ev), _clock, _epoch, ts != 0, ts, a[j], j == 0 ? dropped : 0);
    if (n > 0) n = _prov.sign(STREAMS[SID_LOGS].name, ev, (size_t)n, sizeof(ev));   // signed like every event (#234)
    if (n > 0) sendEvent(SID_LOGS, ev, (size_t)n);
  }
}

// The debug ring's new entries (and a new subscriber's history), as debug events within the stream's rate (DebugOps.h).
void MeconIface::drainDebug() {
  bool any = _mqtt_subs.s[SID_DEBUG].active;
  for (Link& l : _links) any = any || l.subs.s[SID_DEBUG].active;
  if (!any) {
    _debug.skip();
    _debug_room_at = millis();
    return;
  }
  const uint32_t now = millis();
  const uint32_t ts = _mesh->getRTCClock()->knownTime();
  for (int j = 0; j < 4; j++) {   // a few a pass, so a replay does not hold the loop
    // static for the loop task's stack, as the logs' (#234); loop only
    static char data[DEBUG_DATA_MAX];
    static char ev[EVENT_ENVELOPE_FIXED + STREAM_NAME_MAX + DEBUG_DATA_MAX + EVENT_SIGN_ROOM];
    // The ring is the stream's queue (DEBUG.md section 4): while a subscribed link has no room the entry stays there, since
    // a full link queue drops an event without saying so. A link that takes nothing for DEBUG_WAIT_MS holds up no other.
    bool room = true;
    for (Link& l : _links) room = room && (!l.subs.s[SID_DEBUG].active || !ensureQueue(l) || l.q->eventFits(sizeof(ev)));
    if (room) _debug_room_at = now;
    else if ((uint32_t)(now - _debug_room_at) < DEBUG_WAIT_MS) return;
    bool history;
    uint32_t dropped;
    const Debug::Entry* e = _debug.poll(now, &history, &dropped);
    if (!e) return;
    HeapScope hs("stream.debug");
    int n = formatDebugData(data, sizeof(data), *e, history, dropped);
    if (n > 0) n = writeEvent(ev, sizeof(ev), STREAMS[SID_DEBUG].name, ++_clock.seq[SID_DEBUG], _epoch, ts != 0, ts, data);
    if (n > 0) n = _prov.sign(STREAMS[SID_DEBUG].name, ev, (size_t)n, sizeof(ev));
    if (n > 0) sendEvent(SID_DEBUG, ev, (size_t)n);
  }
}

void MeconIface::startInventory(uint32_t now) {
  if (_inv_active) { _inv_again = true; return; }   // finish this one, then send another: never restarted, so no caller can
                                                    // keep a Backend from ever completing a snapshot
  _inv_active = true;
  _inv_snapshot++;
  _inv_part = 0;
  _inv_channel = 0;
  _inv_cursor = 0;
  _inv_next = now;
}

void MeconIface::inventoryTick(uint32_t now) {
  if (!_inv_active || (int32_t)(now - _inv_next) < 0) return;
  bool any = _mqtt_subs.s[SID_INVENTORY].active;
  for (Link& l : _links) {
    if (!l.subs.s[SID_INVENTORY].active) continue;
    any = true;
    if (l.q && !l.q->eventFits(INV_EVENT)) { _inv_next = now + INV_PAGE_MS; return; }   // wait until the page fits
  }
  if (!any) { _inv_active = false; _inv_again = false; return; }
  HeapScope hs("stream.inventory");
  char* data = static_cast<char*>(malloc(INV_DATA));
  char* ev = static_cast<char*>(malloc(INV_EVENT));
  if (!data || !ev) { free(data); free(ev); _inv_next = now + 1000; return; }   // no heap now: try again in a second
  int channels = 0, ch_cap = 0;
#ifdef MAX_GROUP_CHANNELS
  ch_cap = MAX_GROUP_CHANNELS;
  {
    ChannelDetails ch;
    for (int i = 0; i < MAX_GROUP_CHANNELS; i++)
      if (_mesh->getChannel(i, ch) && ch.name[0]) channels++;
    Iface::wipe(&ch, sizeof(ch));   // the copy holds a channel's secret
  }
#endif
  InventoryPage page(data, INV_DATA);
  bool ok = page.begin(_inv_snapshot, ++_inv_part, _mesh->getNumContacts(), _mesh->getContactCapacity(), channels, ch_cap);
  char entry[400];
  bool full = false, done = false;
#ifdef MAX_GROUP_CHANNELS
  for (; ok && _inv_channel < MAX_GROUP_CHANNELS; _inv_channel++) {
    ChannelDetails ch;
    const bool got = _mesh->getChannel(_inv_channel, ch);
    char name[sizeof(ch.name) + 1];
    memcpy(name, ch.name, sizeof(ch.name)); name[sizeof(ch.name)] = 0;
    Iface::wipe(&ch, sizeof(ch));   // the copy holds the channel's secret; only the name is used below
    if (!got || !name[0]) continue;
    JsonWriter w(entry, sizeof(entry));
    writeChannelEntry(w, _inv_channel, name);   // the name only: never the channel's secret
    if (!w.ok()) continue;
    if (!page.add(entry, w.size())) { full = true; break; }   // this channel opens the next page
  }
#endif
  while (ok && !full) {
    const int before = _inv_cursor;
    ContactInfo c;
    if (!_mesh->contactStore().next(_inv_cursor, c)) { done = true; break; }
    char name[sizeof(c.name) + 1];
    memcpy(name, c.name, sizeof(c.name)); name[sizeof(c.name)] = 0;
    ContactEntry e{};
    memcpy(e.key, c.id.pub_key, 32);
    e.name = name;
    e.type = c.type;
    e.fav = c.isFav();
    e.last_advert = c.last_advert_timestamp;
    e.hops = c.out_path_len == OUT_PATH_UNKNOWN ? -1 : (int16_t)(c.out_path_len & 63);
    e.has_pos = c.gps_lat != 0 || c.gps_lon != 0;
    e.lat_e6 = c.gps_lat;
    e.lon_e6 = c.gps_lon;
    Iface::wipe(&c, sizeof(c));   // the copy may hold a cached shared secret
    JsonWriter w(entry, sizeof(entry));
    writeContactEntry(w, e);   // no shared secret, no path bytes
    if (!w.ok()) continue;
    if (!page.add(entry, w.size())) {
      if (page.count() == 0) continue;   // cannot fit even an empty page: skipped rather than stall the snapshot
      _inv_cursor = before;              // this contact opens the next page
      full = true;
    }
  }
  const size_t dn = ok ? page.finish(done) : 0;
  if (dn) {
    const uint32_t ts = _mesh->getRTCClock()->knownTime();
    int n = writeEvent(ev, INV_EVENT, STREAMS[SID_INVENTORY].name, ++_clock.seq[SID_INVENTORY], _epoch, ts != 0,
                       ts, data);
    if (n > 0) n = _prov.sign(STREAMS[SID_INVENTORY].name, ev, (size_t)n, INV_EVENT);
    if (n > 0) sendEvent(SID_INVENTORY, ev, (size_t)n);   // a page that is not sent is not retried: the next snapshot is
  }
  if (done || !ok || !dn) {
    _inv_active = false;
    if (_inv_again) { _inv_again = false; startInventory(now + INV_PAGE_MS); }
  }
  _inv_next = now + INV_PAGE_MS;
  free(data);
  free(ev);
}

void MeconIface::onLoraFrame(void* user, const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len,
                             const uint8_t* frame, size_t n) {
  MeconIface* m = static_cast<MeconIface*>(user);
#ifdef UPD_LORA
  if (loraRoute(frame, n, false) == ROUTE_BULK) { m->onBulkFrame(key, secret, path, path_len, frame, n); return; }
#endif
  m->_lora.feed(key, secret, path, path_len, frame, n, LORA_REQ_PAYLOAD, millis());
}

#ifdef UPD_LORA
// A bulk frame (LORA_UPDATES.md section 6) goes to the update transfer, never into the request reassembly. Where it came from is
// kept once its tag is good, and is where the block answers go; until then it is only the candidate.
void MeconIface::onBulkFrame(const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len, const uint8_t* frame,
                             size_t n) {
  _bulk_cand.set(key, secret, path, path_len);
  _bulk_in = true;
  const bool ok = _updates.loraFrame(frame, n, millis());
  _bulk_in = false;
  if (ok) _bulk_peer = _bulk_cand;
  _bulk_cand.clear();
}

// A block answer, as one packet to the peer the frames came from, if the duty window has room for it: 1 sent, 0 no room,
// -1 no peer known (the simulator's test hook then reads it).
int MeconIface::updLoraAnswer(void* user, const uint8_t* answer, size_t n) {
  MeconIface* m = static_cast<MeconIface*>(user);
  const Iface::BulkPeer& b = m->_bulk_in ? m->_bulk_cand : m->_bulk_peer;
  if (!b.valid) return -1;
  if (m->_mesh->getRemainingTxBudget() < radio_driver.getEstAirtimeFor((int)n + 40)) return 0;
  // A good tag authenticates the manager to this transfer, so an answer may flood when no way back is known, as a verified result may.
  return m->_mesh->loraReply(b.key, b.secret, b.path, b.path_len, answer, n, true) ? 1 : 0;
}
#endif

bool MeconIface::loraSend(void* user, const LoraLink::Peer& p, const uint8_t* frame, size_t n, bool flood_ok) {
  MeconIface* m = static_cast<MeconIface*>(user);
  if (p.channel) return m->_lora_slot >= 0 && m->_mesh->loraChannelSend(m->_lora_slot, p.key, frame, n);
  return m->_mesh->loraReply(p.key, p.secret, p.path, p.path_len, frame, n, flood_ok);
}

// One complete message on this pass, then its reply a frame at a time. Over LoRa only a signed request runs (section 2).
void MeconIface::loraTick(uint32_t now) {
  if (!_lora_bound_read || _lora_bound_dirty) {   // as ConsoleIface::loraKeyRefresh
    _lora_bound_read = true;
    _lora_bound_dirty = false;
    _lora.noteBindingRead();
    MgmtHost h = mgmtHost();
    MgmtRecord rec;
    _lora_bound_slot = mgmtState(h, &rec) == MGMT_BOUND ? rec.slot : -1;
  }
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
        const Cli::Context ctx(Cli::T_LORA, Cli::A_NONE, _mesh->postureValue());
        n = dispatch(ctx, Posture::CALLER_REMOTE_ADMIN, &_lora_link, msg, len, res, LORA_MSG_MAX + 1);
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
  _lora.tick(now, loraSend, this, loraDutyWait, this);
}

// A frame heard on a channel. Taken only on the bound channel while its binding is bound (MANAGEMENT_CHANNEL.md section 2), and
// only when addressed to this node; a reply to this Companion's own rf.request is taken on whichever slot it sent on.
bool MeconIface::onLoraChannel(int slot, const uint8_t* data, size_t n) {
  static const uint8_t ALL[LORA_CH_PREFIX] = {0};   // a report may name no one: whoever holds the channel may read it
  if (n > LORA_CH_ADDR && data[LORA_CH_ADDR] == REPORT_MARKER && memcmp(data, ALL, LORA_CH_PREFIX) == 0) {
    onRfReport(data + LORA_CH_PREFIX, LORA_CH_PREFIX, data + LORA_CH_ADDR, n - LORA_CH_ADDR);
    return false;
  }
  if (n <= LORA_CH_ADDR + LORA_HDR || memcmp(data, _mesh->self_id.pub_key, LORA_CH_PREFIX) != 0) return false;
  const uint8_t* sender = data + LORA_CH_PREFIX;
  const uint8_t* f = data + LORA_CH_ADDR;
  const size_t len = n - LORA_CH_ADDR;
  if (f[0] == REPORT_MARKER) { onRfReport(sender, LORA_CH_PREFIX, f, len); return true; }
  if (memcmp(f, LORA_REPLY_MAGIC, 4) == 0) {
    uint8_t key[32] = {0};
    memcpy(key, sender, LORA_CH_PREFIX);
    onRfReply(key, f, len);
    return true;
  }
  if (_lora_bound_slot != slot) return false;   // read on the main pass: a file read here would hold the radio's next packet
#ifdef UPD_LORA
  if (loraRoute(f, len, true) == ROUTE_DROP_GROUP_BULK) { _lora.noteGroupBulk(); return true; }   // image bytes travel point to point only
#endif
  _lora_slot = slot;
  _lora.feedChannel(sender, f, len, millis());
  return true;
}

// A ping heard on the bound management channel, by a device that is enrolled: one reply, scheduled by FmcPing. Never on another
// slot, never unenrolled, never before the binding was read (the slot is -1 until then).
bool MeconIface::fmcMay(int slot) const { return slot >= 0 && slot == _lora_bound_slot && _auth.enrolled(); }

void MeconIface::onChannelText(int slot, const char* text) {
  if (!fmcMay(slot)) return;
  CryptoRNG rng;
  uint32_t r = 0;
  rng.random(reinterpret_cast<uint8_t*>(&r), sizeof(r));
  _fmc.onText(text, _mesh->_prefs.node_name, millis(), r);
}

// The reply, when due: only on the bound channel of an enrolled device, and only with the airtime to spare.
void MeconIface::fmcTick(uint32_t now) {
  if (!_fmc.pending()) return;
  if (!fmcMay(_lora_bound_slot)) { _fmc.cancel(); return; }
  if (!_fmc.due(now)) return;
  if (_mesh->getRemainingTxBudget() < radio_driver.getEstAirtimeFor((int)FMC_REPLY_MAX + 40)) { _fmc.defer(now); return; }
  FmcFacts f;
  f.version = mecon::versionShort();
  f.uptime_s = Uptime::secs(now);
  f.battery_mv = board.getBattMilliVolts();
  f.temp_c = board.getMCUTemperature();
  f.counts = true;
  f.rx = radio_driver.getPacketsRecv();
  f.tx = radio_driver.getPacketsSent();
  f.err_flags = (uint8_t)_mesh->getErrFlags();
  char text[FMC_REPLY_MAX + 1];
  const size_t n = fmcBuild(text, sizeof(text), f);
  if (!n || !_mesh->fmcSend(_lora_bound_slot, text, n)) _fmc.dropped();
}

// rf.request {"to":"<node key hex>","message":"<the signed request, as text>"[,"slot":n]}: this Companion is the manager's radio.
// With a slot it goes on that channel, else point to point. It adds no authority: the message is carried as it came, and the
// target verifies it. Replies come back on the rf stream.
Status MeconIface::rfRequest(OpContext& c) {
  if (_rf_out) { c.error = "rf-busy"; return ST_BUSY; }
  const JsonDoc& d = *c.doc;
  char hex[65];
  if (c.req->args < 0 || !jsonGetString(d, jsonFind(d, c.req->args, "to"), hex, sizeof(hex), CS_NAME, 64)) return ST_INVALID;
  uint8_t to[32];
  for (int i = 0; i < 32; i++) {
    unsigned v;
    if (sscanf(hex + 2 * i, "%2x", &v) != 1) return ST_INVALID;
    to[i] = (uint8_t)v;
  }
  char* msg = static_cast<char*>(malloc(LORA_MSG_MAX + 1));
  if (!msg) { c.error = "no-memory"; return ST_BUSY; }
  if (!jsonGetString(d, jsonFind(d, c.req->args, "message"), msg, LORA_MSG_MAX + 1, CS_ANY, 1)) {
    free(msg);
    c.error = "too-large";
    return ST_INVALID;
  }
  memcpy(_rf_to, to, 32);
  int64_t slot = -1;
  const int st = jsonFind(d, c.req->args, "slot");
  if (st >= 0 && !jsonGetInt(d, st, 0, 255, &slot)) { free(msg); return ST_INVALID; }
  // The whole message's airtime against the duty window before anything is kept: frames that drip out past the target's
  // reassembly window are lost together. Nothing is queued when it does not fit.
  {
    uint32_t wait_s;
    const RfAdmit a = rfAdmit(dutyWaitFor(rfRequestPacketBytes(), rfFrameCount(strlen(msg))), &wait_s);
    if (a != RF_FITS) {
      Iface::wipe(msg, strlen(msg));
      free(msg);
      if (a == RF_NEVER) { c.error = "too-large"; return ST_INVALID; }
      c.error = "duty";
      c.wait_s = wait_s;
      return ST_BUSY;
    }
  }
  _rf_slot = (int)slot;
  _rf_out = reinterpret_cast<uint8_t*>(msg);
  _rf_len = strlen(msg);
  _rf_off = 0;
  _rf_idx = 0;
  // A retry of a message whose frames did not all arrive names its xid: the target keeps what it has, and this fills the gap.
  const int xt = jsonFind(d, c.req->args, "xid");
  int64_t xv;
  if (xt >= 0 && jsonGetInt(d, xt, 0, 255, &xv)) _rf_xid = (uint8_t)xv;
  else _rf_xid++;
  _rf_count = (uint8_t)((_rf_len + LORA_REQ_PAYLOAD - 1) / LORA_REQ_PAYLOAD);
  _rf_next = millis();
  JsonWriter& w = *c.out;
  w.key("xid"); w.num(_rf_xid);
  w.key("frames"); w.num(_rf_count);
  return ST_OK;
}

// Until `frames` packets of `packet_bytes` fit the duty window if nothing else is sent: 0 now, DUTY_NEVER over the whole limit.
uint32_t MeconIface::dutyWaitFor(size_t packet_bytes, unsigned frames) {
  const uint64_t need = (uint64_t)radio_driver.getEstAirtimeFor((int)packet_bytes) * frames;
  return _mesh->getDutyWaitMs(need > 0xFFFFFFFEull ? 0xFFFFFFFEu : (uint32_t)need);
}

uint32_t MeconIface::loraDutyWait(void* user, size_t packet_bytes, unsigned frames) {
  return static_cast<MeconIface*>(user)->dutyWaitFor(packet_bytes, frames);
}

void MeconIface::rfTick(uint32_t now) {
  if (!_rf_out || (int32_t)(now - _rf_next) < 0) return;
  HeapScope hs("stream.rf");
  uint8_t f[LORA_HDR + LORA_REQ_PAYLOAD];
  const size_t take = _rf_len - _rf_off < LORA_REQ_PAYLOAD ? _rf_len - _rf_off : LORA_REQ_PAYLOAD;
  f[0] = LORA_MARKER; f[1] = _rf_xid; f[2] = _rf_idx; f[3] = _rf_count;
  memcpy(f + LORA_HDR, _rf_out + _rf_off, take);
  const bool sent = _rf_slot >= 0 ? _mesh->loraChannelSend(_rf_slot, _rf_to, f, LORA_HDR + take) : _mesh->rfSend(_rf_to, f, LORA_HDR + take);
  if (!sent) { _rf_next = now + 200; return; }   // no packet free: the next pass tries
  _rf_off += take;
  _rf_idx++;
  _rf_next = now + LORA_FRAME_GAP_MS;
  if (_rf_off >= _rf_len) {
    Iface::wipe(_rf_out, _rf_len);
    free(_rf_out);
    _rf_out = nullptr;
  }
}

// ---- the gateway's bulk frames (LORA_UPDATES.md section 6)

uint32_t MeconIface::bulkFrameMs() const { return radio_driver.getEstAirtimeFor((int)Iface::bulkPacketBytes(Iface::BULK_ROOM)); }

// What bulk may still spend this hour before the reserve, less the frames already waiting, and how many wait.
void MeconIface::bulkFigures(uint32_t* budget_ms, unsigned* queued) const {
  const unsigned q = _bq ? _bq->n : 0;
  *queued = q;
  *budget_ms = Iface::bulkBudgetMs(_mesh->getDutyLimitMs(), _mesh->getTrailingAirtimeMs(), q * bulkFrameMs());
}

void MeconIface::writeBulkFigures(JsonWriter& w) const {
  uint32_t budget;
  unsigned queued;
  bulkFigures(&budget, &queued);
  w.key("queued"); w.unum(queued);
  w.key("bulk_budget_ms"); w.unum(budget);
}

void MeconIface::bulkClear() {
  if (!_bq) return;
  Iface::wipe(_bq, sizeof(*_bq));
  delete _bq;
  _bq = nullptr;
}

// rf.bulk {"to":"<node key hex>","frames":["<base64 of one bulk frame>", ...]}: queues bulk frames for that node, point to point,
// and answers at once. It never reads a frame beyond its shape (a bulk marker, at most one datagram), and keeps it only until it
// is sent. Nothing is queued unless every frame is.
Status MeconIface::rfBulk(OpContext& c) {
  const JsonDoc& d = *c.doc;
  char hex[65];
  if (c.req->args < 0 || !jsonGetString(d, jsonFind(d, c.req->args, "to"), hex, sizeof(hex), CS_NAME, 64)) { c.error = "bad-args"; return ST_INVALID; }
  uint8_t to[32];
  for (int i = 0; i < 32; i++) {
    unsigned v;
    if (sscanf(hex + 2 * i, "%2x", &v) != 1) { c.error = "bad-args"; return ST_INVALID; }
    to[i] = (uint8_t)v;
  }
  const int arr = jsonFind(d, c.req->args, "frames");
  if (!isArray(d, arr) || d.tok[arr].size < 1 || d.tok[arr].size > (int)Iface::BULK_BLOCK_MAX) { c.error = "bad-args"; return ST_INVALID; }
  const unsigned count = (unsigned)d.tok[arr].size;
  const bool fresh = !_bq;
  if (!_bq) _bq = new (std::nothrow) BulkQueue();
  if (!_bq) { c.error = "no-memory"; return ST_BUSY; }
  if (fresh) { memset(_bq, 0, sizeof(*_bq)); }
  BulkQueue& q = *_bq;
  Status st = ST_OK;
  // Decoded straight into the queue's free slots, so no frame sits on the stack; they count only once all are good.
  unsigned i = 0;
  for (; i < count && st == ST_OK; i++) {
    char b64[4 * (Iface::BULK_ROOM + 2) / 3 + 8];
    const unsigned slot = (q.head + q.n + i) % Iface::BULK_QUEUE_MAX;
    long n = -1;
    if (q.n + i < Iface::BULK_QUEUE_MAX && jsonGetString(d, jsonElem(d, arr, (int)i), b64, sizeof(b64), CS_ANY, 4))
      n = Upd::base64Decode(b64, strlen(b64), q.data[slot], Iface::BULK_ROOM);
    if (n < 0 || !Iface::bulkFrameShape(q.data[slot], (size_t)n)) { c.error = "bad-args"; st = ST_INVALID; break; }
    q.len[slot] = (uint8_t)n;
  }
  if (st == ST_OK && q.n && memcmp(q.to, to, 32) != 0) { c.error = "rf-busy"; st = ST_BUSY; }   // one node at a time
  if (st == ST_OK && q.n + count > Iface::BULK_QUEUE_MAX) { c.error = "queue-full"; st = ST_BUSY; }
  if (st == ST_OK) {
    uint32_t budget;
    unsigned queued;
    bulkFigures(&budget, &queued);
    if (!Iface::bulkFits(budget, count, bulkFrameMs())) { c.error = "bulk-budget"; st = ST_BUSY; }   // the 80% ceiling: nothing queued
  }
  if (st != ST_OK) {
    if (!q.n) bulkClear();
    return st;
  }
  if (!q.n) { memcpy(q.to, to, 32); q.last_ms = millis(); }
  q.n = (uint8_t)(q.n + count);
  _bulk_next = millis();
  writeBulkFigures(*c.out);
  return ST_OK;
}

// rf.status: the same two figures as rf.bulk answers with, queuing nothing, so a manager paces itself instead of filling the queue.
Status MeconIface::rfStatus(OpContext& c) {
  writeBulkFigures(*c.out);
  return ST_OK;
}

// One queued frame a pass, point to point, while the 80% ceiling and the radio's queue allow. Frames that wait ten minutes for
// either are dropped and counted: a manager that stopped must not leave a queue that blocks the next call.
void MeconIface::bulkTick(uint32_t now) {
  if (!_bq) return;
  if (!_bq->n) { bulkClear(); return; }
  if ((int32_t)(now - _bq->last_ms) >= (int32_t)Iface::BULK_QUEUE_MS) { _bulk_dropped += _bq->n; bulkClear(); return; }
  if ((int32_t)(now - _bulk_next) < 0 || _mesh->getOutboundDepth() > 0) return;   // one packet at a time: the budget below is then true
  if (Iface::bulkBudgetMs(_mesh->getDutyLimitMs(), _mesh->getTrailingAirtimeMs(), 0) < bulkFrameMs()) return;
  const unsigned h = _bq->head;
  if (!_mesh->rfSend(_bq->to, _bq->data[h], _bq->len[h])) { _bulk_next = now + 200; return; }   // no packet free: the next pass tries
  memcpy(_bulk_to, _bq->to, 32);
  _bulk_to_valid = true;
  Iface::wipe(_bq->data[h], _bq->len[h]);
  _bq->head = (uint8_t)((h + 1) % Iface::BULK_QUEUE_MAX);
  _bq->n--;
  _bq->last_ms = now;
  _bulk_sent++;
  _bulk_next = now;
}

// A reply datagram of exactly a block answer, from the node bulk frames went to: on the rf stream as it came, base64. The
// gateway never decodes it; the manager holds the keys.
bool MeconIface::onBulkAnswer(const uint8_t* key, const uint8_t* data, size_t n) {
  if (!Iface::bulkAnswerRelayable(_bulk_to_valid, _bulk_to, key, data, n)) return false;
  _bulk_answers++;
  char* body = static_cast<char*>(malloc(400));
  char* ev = static_cast<char*>(malloc(700));
  if (body && ev) {
    char hex[65];
    hexOf(hex, key, 32);
    char b64[4 * (Iface::ANSWER_LEN + 2) / 3 + 4];
    base64Encode(b64, data, Iface::ANSWER_LEN);   // the padding of the datagram is not the answer's
    JsonWriter w(body, 400);
    w.beginObject();
    w.key("from"); w.str(hex);
    w.key("answer"); w.str(b64);
    w.endObject();
    if (w.ok()) {
      const uint32_t ts = _mesh->getRTCClock()->knownTime();
      int m = writeEvent(ev, 700, STREAMS[SID_RF].name, ++_clock.seq[SID_RF], _epoch, ts != 0, ts, body);
      if (m > 0) m = _prov.sign(STREAMS[SID_RF].name, ev, (size_t)m, 700);
      if (m > 0) sendEvent(SID_RF, ev, (size_t)m);   // a lost answer costs the manager one block: it sends the block again
    }
  }
  free(body);
  free(ev);
  return true;
}

// A reply frame for this Companion's rf.request: when it completes it goes out on the rf stream as it came.
// status.get's "rf": what became of replies to this Companion's rf.request, so a manager that hears nothing can see where
// they stopped. replies: reply frames handed to onRfReply; completed: messages they made; then the link's own counts.
// Only once a reply frame has come: a status.get answered over LoRa sits close to the reply's bound, and a Companion
// that never sent rf.request has nothing to say here.
// Events the links' queues had no room for since boot, all links together: each is a usig_seq gap a reader sees. Only
// when there were some, as rf: a status.get over LoRa sits close to the reply's bound.
uint32_t MeconIface::eventsDropped() const {
  uint32_t n = 0;
  for (const Link& l : _links) if (l.q) n += l.q->droppedEvents();
  return n + _held_lost;
}

void MeconIface::writeRfCounts(Iface::JsonWriter& w) const {
  if (!_rf_frames_in) return;
  w.key("rf"); w.beginObject();
  w.key("replies"); w.unum(_rf_frames_in);
  w.key("completed"); w.unum(_rf_completed);
  _rf.writeCountFields(w);
  const LoraLink::LastIncomplete& li = _rf.lastIncomplete();
  if (li.any) {   // which frames of the last reply that expired arrived: the rest were lost on the way (#539)
    w.key("last_incomplete"); w.beginObject();
    w.key("xid"); w.unum(li.xid);
    w.key("count"); w.unum(li.count);
    w.key("have"); w.unum(li.have);
    w.endObject();
  }
  w.endObject();
}

// lora.trace: when the last LoRa management frames went on the air here, and when the last reply frames were heard, against
// the clock now, so a lost frame can be placed against its neighbours (#542). Apart from status.get, whose signed result an
// enrolled manager with both rings full outgrew (busy too-large-to-sign on v0.3.6).
void MeconIface::writeLoraTrace(Iface::JsonWriter& w) const {
  const Iface::LoraTxTrace& t = _mesh->loraTx();
  w.key("now_ms"); w.unum((uint32_t)millis());
  w.key("sent"); w.beginArray();    // the newest first: [frame index, millis when it went on the air]
  Iface::LoraTxTrace::Sent sent;
  for (int i = 0; t.recent(i, &sent); i++) { w.beginArray(); w.unum(sent.idx); w.unum(sent.ms); w.endArray(); }
  w.endArray();
  w.key("heard"); w.beginArray();   // the newest first: [xid, frame index, millis when it was heard]
  for (int k = 0; k < _rf_hcount; k++) {
    const RfHeard& h = _rf_heard[(_rf_hnext - 1 - k + RF_HEARD) % RF_HEARD];
    w.beginArray(); w.unum(h.xid); w.unum(h.idx); w.unum(h.ms); w.endArray();
  }
  w.endArray();
}

void MeconIface::onRfReply(const uint8_t* key, const uint8_t* frame, size_t n) {
  _rf_frames_in++;
  if (n > 5) {   // when each reply frame was heard, with its xid and index (#542: read beside the sender's times)
    _rf_heard[_rf_hnext] = RfHeard{frame[4], frame[5], (uint32_t)millis()};
    _rf_hnext = (_rf_hnext + 1) % RF_HEARD;
    if (_rf_hcount < RF_HEARD) _rf_hcount++;
  }
  if (n <= LORA_REPLY_HDR) return;
  uint8_t* f = static_cast<uint8_t*>(malloc(n));
  if (!f) return;
  memcpy(f, frame + 3, n - 3);   // the three bytes before the xid become the header's marker
  f[0] = LORA_MARKER;
  static const uint8_t NO_SECRET[32] = {0};
  const LoraLink::Feed r = _rf.feed(key, NO_SECRET, nullptr, LoraLink::PATH_UNKNOWN, f, n - 3, _rf_slot >= 0 ? LORA_CH_REPLY_PAYLOAD : LORA_REPLY_PAYLOAD, millis());
  free(f);
  if (r != LoraLink::F_COMPLETE) return;
  LoraLink::Peer* p = _rf.nextComplete();
  if (!p) return;
  _rf_completed++;
  char* data = static_cast<char*>(malloc(RESULT_MAX));
  char* ev = static_cast<char*>(malloc(RESULT_MAX));
  if (data && ev) {
    char hex[65];
    hexOf(hex, key, 32);
    if (_rf_slot >= 0) hex[2 * LORA_CH_PREFIX] = 0;   // the channel names a prefix, no whole key
    JsonWriter w(data, RESULT_MAX);
    w.beginObject();
    w.key("from"); w.str(hex);
    w.key("xid"); w.num(p->xid);
    w.key("message"); w.str(LoraLink::message(*p));
    w.endObject();
    const uint32_t ts = _mesh->getRTCClock()->knownTime();
    const uint32_t seq = ++_clock.seq[SID_RF];
    int m = -1;
    if (w.ok()) {
      m = writeEvent(ev, RESULT_MAX, STREAMS[SID_RF].name, seq, _epoch, ts != 0, ts, data);
      if (m > 0) m = _prov.sign(STREAMS[SID_RF].name, ev, (size_t)m, RESULT_MAX);
    }
    if (m <= 0) {   // the reply, escaped, outgrew the event: say so, with its size, rather than send nothing
      JsonWriter e(data, RESULT_MAX);
      e.beginObject();
      e.key("from"); e.str(hex);
      e.key("xid"); e.num(p->xid);
      e.key("error"); e.str("too-large");
      e.key("size"); e.unum(LoraLink::messageLen(*p));
      e.endObject();
      if (e.ok()) {
        m = writeEvent(ev, RESULT_MAX, STREAMS[SID_RF].name, seq, _epoch, ts != 0, ts, data);
        if (m > 0) m = _prov.sign(STREAMS[SID_RF].name, ev, (size_t)m, RESULT_MAX);
      }
    }
    if (m > 0) {
      if (rfFitsAll((size_t)m)) {
        sendEvent(SID_RF, ev, (size_t)m);
      } else if (!_rf_pend && (_rf_pend = static_cast<char*>(malloc((size_t)m))) != nullptr) {
        memcpy(_rf_pend, ev, (size_t)m);   // held until every subscribed link can take it (rfPendingTick)
        _rf_pend_len = (size_t)m;
        _rf_pend_until = millis() + RF_PEND_MS;
        _rf_pend_seq = seq;
        _rf_pend_xid = p->xid;
        _rf_pend_size = LoraLink::messageLen(*p);
        memcpy(_rf_pend_from, hex, sizeof(_rf_pend_from));
        applyHolds(true);   // room for it, which observations and periodic events no longer take (#531)
      } else {
        rfLost(hex, p->xid, LoraLink::messageLen(*p), seq, "queue-full");   // one is already held: say this one is lost
      }
    }
  }
  free(data);
  free(ev);
  _rf.release(*p);
}

// Whether every link subscribed to rf can take an event of n bytes now (a link with no queue yet allocates one on push).
bool MeconIface::rfFitsAll(size_t n) const {
  for (const Link& l : _links)
    if (l.subs.s[SID_RF].active && l.q && !l.q->eventFits(n)) return false;
  return true;
}

void MeconIface::applyHolds(bool on) {
  for (Link& l : _links) {
    if (!l.q) continue;
    size_t n = 0;
    if (on && _rf_pend && l.subs.s[SID_RF].active) n += _rf_pend_len;
    if (on && _job_pend && jobLink(l)) n += _job_pend_len;
    if (on && _msg_pend && jobLink(l)) n += _msg_pend_len;
    l.q->hold(n);
  }
}

void MeconIface::rfPendingTick(uint32_t now) {
  if (!_rf_pend) return;
  applyHolds(false);   // the room kept is the held reply's own
  if (rfFitsAll(_rf_pend_len)) {
    sendEvent(SID_RF, _rf_pend, _rf_pend_len);
  } else if ((int32_t)(now - _rf_pend_until) >= 0) {
    rfLost(_rf_pend_from, _rf_pend_xid, _rf_pend_size, _rf_pend_seq, "queue-full");
  } else {
    applyHolds(true);
    return;
  }
  free(_rf_pend);
  _rf_pend = nullptr;
  applyHolds(true);
}

bool MeconIface::jobLink(const Link& l) { return l.src && l.may_read && l.src->isConnected(); }

bool MeconIface::jobFitsAll(size_t n) const {
  for (const Link& l : _links)
    if (jobLink(l) && l.q && !l.q->eventFits(n)) return false;
  return true;
}

void MeconIface::jobSend(const char* ev, size_t n) {
  for (Link& l : _links) {
    if (!jobLink(l) || !ensureQueue(l)) continue;
    l.q->push(Iface::OutQueue::EVENT, reinterpret_cast<const uint8_t*>(ev), n);
  }
}

void MeconIface::jobPendingTick(uint32_t now) {
  if (!_job_pend) return;
  applyHolds(false);
  if (jobFitsAll(_job_pend_len)) {
    jobSend(_job_pend, _job_pend_len);
  } else if ((int32_t)(now - _job_pend_until) >= 0) {
    _held_lost++;   // given up: its state is still in job.get and job.list
  } else {
    applyHolds(true);
    return;
  }
  free(_job_pend);
  _job_pend = nullptr;
  applyHolds(true);
}

// A short signed rf event saying a reply was lost, and why: {from, xid, error, size}, under the reply's own seq.
void MeconIface::rfLost(const char* from, uint32_t xid, size_t size, uint32_t seq, const char* why) {
  char data[200];
  char ev[480];
  JsonWriter e(data, sizeof(data));
  e.beginObject();
  e.key("from"); e.str(from);
  e.key("xid"); e.num(xid);
  e.key("error"); e.str(why);
  e.key("size"); e.unum(size);
  e.endObject();
  if (!e.ok()) return;
  const uint32_t ts = _mesh->getRTCClock()->knownTime();
  int m = writeEvent(ev, sizeof(ev), STREAMS[SID_RF].name, seq, _epoch, ts != 0, ts, data);
  if (m > 0) m = _prov.sign(STREAMS[SID_RF].name, ev, (size_t)m, sizeof(ev));
  if (m > 0) sendEvent(SID_RF, ev, (size_t)m);
}

uint8_t MeconIface::reportProduced(void*) {
  LocationFix f;
  ReportData probe;
  return RF_HEALTH | RF_RADIO | RF_COUNTERS | (readLocation(sensors.getLocationProvider(), f) ? RF_LOCATION : 0) |
         (fillReportConnectivity(probe) ? RF_CONNECTIVITY : 0);
}
bool MeconIface::reportMayRead(void* user) { return streamAllow(user, Cli::C_PRIVATE); }
const char* MeconIface::reportIssuer(void* user) { return static_cast<MeconIface*>(user)->_auth.signingIssuer(); }
bool MeconIface::reportIssuerValid(void* user, const char* issuer) { return static_cast<MeconIface*>(user)->_auth.issuerValid(issuer); }
uint32_t MeconIface::reportRandom(void*) {
  CryptoRNG rng;
  uint32_t v = 0;
  rng.random(reinterpret_cast<uint8_t*>(&v), sizeof(v));
  return v;
}

// Room for the largest report, as an anonymous datagram with its packet's headers.
bool MeconIface::reportAirtimeOk(void* user) {
  return static_cast<MeconIface*>(user)->_mesh->getRemainingTxBudget() >= radio_driver.getEstAirtimeFor((int)REPORT_MAX + 40);
}
// As a Repeater: a report goes on the management channel, never a public one.
bool MeconIface::reportCanSend(void* user, const uint8_t* to, int slot) {
  return slot >= 0 ? slot == static_cast<MeconIface*>(user)->_lora_bound_slot : to != nullptr;
}
uint32_t MeconIface::reportAirtimeWaitMs(void* user) {
  return static_cast<MeconIface*>(user)->_mesh->getDutyWaitMs(radio_driver.getEstAirtimeFor((int)REPORT_MAX + 40));
}

// What a report.list result may fill: over LoRa a whole reply is LORA_MSG_MAX with its signed envelope, about 230 bytes, in it.
size_t MeconIface::reportPageBudget(void* user) { return static_cast<MeconIface*>(user)->onLora() ? 760 : 1100; }

bool MeconIface::reportSend(void* user, uint8_t fields, const uint8_t* to, int slot, uint32_t* seq, uint8_t* built, size_t* built_len) {
  MeconIface* m = static_cast<MeconIface*>(user);
  if (slot >= 0 && slot != m->_lora_bound_slot) return false;   // as a Repeater: a report goes on the management channel, never a public one
  ReportData d;
  fillReportCommon(d, board, Uptime::secs(millis()));
  RadioCounts counts;
  counts.known = true;
  counts.rx_total = radio_driver.getPacketsRecv();
  counts.tx_total = radio_driver.getPacketsSent();
  counts.rx_errors = radio_driver.getPacketsRecvErrors();
  fillReportRadio(d, *m->_mesh, radio_driver, counts);
  fillReportCounters(d, *m->_mesh);
  if ((fields & RF_CONNECTIVITY) && !fillReportConnectivity(d)) return false;
  if (fields & RF_LOCATION) {
    LocationFix f;
    if (!readLocation(sensors.getLocationProvider(), f)) return false;
    fillReportLocation(d, f);
  }
  uint8_t b[REPORT_MAX];
  const size_t n = m->_prov.makeReport(b, sizeof(b), fields, d, m->_mesh->getRTCClock()->knownTime(), seq);
  if (!n) return false;
  if (built) { memcpy(built, b, n); *built_len = n; }
  static const uint8_t ALL[32] = {0};
  if (slot >= 0) return m->_mesh->loraChannelSend(slot, to ? to : ALL, b, n);
  return to && m->_mesh->rfSend(to, b, n);
}

// A compact report heard: out on the rf stream as it came, for the manager to decode and verify.
void MeconIface::onRfReport(const uint8_t* key, size_t key_len, const uint8_t* bytes, size_t n) {
  if (n < REPORT_HEADER + REPORT_SIG || bytes[1] != REPORT_VERSION) return;
  const uint8_t fields = bytes[2];
  const size_t len = REPORT_HEADER + reportFieldsLen(fields) + REPORT_SIG;
  if (len > n) return;   // the datagram pads to whole blocks: the fields say where it ends
  char* data = static_cast<char*>(malloc(400));
  char* ev = static_cast<char*>(malloc(700));
  if (data && ev) {
    char hex[65];
    hexOf(hex, key, key_len);
    char b64[4 * (REPORT_MAX + 2) / 3 + 4];
    base64Encode(b64, bytes, len);
    JsonWriter w(data, 400);
    w.beginObject();
    w.key("from"); w.str(hex);
    w.key("report"); w.str(b64);
    w.endObject();
    if (w.ok()) {
      const uint32_t ts = _mesh->getRTCClock()->knownTime();
      int m = writeEvent(ev, 700, STREAMS[SID_RF].name, ++_clock.seq[SID_RF], _epoch, ts != 0, ts, data);
      if (m > 0) m = _prov.sign(STREAMS[SID_RF].name, ev, (size_t)m, 700);
      if (m > 0) sendEvent(SID_RF, ev, (size_t)m);
    }
  }
  free(data);
  free(ev);
}

// One part of the screen frame in hand. Beside streamTick for the same reason as drainLogs: a signature on top of its
// frame would overrun the loop stack.
void MeconIface::screenTick(uint32_t now) {
  if (!_screen.due(now)) return;
  bool any = _mqtt_subs.s[SID_SCREEN].active;
  for (Link& l : _links) any = any || l.subs.s[SID_SCREEN].active;
  if (!any) { _screen.cancel(); return; }
  HeapScope hs("stream.screen");
  char* data = static_cast<char*>(malloc(ScreenFeed::DATA_CAP));
  char* ev = static_cast<char*>(malloc(ScreenFeed::EVENT_CAP));
  if (data && ev && _screen.next(now, data, ScreenFeed::DATA_CAP)) {
    const uint32_t ts = _mesh->getRTCClock()->knownTime();
    int n = writeEvent(ev, ScreenFeed::EVENT_CAP, STREAMS[SID_SCREEN].name, ++_clock.seq[SID_SCREEN], _epoch, ts != 0, ts, data);
    if (n > 0) n = _prov.sign(STREAMS[SID_SCREEN].name, ev, (size_t)n, ScreenFeed::EVENT_CAP);
    if (n > 0) sendEvent(SID_SCREEN, ev, (size_t)n);
  } else if (!data || !ev) {
    _screen.cancel();   // no memory for this part: the frame is lost, and the seq gap or missing part shows it
  }
  free(data);
  free(ev);
}

uint8_t MeconIface::postureNow() const { return _mesh->postureValue(); }

bool MeconIface::cableLocked(const BaseSerialInterface* src, const Cli::Context& c) {
  if (!_auth.enrolled() || c.posture == 0 || c.transport != Cli::T_USB || c.auth != Cli::A_CABLE) return false;
  const Link* l = linkFor(src, false);
  Cli::Context x = c;
  _auth.stampContext(x, l ? &l->unlock : nullptr);
  return !x.unlocked;
}

bool MeconIface::curLinkIsCable() const { return _cur_link && _cur_link->src && _cur_link->src->isCableTransport(); }

bool MeconIface::rxPartial() const {
  for (const Link& l : _links)
    if (l.src && l.rx.active()) return true;
  return false;
}

void MeconIface::loop(uint32_t now) {
#ifdef MECON_BOOT_TRACE
  {
    static uint32_t next = 60000;
    if ((int32_t)(now - next) >= 0) {
      next = now + 60000;
      char jid[Iface::Job::ID_CAP + 1] = "";
      uint8_t jst = 0;
      const bool open = _updates.traceOpenJob(jid, sizeof(jid), &jst);
      MECON_TRACE("minute ms=%lu heap=%lu open_update_job=%s state=%u", (unsigned long)now,
#ifdef ESP32
                  (unsigned long)ESP.getFreeHeap(),
#else
                  0ul,
#endif
                  open ? "yes" : "no", open ? (unsigned)jst : 0u);
    }
  }
#endif
  if (!_standing_begun) {
    _standing_begun = true;
    _standing.begin(ReportHost{reportSend, reportProduced, reportMayRead, reportIssuer, reportIssuerValid, reportRandom, reportAirtimeOk, standingStore(), this, keptStore(), reportPageBudget, 0, reportAirtimeWaitMs, reportCanSend}, now);
  }
  _gap.tick(now);
  tickBatteryLevel(now, &board);
#ifdef BATTERY_SLEEP
  BatterySleep::loopTick(now, batteryLevel(), &board, [](void* u, bool emergency) {   // the protective sleep
    MeconIface* self = static_cast<MeconIface*>(u);
    return BatterySleep::busyOf(self->_jobs, self->_updates, emergency);
  }, this, [](void* u) { static_cast<MeconIface*>(u)->_mesh->saveDirtyContacts(); });   // what is already dirty, once
#endif
  BleEvents::drain(now);   // what the BLE stack's task noted, into the debug ring
  _jobs.tick(now);
  _auth.continuityReconcile(Posture::isHardened(_mesh->postureValue()));   // Hardened holds no package (#118)
  _auth.delegateReconcile(Posture::isHardened(_mesh->postureValue()));     // and no delegated identity (Issue #552)
  _updates.loop(now);
  if (_reboot_at && (int32_t)(now - _reboot_at) >= 0) {
    KeptReports::flushAll();   // kept reports still waiting for their write
    _mesh->saveDirtyContacts();   // as the native CMD_REBOOT does: a contact change still waiting for its lazy save
    board.reboot();
  }
  // While a request is arriving in frames, build no event: signing one holds the loop off the port long enough for a
  // V3's 1 KB receive ring to overflow and lose the request (#519). Bounded by the reassembly timeout.
  const bool receiving = rxPartial();
  if (!receiving) {
    rfPendingTick(now);   // first: a held rf reply takes the room the queue has before periodic pages refill it (#531)
    jobPendingTick(now);  // and a held job event (#536)
    streamTick(now);
    tellMessages();
    tellInbox();
    drainLogs();   // beside streamTick, not inside it: a signed log event on top of its frame overran the loop stack (#234)
    drainDebug();
    inventoryTick(now);
  }
  loraTick(now);
  fmcTick(now);
  rfTick(now);
  bulkTick(now);
  _rf.expireReplies(now, _rf_slot >= 0);   // a reply still missing frames at its deadline is counted and freed (#539)
  _standing.tick(now);
  if (!receiving) screenTick(now);
  const bool cable_up = cableLineUp();
  for (Link& l : _links) {
    if (!l.src) continue;
    if (!cable_up) l.unlock.clear();   // the cable's host went: only the cable holds an unlock (AUTHORITY.md section 10)
    if (!l.src->isConnected()) {   // the link dropped: its nonce, its challenge and its unlock go with it
      l.nonce[0] = 0;
      l.unlock.clear();
      l.subs.clear();              // and its subscriptions and queued messages: the next client on it inherits nothing
      if (l.q) l.q->clear();
      l.may_read = false;
    }
    if (l.rx.tick(now)) {
      uint8_t xid;
      l.rx.takeDiscard(&xid);
      sendIncomplete(l, now);
    }
    if (!l.q || !l.q->count()) continue;
    uint8_t f[FRAME_MAX];
    if (!_mesh->ifaceWritable(l.src)) continue;
    size_t n = l.q->nextFrame(f);
    if (n) _mesh->ifaceWrite(l.src, f, n);
  }
}

#endif  // ENABLE_MECON_IFACE
