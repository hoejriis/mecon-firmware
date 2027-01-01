#pragma once
// The operations both device-interface transports answer (Issue #173): the Companion (MeconIface) and the Repeater and Room
// server console with its broker and LoRa sessions (ConsoleIface). One table entry and one handler each: name, handler,
// privilege class, whether the result is kept, and when hello offers it. hello lists what the tables hold, so an operation
// is added here once and nowhere else. An operation of one transport alone is in that transport's own table, transportOps().
//
// H is the transport's class. What differs between the two is a small hook on it: its identity, clock, subscriptions,
// hosts of the native tables, and the members of hello and status.get that only it has.
//
// Each transport includes this in one .cpp file only, where its table and handlers are then built.
#include <Arduino.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include "AuditOps.h"
#include "ChannelOps.h"
#include "CliRunOps.h"
#include "DebugOps.h"
#include "DeployAuth.h"
#include "DevIdHello.h"
#include "IfaceConfig.h"
#include "IfaceDispatch.h"
#include "JobService.h"
#include "KeyExportOps.h"
#include "LoraDispatch.h"
#include "LoraLink.h"
#include "MgmtChannel.h"
#include "NetProfileOps.h"
#include "ResetOps.h"
#include "StandingOps.h"
#include "Streams.h"
#include "WifiScanOps.h"
#include "Wipe.h"
#include "helpers/MeconVersion.h"
#include "helpers/Posture.h"
#include "helpers/updates/UpdFeatures.h"
#include "helpers/updates/UpdService.h"
#include "helpers/updates/UpdSlot.h"

namespace Iface {

inline void hexText(char* out, const uint8_t* b, size_t n) {
  static const char H[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    out[2 * i] = H[b[i] >> 4];
    out[2 * i + 1] = H[b[i] & 15];
  }
  out[2 * n] = 0;
}

// Runs an operation of a native table (config, channels, contacts, ...) with that table's host as its user.
inline Status runWith(OpContext& c, void* host, Status (*op)(OpContext&)) {
  OpContext cc = c;
  cc.user = host;
  const Status st = op(cc);
  c.error = cc.error;
  return st;
}

template <class H>
struct SharedOps {
  static H* self(OpContext& c) { return static_cast<H*>(c.user); }

  // Where hello stops adding capabilities, as the size of the result so far; H::HELLO_SIGNED_BUDGET is the transport's own
  // for a signed result. Over LoRa a whole reply is at most LORA_MSG_MAX (1,024 bytes): the signed envelope, about 230 bytes
  // without a nonce, leaves this much for the hello's body before it pages.
  enum : size_t { HELLO_PLAIN_BUDGET = 1500, HELLO_LORA_BUDGET = 700 };

  static Status opHello(OpContext& c) {
    H* m = self(c);
    JsonWriter& w = *c.out;
    char key[65];
    hexText(key, m->nodeKey(), 32);
    w.key("interface"); w.str("1.0");
    w.key("device_id"); w.str(m->deviceIdHex());
    w.key("node_key"); w.str(key);
    if (m->nodeIdentity()) {
      const Status ds = writeDeviceIdSig(c, *m->nodeIdentity(), m->deviceIdHex());
      if (ds != ST_OK) return ds;
    }
    w.key("role"); w.str(m->roleName());
    w.key("hardware"); w.str(m->hardwareName());
    w.key("firmware"); w.str(mecon::versionFull());
    w.key("variant"); w.str(MECON_VARIANT);
    w.key("upstream"); w.str(MECON_UPSTREAM_BASE);
    w.key("epoch"); w.unum(m->epoch());
    m->helloBeforeList(w);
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
    const bool lora = m->onLora();
    const size_t room = lora ? (size_t)HELLO_LORA_BUDGET : m->auth().enrolled() ? (size_t)H::HELLO_SIGNED_BUDGET : (size_t)HELLO_PLAIN_BUDGET;
    unsigned idx = 0;
    int next = -1;
    // `feature`: a capability that names no operation (UPD_LORA_DEFLATE_CAPABILITY), listed on every link.
    auto add = [&](const char* cap, bool feature = false) {
      if (lora && !feature && !loraOpAllowed(cap)) return;   // an operation or stream this link does not carry is not offered on it
      if (idx++ < (unsigned)from || next >= 0) return;
      if (w.size() + strlen(cap) + 3 > room) { next = (int)idx - 1; return; }
      w.str(cap);
    };
    w.key("capabilities"); w.beginArray();
    // hello and the streams first, so a manager reading only the first page still has what it subscribes to.
    add("hello");
    const uint32_t streams = m->streamsProduced();
    for (int sid = 0; sid < STREAM_COUNT; sid++) {
      if (!(streams & (1u << sid))) continue;
      char cap[24];
      snprintf(cap, sizeof(cap), "stream.%s", STREAMS[sid].name);
      add(cap);
    }
    size_t n;
    const OpEntry* t = table(&n);
    for (size_t i = 1; i < n; i++) if (offered(m, t[i])) add(t[i].name);   // hello, the first entry, is listed
    t = H::transportOps(&n);
    for (size_t i = 0; i < n; i++) if (offered(m, t[i])) add(t[i].name);
#ifdef UPD_LORA_DEFLATE_CAPABILITY
    add(UPD_LORA_DEFLATE_CAPABILITY, true);   // takes a manifest that names a deflate transfer (LORA_UPDATES.md section 6)
#endif
    if (Upd::slotIsLoaderBoard()) add(UPD_STAGE_APPLY_CAPABILITY, true);   // applies a stage image (UPDATES.md section 3.1)
    w.endArray();
    if (next >= 0) { w.key("next"); w.num(next); }
    m->helloAfterList(w);
    return ST_OK;
  }
  static bool offered(H* m, const OpEntry& op) { return op.offer == OFFER_ALWAYS || (op.offer != OFFER_NEVER && m->offers(op.offer)); }

  static Status opStatus(OpContext& c) {
    H* m = self(c);
    JsonWriter& w = *c.out;
    w.key("device_id"); w.str(m->deviceIdHex());
    w.key("epoch"); w.unum(m->epoch());
    m->writeStatusHealth(w);
    const bool hardened = Posture::isHardened(m->postureNow());
    w.key("posture"); w.str(hardened ? "hardened" : "normal");
    m->auth().writeStatus(w, hardened);
    m->jobs().writeStatus(w);
    m->lora().writeCounts(w);
    m->writeStatusMore(w);
    if (!m->onLora()) writeLastHang(w);   // what the loop was doing when the last boot ended in a watchdog reset (HangCrumb.h)
    m->updates().writeAttestation(w);
    return ST_OK;
  }

  // sub.start and sub.stop, on the subscriptions of the calling link (Streams.h): the stream table decides names, bounds and
  // the reply.
  static Status opSubStart(OpContext& c) {
    H* m = self(c);
    int started;
    const uint32_t now = millis();
    SubSet* set = m->currentSubs();
    const bool had_debug = set && set->s[SID_DEBUG].active;
    const Status st = subStart(c, set, m->streamsProduced(), now, &started, H::streamAllow, m, H::debugAllow);
    m->scheduleStream(started, now);
    if (st == ST_OK && set && !had_debug && set->s[SID_DEBUG].active) m->debugReplay();   // the history first (DEBUG.md)
    return st;
  }
  static Status opSubStop(OpContext& c) { return subStop(c, self(c)->currentSubs(), self(c)->streamsProduced()); }

  // Settings run as the caller's own CLI lines (design section 5): one store, and the CLI engine authorizes and audits each
  // line exactly as it would the same line from the same transport.
  static Status withConfig(OpContext& c, Status (*op)(OpContext&)) {
    ConfigHost host = self(c)->configHost();
    return runWith(c, &host, op);
  }
  static Status opSchema(OpContext& c) { return withConfig(c, opConfigSchema); }
  static Status opGet(OpContext& c) { return withConfig(c, opConfigGet); }
  static Status opApply(OpContext& c) { return withConfig(c, opConfigApply); }
  static Status opPosture(OpContext& c) {
    H* m = self(c);
    const uint8_t before = m->postureNow();
    const Status st = withConfig(c, opPostureSet);
    if (st == ST_OK && m->postureNow() != before) m->rebootSoon();   // what starts in each posture is decided at boot
    return st;
  }

  static Status opReportNow(OpContext& c) { return self(c)->standing().opNow(c, millis()); }
  static Status opStandingPut(OpContext& c) { return self(c)->standing().opPut(c, millis()); }
  static Status opStandingList(OpContext& c) { return self(c)->standing().opList(c); }
  static Status opStandingRemove(OpContext& c) { return self(c)->standing().opRemove(c); }
  static Status opReportList(OpContext& c) { return self(c)->standing().opReportList(c); }
  static Status opReportAck(OpContext& c) { return self(c)->standing().opReportAck(c); }

  // The stored set is an open read; the rotation statement in it names device_id, so only a caller the table lets read
  // gets it (AUTHORITY.md section 3.5: an untrusted link never learns device_id).
  static Status opDeployGet(OpContext& c) {
    H* m = self(c);
    const bool rotated = Cli::decide(m->callerContext(), Cli::C_READ).allow && rotation(m, nullptr);
    const Status st = m->auth().opGet(c, (rotated ? DeployAuth::ROTATION_MEMBER : 0) + (m->onLora() ? DeployAuth::LORA_RESERVE : 0));
    if (st == ST_OK && rotated) rotation(m, c.out);
    return st;
  }
  static Status opDeployProvision(OpContext& c) { return self(c)->auth().opProvision(c); }
  static Status opDeployUpdate(OpContext& c) { return self(c)->auth().opUpdate(c); }
  static Status opDeployReset(OpContext& c) { return self(c)->auth().opReset(c); }
  static Status opDeploySetUnlock(OpContext& c) { return self(c)->auth().opSetUnlock(c); }
  static Status opContinuityPut(OpContext& c) { return self(c)->auth().opContinuityPut(c); }
  static Status opContinuityExport(OpContext& c) { return self(c)->auth().opContinuityExport(c); }
  static Status opDeployUnlockChallenge(OpContext& c) { return self(c)->auth().opUnlockChallenge(c); }
  static Status opDeployUnlock(OpContext& c) { return self(c)->auth().opUnlock(c); }

  // The statement the old key signed before the swap (AUTHORITY.md section 11), {"statement":"<signed text>","sig":"<base64>"},
  // written as a member of the current object (w null: only whether there is one). False when there is none.
  static bool rotation(H* m, JsonWriter* w) {
    char text[256], sig[89];
    if (!m->readRotation(text, sizeof(text), sig, sizeof(sig))) return false;
    if (!w) return true;
    w->key("rotation");
    w->beginObject();
    w->key("statement"); w->str(text);
    w->key("sig"); w->str(sig);
    w->endObject();
    return true;
  }
  // identity.rotation: a plain read. The stored statement, or an empty result when the key was never rotated.
  static Status opIdentityRotation(OpContext& c) { rotation(self(c), c.out); return ST_OK; }
  // identity.rotate (AUTHORITY.md section 11). The result is signed with the key being retired (the transport does it from
  // the copy keepRetired() is given, then wipes it), so the manager that enrolled that key can verify the answer and learn
  // the new one from it.
  static Status opIdentityRotate(OpContext& c) {
    H* m = self(c);
    const Status st = m->auth().rotateGate(c);
    if (st != ST_OK) return st;
    if (!m->rotates()) { c.error = "unsupported"; return ST_FAILED; }
    char oldhex[65], newhex[65];
    hexText(oldhex, m->nodeKey(), 32);
    mesh::LocalIdentity* old = new (std::nothrow) mesh::LocalIdentity(*m->nodeIdentity());
    if (!old) { c.error = "no-memory"; return ST_BUSY; }
    const char* err = "failed";
    uint32_t job = 0;
    {
      int64_t j;
      if (c.doc && jsonGetInt(*c.doc, jsonFind(*c.doc, 0, "job_id"), 0, 0xFFFFFFFFLL, &j)) job = (uint32_t)j;
    }
    const int r = m->rotateKey(job, &err);
    if (r == 0) { wipe(old, sizeof(*old)); delete old; c.error = err; return ST_FAILED; }
    m->keepRetired(old);
    if (r == 2) { c.error = "contacts_not_dropped"; return ST_FAILED; }
    hexText(newhex, m->nodeKey(), 32);
    JsonWriter& w = *c.out;
    w.key("old_public_key"); w.str(oldhex);
    w.key("new_public_key"); w.str(newhex);
    w.key("removed"); w.beginArray();
    w.str("node_key");
    for (const char* const* p = m->rotationRemoves(); p && *p; p++) w.str(*p);
    w.endArray();
    w.key("kept"); w.beginArray();
    w.str("configuration"); w.str("record");
    if (m->rotationKeepsChannels()) w.str("channels");
    w.str("posture"); w.str("device_id");
    w.endArray();
    return ST_OK;
  }
  // identity.get: the node key and device id, with the device id's signature, as hello gives them (OPERATIONS.md 5.1).
  static Status opIdentityGet(OpContext& c) {
    H* m = self(c);
    JsonWriter& w = *c.out;
    char nk[65];
    hexText(nk, m->nodeKey(), 32);
    w.key("device_id"); w.str(m->deviceIdHex());
    w.key("node_key"); w.str(nk);
    return m->nodeIdentity() ? writeDeviceIdSig(c, *m->nodeIdentity(), m->deviceIdHex()) : ST_OK;
  }
  static Status opIdentityKeyExport(OpContext& c) {
    KeyExportHost h = self(c)->keyExportHost();
    return opKeyExport(c, h);
  }

  static void epochMember(OpContext& c, uint32_t t) { c.out->key("epoch"); if (t) c.out->unum(t); else c.out->null(); }
  // clock.get: wall-clock seconds; null while the clock is not set.
  static Status opClockGet(OpContext& c) { epochMember(c, self(c)->clockKnown()); return ST_OK; }
  // clock.set: {"epoch": n}, forward only; the answer is the clock after it.
  static Status opClockSet(OpContext& c) {
    int64_t t;
    if (c.req->args < 0 || !jsonGetInt(*c.doc, jsonFind(*c.doc, c.req->args, "epoch"), 1, 0xFFFFFFFFLL, &t)) return ST_INVALID;
    uint32_t now = 0;
    c.error = self(c)->clockForward((uint32_t)t, &now);
    if (c.error) return ST_FAILED;
    epochMember(c, now);
    return ST_OK;
  }
  // advert.send: {"flood": true} floods the self advert; without it, zero hop.
  static Status opAdvertSend(OpContext& c) {
    bool flood = false;
    const int tf = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "flood") : -1;
    if (tf >= 0 && !jsonGetBool(*c.doc, tf, &flood)) return ST_INVALID;
    c.error = self(c)->advertise(flood);
    if (c.error) return ST_FAILED;
    c.out->key("flood"); c.out->boolean(flood);
    return ST_OK;
  }
  // device.reboot: answered first, then the reboot (1.5 s, or the LoRa delay so that the answer goes out).
  static Status opDeviceReboot(OpContext& c) { self(c)->rebootSoon(); return ST_OK; }
  static Status opReset(OpContext& c) {
    ResetHost h = self(c)->resetHost();
    return opDeviceReset(c, h);
  }

  static Status opJobGet(OpContext& c) { return self(c)->jobs().opGet(c); }
  static Status opJobList(OpContext& c) { return self(c)->jobs().opList(c); }
  static Status opJobAck(OpContext& c) { return self(c)->jobs().opAck(c); }
  static Status opJobCancel(OpContext& c) { return self(c)->jobs().opCancel(c); }
  static Status opJobConfirm(OpContext& c) { return self(c)->jobs().opConfirm(c); }

  static Status opUpdManifest(OpContext& c) { return self(c)->updates().opManifest(c, millis()); }
#ifdef UPD_LORA
  static Status opUpdManifestPart(OpContext& c) { return self(c)->updates().opManifestPart(c, millis()); }
#endif
  static Status opUpdStatus(OpContext& c) { return self(c)->updates().opStatus(c); }
  static Status opUpdOffer(OpContext& c) { return self(c)->updates().opOffer(c, millis()); }
  static Status opUpdChunk(OpContext& c) { return self(c)->updates().opChunk(c, millis()); }
#ifdef UPD_FLOOR_RECOVER
  static Status opUpdFloorRecover(OpContext& c) { return self(c)->updates().opFloorRecover(c, self(c)->auditCaller()); }
#endif

  // The Companion's channel list is private data, as the inventory stream that carries the same entries (TELEMETRY.md): the
  // op runs at read, as sub.start does, so an enrolled device's plain-read rule still applies, and the private class is then
  // decided here, for the caller and for the link the answer goes out on. A server lists its one management slot.
  static Status readChannels(OpContext& c, Status (*op)(OpContext&)) {
    if (!self(c)->mayReadChannels()) { c.error = "private"; return ST_REFUSED; }
    ChannelHost host = self(c)->channelHost();
    return runWith(c, &host, op);
  }
  static Status opChanList(OpContext& c) { return readChannels(c, opChannelList); }
  static Status opChanGet(OpContext& c) { return readChannels(c, opChannelGet); }
  // A confirmed write to the channel table is told to the transport (the Companion then sends a fresh inventory, #826). Only
  // ST_OK counts: a refused or failed write leaves the table as it was.
  static Status channelWrite(OpContext& c, Status st) {
    if (st == ST_OK) self(c)->channelWritten();
    return st;
  }
  // A write to the management channel's own slot goes through the binding: confirm-or-revert for a remote caller.
  static Status opChanPut(OpContext& c) {
    MgmtHost h = self(c)->mgmtHost();
    return channelWrite(c, mgmtGuardChannel(c, h, opChannelPut, "channel.put"));
  }
  static Status opChanRemove(OpContext& c) {
    MgmtHost h = self(c)->mgmtHost();
    return channelWrite(c, mgmtGuardChannel(c, h, opChannelRemove, "channel.remove"));
  }
  static Status withMgmt(OpContext& c, Status (*op)(OpContext&)) {
    MgmtHost host = self(c)->mgmtHost();
    return runWith(c, &host, op);
  }
  static Status opManagementGet(OpContext& c) { return withMgmt(c, opMgmtGet); }
  static Status opManagementBind(OpContext& c) { return withMgmt(c, opMgmtBind); }
  // rotate may rename the slot, so it changes what the inventory lists; unbind does only when it removes the slot's channel.
  // bind records the binding and leaves the channel table as it was. A change that is later reverted schedules again (jobRevert).
  static Status opManagementRotate(OpContext& c) { return channelWrite(c, withMgmt(c, opMgmtRotate)); }
  static Status opManagementUnbind(OpContext& c) {
    bool remove = false;
    const int rt = c.req->args >= 0 ? jsonFind(*c.doc, c.req->args, "remove") : -1;
    if (rt >= 0) jsonGetBool(*c.doc, rt, &remove);
    const Status st = withMgmt(c, opMgmtUnbind);
    return remove ? channelWrite(c, st) : st;
  }

  static Status opAudit(OpContext& c) { return opAuditList(c, H::streamAllow, self(c)); }
  static Status opDebug(OpContext& c) { return opDebugList(c, H::debugAllow(self(c), Cli::C_POSTURE)); }
#ifdef ENABLE_WIFI_INTERFACE
  static Status opWifiScanW(OpContext& c) { return opWifiScan(c, H::debugAllow(self(c), Cli::C_PRIVATE)); }
#endif
  static Status opCli(OpContext& c) { return self(c)->cliRunOp(c); }
  static Status opRfRequest(OpContext& c) { return self(c)->rfRequest(c); }
#if defined(ENABLE_WIFI_INTERFACE) || defined(ENABLE_MQTT)
  static Status opNetClear(OpContext& c) {
    NetProfileHost h = self(c)->netHost();
    return opNetProfileClear(c, h);
  }
  static Status opNetRestarts(OpContext& c) {
    NetProfileHost h = self(c)->netHost();
    return opNetRestart(c, h);
  }
#endif
#ifdef ENABLE_MQTT
  static Status opNetAnchor(OpContext& c) {
    NetProfileHost h = self(c)->netHost();
    return opMqttAnchor(c, h);
  }
#endif

  // The operation's class is the least it needs; each config key is decided again by its own CLI line (IfaceConfig). hello
  // offers the operations in this order, after its streams. hello stays the first entry.
  static const OpEntry* table(size_t* n) {
    static const OpEntry OPS[] = {
      {"hello", opHello, PRIV_READ, false},
      {"status.get", opStatus, PRIV_READ, false},
      {"config.schema", opSchema, PRIV_READ, false},
      {"config.get", opGet, PRIV_READ, false},
      {"config.apply", opApply, PRIV_WRITE, true},
      {"sub.start", opSubStart, PRIV_READ, false},
      {"sub.stop", opSubStop, PRIV_READ, false},
      {"posture.set", opPosture, PRIV_WRITE, true},
      {"rf.request", opRfRequest, PRIV_WRITE, false, OFFER_IF_RF},   // the target verifies the message: the relay adds no authority
      {"report.now", opReportNow, PRIV_WRITE, false},
      {"standing.put", opStandingPut, PRIV_WRITE, true},
      {"standing.list", opStandingList, PRIV_READ, false},
      {"standing.remove", opStandingRemove, PRIV_WRITE, true},
      {"report.list", opReportList, PRIV_READ, false},
      {"report.ack", opReportAck, PRIV_WRITE, false},
      {"deployment.get", opDeployGet, PRIV_READ, false},
      {"deployment.provision", opDeployProvision, PRIV_WRITE, true},
      {"deployment.authority_update", opDeployUpdate, PRIV_WRITE, true},
      {"deployment.reset", opDeployReset, PRIV_WRITE, true},
      {"deployment.set_unlock", opDeploySetUnlock, PRIV_WRITE, true},
      {"deployment.continuity.put", opContinuityPut, PRIV_WRITE, true, OFFER_IF_CONTINUITY},
      {"deployment.continuity.export", opContinuityExport, PRIV_READ, false, OFFER_IF_CONTINUITY},   // never cached: the handler checks the caller
      // The handshake is never cached: a stored "unlocked" must not answer a request after the unlock has lapsed.
      {"deployment.unlock_challenge", opDeployUnlockChallenge, PRIV_WRITE, false},
      {"deployment.unlock", opDeployUnlock, PRIV_WRITE, false},
      {"identity.rotate", opIdentityRotate, PRIV_WRITE, false},   // never answered from the cache: it must run once
      {"identity.rotation", opIdentityRotation, PRIV_READ, false},
      {"identity.get", opIdentityGet, PRIV_READ, false},
      {"clock.get", opClockGet, PRIV_READ, false},
      {"clock.set", opClockSet, PRIV_WRITE, true},
      {"advert.send", opAdvertSend, PRIV_WRITE, true},
      {"device.reboot", opDeviceReboot, PRIV_REBOOT, true},
      {"device.reset", opReset, PRIV_DESTRUCTIVE, true},
      // The handler decides who may have it (KeyExportOps.h), so it is never answered from the cache.
      {"identity.key.export", opIdentityKeyExport, PRIV_READ, false},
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
      // The native channel table (on a server, the management channel's one slot); the secret is written, never read
      // (OPERATIONS.md section 5.1).
      {"channel.list", opChanList, PRIV_READ, false},
      {"channel.get", opChanGet, PRIV_READ, false},
      {"channel.put", opChanPut, PRIV_WRITE, true},
      {"channel.remove", opChanRemove, PRIV_WRITE, true},
      // The management channel binding (MANAGEMENT_CHANNEL.md); bind, rotate and unbind confirm-or-revert for a remote caller.
      {"mgmt.channel.get", opManagementGet, PRIV_READ, false},
      {"mgmt.channel.bind", opManagementBind, PRIV_WRITE, true},
      {"mgmt.channel.rotate", opManagementRotate, PRIV_WRITE, true},
      {"mgmt.channel.unbind", opManagementUnbind, PRIV_WRITE, true},
      // The posture class (the CLI's `get audit`, the logs stream) is checked in the handler, as for sub.start logs.
      {"audit.list", opAudit, PRIV_READ, false},
      {"debug.list", opDebug, PRIV_READ, false},   // a key to the device, on a link that may carry it: checked in the handler
#ifdef ENABLE_WIFI_INTERFACE
      {"diag.wifi.scan", opWifiScanW, PRIV_READ, false},   // as debug.list, with the private class (DEBUG.md section 1)
#endif
      // One console line, signed (CliRunOps.h): the handler refuses an unsigned caller, the line is decided by the table.
      {"cli.run", opCli, PRIV_WRITE, true},
#if defined(ENABLE_WIFI_INTERFACE) || defined(ENABLE_MQTT)
      {"net.profile.clear", opNetClear, PRIV_WRITE, true},
      {"net.restart", opNetRestarts, PRIV_REBOOT, true},   // the reboot class: it interrupts the links, as a reboot does (#800)
#endif
#ifdef ENABLE_MQTT
      {"mqtt.profile.anchor", opNetAnchor, PRIV_WRITE, true},
#endif
    };
    *n = sizeof(OPS) / sizeof(OPS[0]);
    return OPS;
  }
};

}  // namespace Iface
