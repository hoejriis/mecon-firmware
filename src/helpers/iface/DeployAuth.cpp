// The Deployment authority layer of the device interface (docs/contract/AUTHORITY.md), shared by the Companion and the
// Repeater and Room server console: the record and its sequence marks loaded at boot, signed requests checked and
// replay-protected before they run, the channel nonces, and the deployment operations. The checks themselves are the pure
// helpers in src/helpers/deployment/; this file is the glue to storage, the interface core and the CLI privilege table.
// Fail closed throughout: anything that cannot be decided is a refusal, and nothing here prints or returns a secret.
#include "DeployAuth.h"
#include <Arduino.h>
#include <helpers/CryptoRNG.h>
#include <helpers/DebugRing.h>
#include <helpers/Posture.h>
#include "Wipe.h"
#include <helpers/cli/CliCaller.h>
#include <helpers/deployment/DepHmac.h>
#include <helpers/deployment/DepContinuity.h>
#include <helpers/deployment/DepDelegates.h>
#include "DelegateSeal.h"
#include <Identity.h>
#include <helpers/updates/UpdB64.h>
#include "Provenance.h"
#include <helpers/deployment/DepMarker.h>
#include <helpers/deployment/DepProvision.h>
#include <helpers/deployment/DepReplay.h>
#include "DeviceId.h"
#include <new>
#include <stdlib.h>
#include <string.h>

// The operation a signed request's cached result is stored under. '#' is outside the operation-name charset, so a plain
// request can never name it: one reusing a signed key's text as its id gets a conflict, not the signed result.
static const char SIGNED_OP[] = "#signed";

namespace Iface {

namespace {

void hexTo(char* out, const uint8_t* b, size_t n) {
  static const char H[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) { out[2 * i] = H[b[i] >> 4]; out[2 * i + 1] = H[b[i] & 15]; }
  out[2 * n] = 0;
}

void base64Of(char* out, const uint8_t* in, size_t n) {   // standard alphabet with padding
  static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)in[i] << 16;
    if (i + 1 < n) v |= (uint32_t)in[i + 1] << 8;
    if (i + 2 < n) v |= in[i + 2];
    out[o++] = T[(v >> 18) & 63];
    out[o++] = T[(v >> 12) & 63];
    out[o++] = i + 1 < n ? T[(v >> 6) & 63] : '=';
    out[o++] = i + 2 < n ? T[v & 63] : '=';
  }
  out[o] = 0;
}

const size_t ROT_TEXT_MAX = 512;   // a rotation statement is about 250 bytes

// ---- field readers (all strict: a field that is present but wrong is a malformed request)

bool getHex(const JsonDoc& d, int obj, const char* key, uint8_t* out, size_t n) {
  char buf[2 * Dep::KEY_LEN + 1];
  int t = jsonFind(d, obj, key);
  return t >= 0 && 2 * n + 1 <= sizeof(buf) && jsonGetString(d, t, buf, 2 * n + 1, CS_ID, 2 * n) &&
         Dep::hexToBytes(buf, 2 * n, out, n);
}

bool getU32(const JsonDoc& d, int obj, const char* key, uint32_t* out) {
  int64_t v;
  int t = jsonFind(d, obj, key);
  if (t < 0 || !jsonGetInt(d, t, 0, 0xFFFFFFFFLL, &v)) return false;
  *out = (uint32_t)v;
  return true;
}

bool getSig(const JsonDoc& d, int obj, const char* key, uint8_t out[Dep::SIG_LEN]) {
  char b64[89];
  int t = jsonFind(d, obj, key);
  return t >= 0 && jsonGetString(d, t, b64, sizeof(b64), CS_ANY, 88) && Dep::base64ToSig(b64, 88, out);
}

// The id of a verified body, for an answer that must carry it.
void bodyId(const char* body, size_t len, char id[ID_MAX + 1]) {
  id[0] = 0;
  RequestDoc* d = new (std::nothrow) RequestDoc();
  if (!d) return;
  Request r;
  parseRequest(*d, body, len, r);
  if (r.has_id) { strncpy(id, r.id, ID_MAX); id[ID_MAX] = 0; }
  delete d;
}

}  // namespace

// Everything one deployment operation needs, on the heap for its duration (about 7 KB: the loop task's stack has 5 KB).
struct DeployAuth::DepWork {
  uint8_t frame[Dep::MAX_FRAME];         // the stored copy as read, then the frame being written
  Dep::Loaded cur;                       // the record as stored; set_text points into frame while it is unwritten
  Dep::Record out;                       // the record to commit
  Dep::AuthoritySet set;                 // its parsed set
  Dep::ProvisionPayload p;
  char name[2 * Dep::MAX_NAME + 2];
  char set_text[Dep::MAX_SET_TEXT + 1];
  size_t set_len;
  uint8_t set_sig[Dep::SIG_LEN];
  char* rot_pool;                        // n_rot texts of ROT_TEXT_MAX bytes, allocated only when rotations come
  uint8_t n_rot;
  Dep::Rotation rot[Dep::MAX_ROTATIONS];
  DepWork() { memset(this, 0, sizeof(*this)); }
  ~DepWork() { free(rot_pool); memset(frame, 0, sizeof(frame)); }   // the record holds the unlock secret
};

// ---- storage

// The current record's winning copy, read back from storage into w->cur (state LS_ABSENT with no record). False when the
// stored copy no longer reads as the one loaded: the caller refuses rather than act on a record it cannot see.
bool DeployAuth::readCurrent(DepWork* w) {
  w->cur.state = Dep::LS_ABSENT;
  if (_dep_ls != Dep::LS_OK || !_dep) return true;
  size_t len = 0;
  bool exists = false;
  if (!_env.store->read(_dep->slot, w->frame, sizeof(w->frame), &len, &exists, Dep::SF_RECORD) || !exists) return false;
  const char* text;
  uint32_t gen;
  if (!Dep::decodeRecord(w->frame, len, &w->cur.rec, &text, &gen) || gen != _dep->generation) return false;
  w->cur.state = Dep::LS_OK;
  w->cur.slot = _dep->slot;
  w->cur.generation = gen;
  w->cur.set_text = text;
  return true;
}

// Writes the marks in _dep->marks to the next marks slot.
bool DeployAuth::persistMarks() {
  if (!_dep) return false;
  Dep::LoadedMarks lm;
  memset(&lm, 0, sizeof(lm));
  lm.state = _dep->marks_slot >= 0 ? Dep::LS_OK : Dep::LS_CORRUPT;
  lm.slot = _dep->marks_slot;
  lm.generation = _dep->marks_generation;
  int slot;
  uint32_t gen;
  Dep::nextMarksWrite(lm, &slot, &gen);
  uint8_t buf[Dep::MARKS_FRAME];
  const size_t n = Dep::encodeMarks(_dep->marks, gen, buf, sizeof(buf));
  if (!n || !_env.store->write(slot, buf, n, Dep::SF_MARKS)) return false;
  _dep->marks_slot = slot;
  _dep->marks_generation = gen;
  _dep->marks_dirty = false;
  return true;
}

bool DeployAuth::issuerValid(const char* hex) const {
  if (_dep_ls != Dep::LS_OK || !_dep) return false;
  for (int m = 0; m < _dep->set.n_members; m++) {
    char h[17];
    for (int i = 0; i < 8; i++) snprintf(h + 2 * i, 3, "%02x", _dep->set.members[m].instance_id[i]);
    if (strcmp(h, hex) == 0) return true;
  }
  return false;
}

// The marks for a newly committed set, written after the record (AUTHORITY.md section 4): a member still present at its
// admission keeps its mark and a re-admitted one restarts at 0. With the marks lost, the load has already blocked everyone
// at the set's admissions, so "keeps its mark" stays blocked and a re-admission is what clears it.
bool DeployAuth::saveMarksFor(const Dep::AuthoritySet& set) {
  if (!_dep) return false;
  Dep::Marks next;
  const int blocked = Dep::reconcileMarks(&_dep->marks, set, &next);
  _dep->marks = next;
  _dep->blocked = blocked;
  _dep->marks_dirty = true;
  if (!persistMarks()) return false;
  _dep->marks_lost = false;
  return true;
}

// Marks that an earlier write failed to save: an ok to a resend must not say that they are kept when they are not.
bool DeployAuth::retryMarks() { return !_dep->marks_dirty || persistMarks(); }

// The record is in force, so the answer may not be one that says nothing ran (DEVICE_INTERFACE.md section 3).
Status DeployAuth::marksNotSaved(OpContext& c) {
  c.error = "marks";
  return ST_FAILED;
}

// busy only when nothing was written: a record that cannot be read back may still load at the next boot.
Status DeployAuth::recordNotSaved(OpContext& c, Commit cm) {
  c.error = "storage";
  return cm == Commit::NOT_WRITTEN ? ST_BUSY : ST_FAILED;
}

// Record first: the new record goes to the copy that does not hold the current one, and is read back. Only then does the
// in-memory state move. A write that succeeded and cannot be read back is UNREAD: the old record stays in force, but the
// new one may load at the next boot.
DeployAuth::Commit DeployAuth::commit(DepWork* w) {
  const bool first = _dep == nullptr;
  Dep::DepState* d = _dep;
  if (first) {
    d = new (std::nothrow) Dep::DepState();
    if (!d) return Commit::NOT_WRITTEN;
    memset(d, 0, sizeof(*d));
    d->marks_slot = -1;
  }
  int slot;
  uint32_t gen;
  Dep::nextWrite(w->cur, &slot, &gen);
  bool written = false, ok = false;
  const size_t n = Dep::encodeRecord(w->out, w->set_text, gen, w->frame, sizeof(w->frame));
  if (n && _env.store->write(slot, w->frame, n, Dep::SF_RECORD)) {
    written = true;
    size_t len = 0;
    bool exists = false;
    Dep::Record back;
    const char* text;
    uint32_t g;
    ok = _env.store->read(slot, w->frame, sizeof(w->frame), &len, &exists, Dep::SF_RECORD) && exists &&
         Dep::decodeRecord(w->frame, len, &back, &text, &g) && g == gen && back.set_len == w->out.set_len &&
         memcmp(text, w->set_text, back.set_len) == 0;
  }
  if (!ok) {
    if (first) delete d;
    return written ? Commit::UNREAD : Commit::NOT_WRITTEN;
  }
  // A secret that changed, appeared or went invalidates every challenge and unlock issued against the old one.
  if (first || d->state != Dep::LS_OK || d->rec.has_unlock != w->out.has_unlock ||
      memcmp(d->rec.unlock_secret, w->out.unlock_secret, Dep::UNLOCK_LEN) != 0)
    _secret_epoch++;
  d->state = Dep::LS_OK;
  d->has_salvage = false;
  d->slot = slot;
  d->generation = gen;
  d->other_damaged = false;
  d->rec = w->out;
  d->set = w->set;
  _dep = d;
  _dep_ls = Dep::LS_OK;
  syncCaller();
  return Commit::DONE;
}

// ---- boot

void DeployAuth::begin(const Env& env) {
  _env = env;
  if (_env.publish_caller) {
    Cli::serverCaller().on_format = [](void* u) { static_cast<DeployAuth*>(u)->onFactoryReset(); };
    Cli::serverCaller().on_format_user = this;
    Cli::serverCaller().has_secret = [](void* u) { return static_cast<DeployAuth*>(u)->hasUnlockSecret(); };
    Cli::serverCaller().has_secret_user = this;
  }
  load();
  if (continuityBuilt()) {   // only whether a key is there: the package is read when asked for
    uint8_t key[Dep::CONT_KEY];
    _cont_key_present = _env.cont_key->load(key, sizeof(key)) == sizeof(key);
    wipe(key, sizeof(key));
  }
  delegatesLoad();
}

// The two facts the servers' command handlers read (Cli::ServerCaller): kept equal to the state in memory.
void DeployAuth::syncCaller() {
  notifyRoles();   // every change of the record in memory passes here
  if (!_env.publish_caller) return;
  Cli::serverCaller().enrolled = _dep_ls != Dep::LS_ABSENT;
}

void DeployAuth::notifyRoles() {
  if (!_roles_cb) return;
  uint8_t t[BROKER_TIERS];
  memset(t, BROKER_TIER_NONE, sizeof(t));
  if (_dep_ls == Dep::LS_OK && _dep) {
    for (int i = 0; i < _dep->rec.n_roles; i++) {
      const Dep::BrokerRoleEntry& e = _dep->rec.roles[i];
      if (e.profile >= BROKER_TIERS) continue;
      t[e.profile] = e.role == Dep::ROLE_LOCAL ? 0 : e.role == Dep::ROLE_PRIMARY ? 1 : e.role == Dep::ROLE_SECONDARY ? 2
                                                                                                    : BROKER_TIER_NONE;
    }
  }
  _roles_cb(t, BROKER_TIERS, _roles_user);
}

void DeployAuth::load() {
  _secret_epoch++;   // whatever was unlocked or challenged belongs to the state that was just replaced
  loadInner();
  syncCaller();
}

void DeployAuth::loadInner() {
  _dep = nullptr;
  _dep_ls = Dep::LS_ABSENT;
  Dep::CopyStore* st = _env.store;
  // Whether anything exists at all, without reading it: an existing copy that cannot be read is corrupt, never absent.
  bool any = false;
  for (int slot = 0; slot < 2; slot++) {
    size_t len;
    bool exists = false;
    uint8_t probe;
    st->read(slot, &probe, 0, &len, &exists, Dep::SF_RECORD);
    any = any || exists;
  }
  if (!any) {
    // No copy of the record, but the provisioned marker says there was one: corrupt, never absent (section 4).
    _dep_ls = Dep::withMarker(Dep::LS_ABSENT, Dep::markerRead());
    return;
  }
  uint8_t* buf[2] = { static_cast<uint8_t*>(malloc(Dep::MAX_FRAME)), static_cast<uint8_t*>(malloc(Dep::MAX_FRAME)) };
  uint8_t* mbuf[2] = { static_cast<uint8_t*>(malloc(Dep::MARKS_FRAME)), static_cast<uint8_t*>(malloc(Dep::MARKS_FRAME)) };
  if (!buf[0] || !buf[1] || !mbuf[0] || !mbuf[1]) {
    _dep_ls = Dep::LS_CORRUPT;   // cannot check: never absent
  } else {
    Dep::Copy c[2];
    for (int slot = 0; slot < 2; slot++) {
      size_t len = 0;
      bool exists = false;
      const bool ok = st->read(slot, buf[slot], Dep::MAX_FRAME, &len, &exists, Dep::SF_RECORD);
      c[slot].data = exists ? buf[slot] : nullptr;
      c[slot].len = ok ? len : 0;
    }
    _dep_ls = Dep::depLoad(c[0], c[1], &_dep);
    if (_dep_ls == Dep::LS_OK) {
      Dep::Copy m[2];
      for (int slot = 0; slot < 2; slot++) {
        size_t len = 0;
        bool exists = false;
        const bool ok = st->read(slot, mbuf[slot], Dep::MARKS_FRAME, &len, &exists, Dep::SF_MARKS);
        m[slot].data = exists ? mbuf[slot] : nullptr;
        m[slot].len = ok ? len : 0;
      }
      Dep::depLoadMarks(_dep, m[0], m[1]);
      // Reconciled marks that differ from the stored ones are written back before any signed request is served; if the
      // write fails, the first signed request retries it and is answered busy until it succeeds.
      if (_dep->marks_dirty) persistMarks();
    }
  }
  for (uint8_t* p : buf) if (p) { memset(p, 0, Dep::MAX_FRAME); free(p); }   // the frames hold the unlock secret
  for (uint8_t* p : mbuf) free(p);
  // A record that loads but has no marker (provisioned before the marker existed, or the marker was lost) gets it back.
  if (_dep_ls == Dep::LS_OK && Dep::markerRead() == Dep::MK_ABSENT) Dep::markerSet();
}

// What the interface must decide before the privilege table (AUTHORITY.md sections 6 and 9).
DeployAuth::Pre DeployAuth::preAuthorize(const OpEntry& op, const char** deny) {
  *deny = nullptr;
  // Open to any caller that can reach the interface: the read of the stored set (it reveals nothing secret), and the
  // DAK-signed authority update (it carries its own proof; sections 6.2 and 6.3).
  if (strcmp(op.name, "deployment.get") == 0 || strcmp(op.name, "deployment.authority_update") == 0) return PRE_ALLOW;
  // The unlock handshake is for the unsigned cable, and its handlers decide the transport, the secret and the lockout.
  if (strcmp(op.name, "deployment.unlock_challenge") == 0 || strcmp(op.name, "deployment.unlock") == 0) return PRE_ALLOW;
  // The continuity export likewise: its handler takes the unsigned cable in Normal only (section 10a).
  if (strcmp(op.name, "deployment.continuity.export") == 0) return PRE_ALLOW;
  // A chunk of an update is authorised by its job's transfer token, which the handler checks, in place of the class
  // check: a member's signed offer opened the job, and whoever it gave the token may push (UPDATES.md sections 5 and 6).
  if (strcmp(op.name, "update.chunk") == 0) return PRE_ALLOW;
  // Once a device holds a record, a transport is not authority: an unsigned request may read, and nothing more. A first
  // or repeated provisioning is decided by its handler (it knows the transport and the stored record).
  // Likewise the reset, whose handler knows the record's state, the transport and the posture (section 11).
  // identity.rotate likewise: rotateGate() answers with the contract's code for each state. job.ack is of the read class
  // but releases a result, so it is not a plain read (section 7): unsigned, it would let any link discard what is owed.
  // A reboot goes to the table, which keeps it for the unsigned cable and paired BLE only (CliPolicy's decide()), and a
  // reset scope (device.reset) to the table too, which keeps the destructive class for the unsigned cable only.
  const bool plain_read = op.priv == PRIV_READ && strcmp(op.name, "job.ack") != 0;
  if (_dep_ls != Dep::LS_ABSENT && !_signed && !plain_read && op.priv != PRIV_REBOOT && op.priv != PRIV_DESTRUCTIVE && strcmp(op.name, "deployment.provision") != 0 &&
      strcmp(op.name, "deployment.reset") != 0 && strcmp(op.name, "identity.rotate") != 0) {
    *deny = _dep_ls == Dep::LS_OK ? "unauthenticated" : "deployment_record_corrupt";
    if (_dep) _dep->auth_rejections++;
    return PRE_DENY;
  }
  return PRE_TABLE;
}

void DeployAuth::writeStatus(JsonWriter& w, bool hardened) { Dep::depWriteStatus(w, _dep_ls, _dep, hardened); }

const char* DeployAuth::helloNonce(const char* link_nonce) const {
  if (_dep_ls == Dep::LS_ABSENT || !link_nonce || !link_nonce[0]) return nullptr;
  return link_nonce;
}

// ---- channel nonces

void DeployAuth::issueNonce(char slot[33]) {
  uint8_t b[16];
  memset(b, 0, sizeof(b));
  CryptoRNG rng;   // no fallback: a nonce from a weak source would be worse than none
  rng.random(b, sizeof(b));
  bool nonzero = false;
  for (uint8_t x : b) nonzero = nonzero || x != 0;
  if (!nonzero) { slot[0] = 0; return; }   // the RNG gave nothing: no nonce, so a sensitive request is refused
  hexTo(slot, b, sizeof(b));
  memset(b, 0, sizeof(b));
}

// ---- signed requests

bool DeployAuth::isWrapper(const char* m, size_t n) {
  static const char K[] = "\"mecon_auth\"";
  const size_t kl = sizeof(K) - 1;
  bool found = false;
  for (size_t i = 0; i + kl <= n && !found; i++) found = m[i] == '"' && memcmp(m + i, K, kl) == 0;
  if (!found) return false;
  RequestDoc* d = new (std::nothrow) RequestDoc();
  if (!d) return true;   // cannot tell: the signed path refuses it
  const bool w = jsonParse(*d, m, n) == J_OK && jsonFind(*d, 0, "mecon_auth") >= 0;
  delete d;
  return w;
}
// The verified body of a signed request, freed wiped: a config.apply carries passwords in clear.
// Whether a result as run() wrote it is a busy: {"v":1,"id":"...","status":"busy",...}. The status comes right after the id,
// within the first bytes; an id cannot hold a quote, so the match cannot come from inside it.
static bool answeredBusy(const char* out, size_t n) {
  static const char S[] = "\"status\":\"busy\"";
  const size_t lim = n < 96 ? n : 96;
  for (size_t i = 0; i + sizeof(S) - 1 <= lim; i++)
    if (memcmp(out + i, S, sizeof(S) - 1) == 0) return true;
  return false;
}

static void freeBody(char* body, size_t cap) {
  if (body) Iface::wipe(body, cap);
  free(body);
}


int DeployAuth::dispatchSigned(const Cli::Context& uctx, char nonce_slot[33], const char* msg, size_t len,
                               ResultCache* cache, RunFn run, void* run_user, char* out, size_t cap) {
  _verified = false;
  if (_dep_ls == Dep::LS_ABSENT) return writeResult(out, cap, "", ST_REFUSED, nullptr, "unauthenticated");
  if (_dep_ls != Dep::LS_OK || !_dep) {
    if (_dep) _dep->auth_rejections++;
    return writeResult(out, cap, "", ST_REFUSED, nullptr, "deployment_record_corrupt");
  }
  // The body is a string inside the wrapper, so it is never longer than the message. A small signed request on a V3 in a
  // transfer has no 4 KB to spare (#312).
  const size_t body_cap = (len < Dep::MAX_WRAPPED ? len : Dep::MAX_WRAPPED) + 1;
  char* body = static_cast<char*>(malloc(body_cap));
  if (!body) return writeResult(out, cap, "", ST_BUSY, nullptr, "no-memory");
  Dep::Verified v;
  memset(&v, 0, sizeof(v));
  const char* nonce = nonce_slot;
  const Dep::WrapErr e = Dep::verifyWrapped(msg, len, _dep->rec, _dep->set, _env.node_key, Dep::contractOpClass,
                                            nonce[0] ? nonce : nullptr, body, body_cap, &v);
  int n;
  if (e != Dep::WR_OK) {
    _dep->auth_rejections++;
    n = writeResult(out, cap, "", ST_REFUSED, nullptr, Dep::wrapErrCode(e));
    freeBody(body, body_cap);
    return n;
  }
  _verified = true;
  for (int i = 0; i < 8; i++) snprintf(_signing_issuer + 2 * i, 3, "%02x", _dep->set.members[v.member].instance_id[i]);
  _signing_member = v.member;
  strncpy(_answering.op, v.op, sizeof(_answering.op) - 1);   // the verified request: its result names it
  _answering.op[sizeof(_answering.op) - 1] = 0;
  _answering.has_job = v.has_job;
  _answering.job = v.job_id;
  char id[ID_MAX + 1];
  bodyId(v.body, v.body_len, id);
  char key[24];   // the result cache key of this request: '#' is outside the id charset, so no unsigned id can collide
  key[0] = 0;
  int marked = -1;          // the member whose mark this request raised, and the mark before it
  uint32_t mark_before = 0;

  if (v.cls == Dep::OPC_JOB || v.cls == Dep::OPC_SENSITIVE) {
    // Marks that could not be written back at boot, or after a set change, are retried before anything is accepted.
    if (_dep->marks_dirty && !persistMarks()) {
      n = writeResult(out, cap, id, ST_BUSY, nullptr, "storage");
      freeBody(body, body_cap);
      return n;
    }
    if (v.member < 0 || v.member >= _dep->marks.n ||
        memcmp(_dep->marks.m[v.member].instance_id, _dep->set.members[v.member].instance_id, Dep::ID_LEN) != 0) {
      n = writeResult(out, cap, id, ST_BUSY, nullptr, "marks");   // marks and set disagree: run nothing
      freeBody(body, body_cap);
      return n;
    }
    Dep::Watermark& wm = _dep->marks.m[v.member].wm;
    const Dep::ReplayVerdict rv = Dep::replayCheck(wm, v.job_id);
    key[0] = '#';
    hexTo(key + 1, _dep->set.members[v.member].instance_id, 6);
    hexTo(_answering.issuer, _dep->set.members[v.member].instance_id, 6);   // the job identity (OPERATIONS.md 3.1)
    {
      uint8_t j[4] = { (uint8_t)(v.job_id >> 24), (uint8_t)(v.job_id >> 16), (uint8_t)(v.job_id >> 8), (uint8_t)v.job_id };
      hexTo(key + 13, j, 4);
    }
    if (rv == Dep::RV_TOO_OLD) {
      _dep->auth_rejections++;
      // The mark, so a manager that lost its place continues above it without another request (AUTHORITY.md section 8).
      n = writeReplayRefusal(out, cap, id, wm.mark);
      freeBody(body, body_cap);
      return n;
    }
    if (rv == Dep::RV_DUPLICATE) {
      const char* data;
      size_t dl;
      if (cache && cache->find(key, SIGNED_OP, &data, &dl) == ResultCache::HIT && dl < cap) {
        memcpy(out, data, dl);
        out[dl] = 0;
        n = (int)dl;
      } else if (wm.mark == wm.reserved) {
        // At the reservation, as after every reboot, this may be a new id that never ran. replay tells the manager the
        // mark to continue above, and a retry of the same bytes reads it the same way: read the state.
        n = writeReplayRefusal(out, cap, id, wm.mark);
      } else {
        n = writeResult(out, cap, id, ST_FAILED, nullptr, "duplicate");   // it ran (or a cut lost it); read the state
      }
      freeBody(body, body_cap);
      return n;
    }
    // New: a reservation above it is persisted BEFORE the request runs, so a redelivery after a power cut cannot run it
    // twice. A write that fails runs nothing and leaves the mark where it was.
    const Dep::Watermark old = wm;
    if (Dep::markAccepted(&wm, v.job_id) && !persistMarks()) {
      wm = old;
      n = writeResult(out, cap, id, ST_BUSY, nullptr, "storage");
      freeBody(body, body_cap);
      return n;
    }
    marked = v.member;
    mark_before = old.mark;
  }

  // Run it as a normal v1.0 request for the signed principal on this transport (Context.remote follows the transport).
  const Cli::Context sctx(uctx.transport, Cli::A_SIGNED, uctx.posture, uctx.mgmt);
  _signed = true;
  if (_env.publish_caller) Cli::serverCaller().signed_line = true;
  n = run(run_user, sctx, v.body, v.body_len, out, cap);   // job ids guard replay; no id cache
  if (_env.publish_caller) Cli::serverCaller().signed_line = false;
  _signed = false;
  _signing_issuer[0] = 0;
  _signing_member = -1;
  // busy ran nothing (DEVICE_INTERFACE section 3): the id stays unused, so the same signed bytes run once the bound has
  // cleared, rather than read back this busy as a duplicate's stored result for good. The reservation stays where it is.
  const bool not_run = n > 0 && answeredBusy(out, (size_t)n);
  if (not_run && marked >= 0) _dep->marks.m[marked].wm.mark = mark_before;
  if (n > 0 && key[0] && cache && !not_run) cache->store(key, SIGNED_OP, out, (size_t)n);
  if (v.cls == Dep::OPC_SENSITIVE || v.cls == Dep::OPC_NONCE) issueNonce(nonce_slot);   // used once
  freeBody(body, body_cap);
  return n;
}

// ---- operations

namespace {

void hexOfId(char* out, const uint8_t id[Dep::ID_LEN]) { hexTo(out, id, Dep::ID_LEN); }

}  // namespace

// The fields of a stored Deployment (AUTHORITY.md section 6.3), shared by deployment.get and the read-back of a
// provisioning. Nothing secret: the unlock secret and the DAK-signed set's private side never exist here.
// bind_key: for a provisioning's read-back, this device's node key; the read-back then carries device_id and node_key,
// so the manager records the pair at the trusted moment of enrolment (AUTHORITY.md section 3.5). Null elsewhere.
// How far a deployment.get may run before its signature: the result limit (1,536 bytes), less the signature (99), the op and
// counters it adds (about 60) and the closing. The figure hello pages by.
static const size_t DEP_GET_ROOM = 1350;

static void writeFields(JsonWriter& w, const Dep::DepState& s, const Dep::Record& rec, const char* set_text, bool full,
                        const uint8_t* bind_key = nullptr, size_t reserve = 0) {
  char id[2 * Dep::ID_LEN + 1];
  hexOfId(id, rec.deployment_id);
  w.key("state"); w.str("provisioned");
  if (bind_key) {
    char key[2 * Dep::KEY_LEN + 1];
    static const char H[] = "0123456789abcdef";
    for (int i = 0; i < Dep::KEY_LEN; i++) { key[2 * i] = H[bind_key[i] >> 4]; key[2 * i + 1] = H[bind_key[i] & 15]; }
    key[2 * Dep::KEY_LEN] = 0;
    w.key("device_id"); w.str(Iface::deviceIdHex());
    w.key("node_key"); w.str(key);
  }
  w.key("deployment_id"); w.str(id);
  w.key("deployment_name"); w.str(rec.deployment_name);
  w.key("authority_epoch"); w.unum(rec.authority_epoch);
  w.key("authority_revision"); w.unum(rec.authority_revision);
  w.key("provision_revision"); w.unum(rec.provision_revision);
  w.key("fallback"); w.boolean(s.other_damaged);
  w.key("marks_fallback"); w.boolean(s.marks_fallback);
  if (full) {
    // A set can be longer than one result carries (the pages come later): then only its length is reported. What decides
    // is the room left, once the members, the roles and the signature are counted: a two-member set of real length,
    // judged alone, with a rotation statement behind it, made every read answer too-large-to-sign, marks included.
    size_t esc = rec.set_len;
    for (size_t i = 0; i < rec.set_len; i++) esc += (set_text[i] == '"' || set_text[i] == '\\') ? 1 : 0;
    const size_t after = 120                                   // authority_set_sig, with its key
                         + 20 + (size_t)s.set.n_members * 100  // {"instance_id":"<32>","admitted_revision":n,"mark":n}
                         + 20 + (size_t)rec.n_roles * 36;
    if (w.size() + 20 + esc + after + reserve <= DEP_GET_ROOM) {
      char sig[89];
      base64Of(sig, rec.set_sig, Dep::SIG_LEN);
      w.key("authority_set"); w.str(set_text, rec.set_len);
      w.key("authority_set_sig"); w.str(sig);
    } else {
      w.key("authority_set_len"); w.unum(rec.set_len);
    }
  }
  w.key("members"); w.beginArray();
  for (int i = 0; i < s.set.n_members && i < s.marks.n; i++) {
    hexOfId(id, s.set.members[i].instance_id);
    w.beginObject();
    w.key("instance_id"); w.str(id);
    w.key("admitted_revision"); w.unum(s.set.members[i].admitted_revision);
    w.key("mark"); w.unum(s.marks.m[i].wm.mark);   // MARK_BLOCKED (4294967295) until the member is re-admitted
    w.endObject();
  }
  w.endArray();
  // The broker roles the provisioning set (AUTHORITY.md 6.1): transport metadata the record keeps, read back so a manager
  // can see what it stored. Empty when the provisioning set none.
  w.key("broker_roles"); w.beginArray();
  static const char* const ROLE[] = {"primary", "secondary", "local"};
  for (int i = 0; i < rec.n_roles; i++) {
    if (rec.roles[i].role > Dep::ROLE_LOCAL) continue;
    w.beginObject();
    w.key("profile"); w.unum(rec.roles[i].profile);
    w.key("role"); w.str(ROLE[rec.roles[i].role]);
    w.endObject();
  }
  w.endArray();
}

Status DeployAuth::opGet(OpContext& c, size_t reserve) {
  JsonWriter& w = *c.out;
  if (_dep_ls == Dep::LS_ABSENT) { w.key("state"); w.str("none"); return ST_OK; }
  if (_dep_ls != Dep::LS_OK || !_dep) { w.key("state"); w.str("corrupt"); return ST_OK; }
  DepWork* k = new (std::nothrow) DepWork();
  if (!k) { c.error = "no-memory"; return ST_BUSY; }
  Status st = ST_OK;
  if (readCurrent(k)) {
    writeFields(w, *_dep, k->cur.rec, k->cur.set_text, true, nullptr, reserve + (continuityBuilt() ? 48 : 0));
    writeContinuity(w);
  }
  else { c.error = "storage"; st = ST_FAILED; }
  delete k;
  return st;
}

namespace {

// The `deployment` object of a provisioning into p. err is the contract code to refuse with; malformed is a request that
// is not one (invalid, nothing ran).
struct ProvParsed { const char* err; bool malformed; };

ProvParsed parseProvision(const JsonDoc& d, int args, Dep::ProvisionPayload* p,
                          char* name, size_t name_cap, char* set_text, size_t set_cap, size_t* set_len,
                          uint8_t set_sig[Dep::SIG_LEN]) {
  const int o = jsonFind(d, args, "deployment");
  if (!isObject(d, o)) return {nullptr, true};
  if (!getU32(d, o, "contract_version", &p->contract_version)) return {nullptr, true};
  if (!getHex(d, o, "deployment_id", p->deployment_id, Dep::ID_LEN)) return {nullptr, true};
  if (!getHex(d, o, "node_public_key", p->node_public_key, Dep::KEY_LEN)) return {nullptr, true};
  if (!getU32(d, o, "provision_revision", &p->provision_revision)) return {nullptr, true};
  if (!getHex(d, o, "dak", p->dak, Dep::KEY_LEN)) return {nullptr, true};
  if (!getU32(d, o, "authority_epoch", &p->authority_epoch)) return {nullptr, true};
  if (!getSig(d, o, "authority_set_sig", set_sig)) return {nullptr, true};
  memcpy(p->set_sig, set_sig, Dep::SIG_LEN);
  int t = jsonFind(d, o, "deployment_name");
  if (t < 0) return {nullptr, true};
  if (!jsonGetString(d, t, name, name_cap, CS_ANY, 0)) return {"bad_deployment_name", false};
  p->name = name;
  p->name_len = strlen(name);
  t = jsonFind(d, o, "authority_set");
  if (t < 0) return {nullptr, true};
  if (!jsonGetString(d, t, set_text, set_cap, CS_ANY, 1)) return {"bad_authority_set", false};
  *set_len = strlen(set_text);
  p->set_text = set_text;
  p->set_len = *set_len;
  p->n_rotations = 0;   // a provisioning carries none (contract section 6.1)
  t = jsonFind(d, o, "unlock_secret");
  if (t >= 0) {
    if (!getHex(d, o, "unlock_secret", p->unlock_secret, Dep::UNLOCK_LEN)) return {nullptr, true};
    p->has_unlock = true;
  }
  t = jsonFind(d, o, "broker_roles");
  if (t >= 0) {
    if (!isArray(d, t) || d.tok[t].size > Dep::MAX_ROLES) return {"bad_broker_roles", false};
    for (int i = 0; i < d.tok[t].size; i++) {
      const int e = jsonElem(d, t, i);
      char role[16];
      int64_t prof;
      const int tp = jsonFind(d, e, "profile"), tr = jsonFind(d, e, "role");
      if (!isObject(d, e) || tp < 0 || tr < 0 || !jsonGetInt(d, tp, 0, 255, &prof) ||
          !jsonGetString(d, tr, role, sizeof(role), CS_NAME, 1))
        return {"bad_broker_roles", false};
      p->roles[i].profile = (uint8_t)prof;
      if (strcmp(role, "primary") == 0) p->roles[i].role = Dep::ROLE_PRIMARY;
      else if (strcmp(role, "secondary") == 0) p->roles[i].role = Dep::ROLE_SECONDARY;
      else if (strcmp(role, "local") == 0) p->roles[i].role = Dep::ROLE_LOCAL;
      else return {"bad_broker_roles", false};
      p->n_roles = (uint8_t)(i + 1);
    }
  }
  return {nullptr, false};
}

bool noProfiles(void*, uint8_t) { return false; }   // a role with no MQTT profiles: a broker role names none

}  // namespace

// Whether the request being handled arrived over the USB cable (signed or not): the local unlock secret is accepted from
// nowhere else.
bool DeployAuth::viaCable() const { return _ctx.transport == Cli::T_USB && !_ctx.remote; }

// The debug ring hears of a provisioning from the cable or signed by a member. A request nobody vouches for is refused
// before anything is read, so it is no attempt, and it must not be able to fill the ring.
Status DeployAuth::opProvision(OpContext& c) {
  const bool attempt = _signed || (_ctx.transport == Cli::T_USB && _ctx.auth == Cli::A_CABLE);
  if (attempt) Debug::Rec(Debug::E_PROVISION_STARTED).boolean("first", _dep_ls == Dep::LS_ABSENT);
  bool duplicate = false;
  const Status st = provision(c, &duplicate);
  if (!attempt) return st;
  if (st == ST_OK) Debug::Rec(Debug::E_PROVISION_COMPLETED).boolean("duplicate", duplicate);
  else Debug::Rec(Debug::E_PROVISION_FAILED).str("why", c.error);
  return st;
}

Status DeployAuth::provision(OpContext& c, bool* duplicate) {
  JsonWriter& w = *c.out;
  if (_dep_ls == Dep::LS_CORRUPT) {   // never reopen a first provisioning over something that cannot be read
    if (_dep) _dep->auth_rejections++;
    c.error = "deployment_record_corrupt";
    return ST_REFUSED;
  }
  const bool has = _dep_ls == Dep::LS_OK;
  const Cli::Context& cx = _ctx;
  // Unsigned first provisioning: trust on first use, accepted only from the USB cable. BLE never counts, whatever its PIN:
  // the device cannot tell a PIN it drew for the session from one compiled into the image or chosen by the user.
  const bool present = cx.transport == Cli::T_USB && cx.auth == Cli::A_CABLE;
  if (!has && !_signed && !present) { c.error = "unauthenticated"; return ST_REFUSED; }
  // A first provisioning needs the provisioned marker, outside the file system (section 4). A platform with nowhere to keep
  // it cannot tell a device that was never provisioned from one whose files were lost, so it never provisions unsigned.
  if (!has && Dep::markerRead() == Dep::MK_UNSUPPORTED) { c.error = "unsupported"; return ST_REFUSED; }

  DepWork* k = new (std::nothrow) DepWork();
  if (!k) { c.error = "no-memory"; return ST_BUSY; }
  Status st = ST_REFUSED;
  const ProvParsed pp = parseProvision(*c.doc, c.req->args, &k->p, k->name, sizeof(k->name), k->set_text,
                                       sizeof(k->set_text), &k->set_len, k->set_sig);
  if (pp.malformed) { c.error = "bad-args"; st = ST_INVALID; goto done; }
  if (pp.err) { c.error = pp.err; goto done; }
  if (k->p.has_unlock && !viaCable()) { c.error = "usb_only"; goto done; }   // the secret is in the clear in the body
  if (!readCurrent(k)) { c.error = "storage"; st = ST_FAILED; goto done; }
  {
    Dep::ProvisionContext pc = { &k->cur, _env.node_key, _env.profile_exists ? _env.profile_exists : noProfiles, _env.user };
    const Dep::ProvErr pe = Dep::checkProvision(k->p, pc, &k->out, &k->set);
    if (has && !_signed) {
      // Held a record, so only a signed request changes it. An unsigned byte-identical resend gets the read-back; anything
      // else says nothing about why (no oracle for an unauthenticated caller).
      if (pe != Dep::P_DUPLICATE) {
        if (_dep) _dep->auth_rejections++;
        c.error = "unauthenticated";
        goto done;
      }
    }
    if (pe == Dep::P_DUPLICATE) {
      *duplicate = true;
      if (!retryMarks()) { st = marksNotSaved(c); goto done; }
      w.key("duplicate"); w.boolean(true);
      writeFields(w, *_dep, k->cur.rec, k->cur.set_text, false, _env.node_key);
      st = ST_OK;
      goto done;
    }
    if (pe != Dep::P_OK) {
      if (_dep) _dep->auth_rejections++;
      c.error = Dep::provErrCode(pe);
      goto done;
    }
    // Commit: the marker first on a first provisioning (a failure after it leaves the device reading as corrupt, which the
    // cable can reset; a failure before it must not leave a record with no marker), then the record, then its marks, then
    // the answer read back from storage.
    if (!has && !Dep::markerSet()) { c.error = "storage"; st = ST_BUSY; goto done; }
    const Commit cm = commit(k);
    if (cm != Commit::DONE) {
      // Nothing was written: back to a device with no Deployment (if this fails, it reads corrupt).
      if (!has && cm == Commit::NOT_WRITTEN) Dep::markerClear();
      st = recordNotSaved(c, cm);
      goto done;
    }
    if (!saveMarksFor(k->set)) { st = marksNotSaved(c); goto done; }
    if (!readCurrent(k)) { c.error = "storage"; st = ST_FAILED; goto done; }
    writeFields(w, *_dep, k->cur.rec, k->cur.set_text, false, _env.node_key);
    st = ST_OK;
  }
done:
  delete k;
  return st;
}

Status DeployAuth::opUpdate(OpContext& c) {
  JsonWriter& w = *c.out;
  if (_dep_ls == Dep::LS_CORRUPT) {
    if (_dep) _dep->auth_rejections++;
    c.error = "deployment_record_corrupt";
    return ST_REFUSED;
  }
  if (_dep_ls != Dep::LS_OK) { c.error = "untrusted_authority_key"; return ST_REFUSED; }   // nothing pinned to verify against
  if (_have_update && (uint32_t)(millis() - _last_update_ms) < 1000) {   // flash wear
    c.error = "rate-limited";
    return ST_BUSY;
  }
  DepWork* k = new (std::nothrow) DepWork();
  if (!k) { c.error = "no-memory"; return ST_BUSY; }
  Status st = ST_REFUSED;
  const JsonDoc& d = *c.doc;
  const int a = c.req->args;
  int t;
  if (!isObject(d, a)) { c.error = "bad-args"; st = ST_INVALID; goto done; }
  t = jsonFind(d, a, "authority_set");
  if (t < 0 || !getSig(d, a, "authority_set_sig", k->set_sig)) { c.error = "bad-args"; st = ST_INVALID; goto done; }
  if (!jsonGetString(d, t, k->set_text, sizeof(k->set_text), CS_ANY, 1)) { c.error = "bad_authority_set"; goto done; }
  k->set_len = strlen(k->set_text);
  t = jsonFind(d, a, "rotations");
  if (t >= 0) {
    if (!isArray(d, t) || d.tok[t].size > Dep::MAX_ROTATIONS) { c.error = "untrusted_authority_key"; goto done; }
    const int n = d.tok[t].size;
    if (n > 0) {
      k->rot_pool = static_cast<char*>(malloc((size_t)n * ROT_TEXT_MAX));
      if (!k->rot_pool) { c.error = "no-memory"; st = ST_BUSY; goto done; }
    }
    for (int i = 0; i < n; i++) {
      const int e = jsonElem(d, t, i);
      char* text = k->rot_pool + (size_t)i * ROT_TEXT_MAX;
      const int tt = jsonFind(d, e, "rotation");
      if (!isObject(d, e) || tt < 0 || !jsonGetString(d, tt, text, ROT_TEXT_MAX, CS_ANY, 1) ||
          !getSig(d, e, "sig", k->rot[i].sig)) {
        c.error = "untrusted_authority_key";   // a chain that cannot be read is a chain that does not verify
        goto done;
      }
      k->rot[i].text = text;
      k->rot[i].len = strlen(text);
      k->n_rot = (uint8_t)(i + 1);
    }
  }
  if (!readCurrent(k)) { c.error = "storage"; st = ST_FAILED; goto done; }
  {
    const Dep::ProvErr pe = Dep::checkAuthorityUpdate(k->cur, k->rot, k->n_rot, k->set_text, k->set_len, k->set_sig,
                                                      &k->out, &k->set);
    if (pe == Dep::P_DUPLICATE) {
      if (!retryMarks()) { st = marksNotSaved(c); goto done; }
      w.key("duplicate"); w.boolean(true);
      writeFields(w, *_dep, k->cur.rec, k->cur.set_text, false);
      st = ST_OK;
      goto done;
    }
    if (pe != Dep::P_OK) {
      _dep->auth_rejections++;
      c.error = Dep::provErrCode(pe);
      goto done;
    }
    const Commit cm = commit(k);
    if (cm != Commit::DONE) { st = recordNotSaved(c, cm); goto done; }
    _last_update_ms = millis();
    _have_update = true;
    if (!saveMarksFor(k->set)) { st = marksNotSaved(c); goto done; }
    if (!readCurrent(k)) { c.error = "storage"; st = ST_FAILED; goto done; }
    writeFields(w, *_dep, k->cur.rec, k->cur.set_text, false);
    st = ST_OK;
  }
done:
  delete k;
  return st;
}

// ---- local unlock (AUTHORITY.md section 10)

// The secret the cable's challenge is answered with: the record's, or for a record that is corrupt only because its stored
// set no longer verifies, the one its CRC-intact frame still carries. Null when there is none: fail closed.
const uint8_t* DeployAuth::unlockSecret() const {
  if (!_dep) return nullptr;
  if (_dep_ls == Dep::LS_OK) return _dep->rec.has_unlock ? _dep->rec.unlock_secret : nullptr;
  if (_dep_ls == Dep::LS_CORRUPT && _dep->state == Dep::LS_CORRUPT && _dep->has_salvage) return _dep->salvage;
  return nullptr;
}

bool DeployAuth::unlocked(const LinkUnlock* l) const {
  if (!l || !l->unlocked || _dep_ls == Dep::LS_ABSENT || l->unlocked_epoch != _secret_epoch) return false;
  return (uint32_t)(millis() - l->unlocked_ms) < UNLOCK_MS;
}

void DeployAuth::stampContext(Cli::Context& c, const LinkUnlock* l) const {
  c.unlocked = c.transport == Cli::T_USB && c.auth == Cli::A_CABLE && !c.remote && unlocked(l);
}

bool DeployAuth::lockedOut() {
  if (_locked && (uint32_t)(millis() - _locked_ms) >= LOCKOUT_MS) { _locked = false; _fails = 0; }
  return _locked;
}

// One audit entry per attempt, whatever its outcome; never the response, the challenge or the secret.
void DeployAuth::auditUnlock(uint8_t event) {
  const uint32_t now = _env.now_s ? _env.now_s(_env.user) : millis() / 1000;
  Posture::audit().add(now, event, Cli::auditCaller(Cli::principalOf(_ctx)), Posture::W_UNLOCK);
}

// What stops the handshake before it starts, as an error code; null when it may go on. Only the unsigned cable link may
// try (a signed request, a paired phone, the broker and the radio never), and only while a secret exists and the device
// is not in its lockout.
const char* DeployAuth::unlockGate() {
  const bool cable = !_signed && _link && _ctx.transport == Cli::T_USB && _ctx.auth == Cli::A_CABLE && !_ctx.remote &&
                     Cli::principalOf(_ctx) == Cli::P_CABLE;
  if (!cable) return "usb_only";
  if (!unlockSecret()) return "no_unlock_secret";
  if (lockedOut()) return "locked_out";
  return nullptr;
}

Status DeployAuth::opUnlockChallenge(OpContext& c) {
  const char* why = unlockGate();
  if (why) { auditUnlock(Posture::EV_REFUSED); c.error = why; return ST_REFUSED; }
  LinkUnlock& l = *_link;
  uint8_t b[32];
  memset(b, 0, sizeof(b));
  CryptoRNG rng;   // no fallback: a predictable challenge would be worse than none
  rng.random(b, sizeof(b));
  bool nonzero = false;
  for (uint8_t x : b) nonzero = nonzero || x != 0;
  if (!nonzero) { auditUnlock(Posture::EV_REFUSED); c.error = "rng"; return ST_BUSY; }
  memcpy(l.challenge, b, sizeof(b));   // one outstanding challenge per link: a new one replaces the old
  memset(b, 0, sizeof(b));
  l.have_challenge = true;
  l.challenge_ms = millis();
  l.challenge_epoch = _secret_epoch;
  char hex[2 * 32 + 1];
  hexTo(hex, l.challenge, sizeof(l.challenge));
  JsonWriter& w = *c.out;
  w.key("challenge"); w.str(hex);
  w.key("expires_in_s"); w.unum(CHALLENGE_MS / 1000);
  return ST_OK;
}

Status DeployAuth::opUnlock(OpContext& c) {
  const char* why = unlockGate();
  if (why) { auditUnlock(Posture::EV_REFUSED); c.error = why; return ST_REFUSED; }
  LinkUnlock& l = *_link;
  const uint8_t* secret = unlockSecret();   // non-null: the gate checked
  uint8_t resp[Dep::HMAC_LEN];
  memset(resp, 0, sizeof(resp));
  const bool parsed = isObject(*c.doc, c.req->args) && getHex(*c.doc, c.req->args, "response", resp, sizeof(resp));
  const bool fresh = l.have_challenge && l.challenge_epoch == _secret_epoch &&
                     (uint32_t)(millis() - l.challenge_ms) < CHALLENGE_MS;
  uint8_t expect[Dep::HMAC_LEN];
  Dep::hmacSha256(secret, Dep::UNLOCK_LEN, l.challenge, sizeof(l.challenge), expect);   // always computed: no early out
  const bool match = Dep::constTimeEqual(expect, resp, sizeof(expect));
  memset(expect, 0, sizeof(expect));
  memset(resp, 0, sizeof(resp));
  // A challenge answers one attempt, right or wrong: it is gone before the verdict.
  memset(l.challenge, 0, sizeof(l.challenge)); l.have_challenge = false;
  if (parsed && fresh && match) {
    l.unlocked = true;
    l.unlocked_ms = millis();
    l.unlocked_epoch = _secret_epoch;
    _fails = 0;
    auditUnlock(Posture::EV_UNLOCK);
    JsonWriter& w = *c.out;
    w.key("unlocked"); w.boolean(true);
    w.key("expires_in_s"); w.unum(UNLOCK_MS / 1000);
    return ST_OK;
  }
  l.unlocked = false;   // a failed attempt does not leave an older unlock standing
  if (++_fails >= MAX_FAILURES) { _locked = true; _locked_ms = millis(); }
  auditUnlock(Posture::EV_LOGIN_FAILED);
  c.error = !parsed ? "bad-args" : !fresh ? "no_challenge" : "bad_response";
  return ST_REFUSED;
}

// deployment.set_unlock {"unlock_secret": <64 hex>}: signed only (sensitive, so it also carries the link's nonce). The
// record is rewritten with the new secret and everything else as it was; the reply says that it is set, never what.
Status DeployAuth::opSetUnlock(OpContext& c) {
  if (_dep_ls == Dep::LS_ABSENT) { c.error = "not_enrolled"; return ST_REFUSED; }
  if (!_signed) {
    if (_dep) _dep->auth_rejections++;
    c.error = _dep_ls == Dep::LS_OK ? "unauthenticated" : "deployment_record_corrupt";
    return ST_REFUSED;
  }
  if (_dep_ls != Dep::LS_OK || !_dep) { c.error = "deployment_record_corrupt"; return ST_REFUSED; }
  // The secret travels in the clear inside the request body: only over the cable, never a broker, BLE, TCP or LoRa.
  if (!viaCable()) { c.error = "usb_only"; return ST_REFUSED; }
  uint8_t secret[Dep::UNLOCK_LEN];
  bool zero = true;
  if (!isObject(*c.doc, c.req->args) || !getHex(*c.doc, c.req->args, "unlock_secret", secret, sizeof(secret))) {
    c.error = "bad-args";
    return ST_INVALID;
  }
  for (uint8_t x : secret) zero = zero && x == 0;
  if (zero) { memset(secret, 0, sizeof(secret)); c.error = "bad-args"; return ST_INVALID; }   // not a secret
  DepWork* k = new (std::nothrow) DepWork();
  if (!k) { memset(secret, 0, sizeof(secret)); c.error = "no-memory"; return ST_BUSY; }
  Status st = ST_FAILED;
  if (!readCurrent(k)) { c.error = "storage"; goto done; }
  k->out = k->cur.rec;
  k->out.has_unlock = true;
  memcpy(k->out.unlock_secret, secret, sizeof(secret));
  memcpy(k->set_text, k->cur.set_text, k->out.set_len);   // commit() reuses the frame the text points into
  k->set_text[k->out.set_len] = 0;
  k->set = _dep->set;
  {
    const Commit cm = commit(k);
    if (cm != Commit::DONE) { st = recordNotSaved(c, cm); goto done; }
  }
  c.out->key("unlock"); c.out->str("set");
  st = ST_OK;
done:
  memset(secret, 0, sizeof(secret));
  delete k;
  return st;
}

// identity.rotate may run only for a member's signature, and only while the record is readable: a device that cannot tell
// who its managers are does not get a new owner's key (section 11).
Status DeployAuth::rotateGate(OpContext& c) {
  if (_dep_ls == Dep::LS_ABSENT) { c.error = "not_enrolled"; return ST_REFUSED; }
  if (_dep_ls != Dep::LS_OK || !_dep) { if (_dep) _dep->auth_rejections++; c.error = "deployment_record_corrupt"; return ST_REFUSED; }
  if (!_signed) { _dep->auth_rejections++; c.error = "unauthenticated"; return ST_REFUSED; }
  return ST_OK;
}

// ---- unenrolment: reset, factory reset, and the rescue console's rebuild

namespace {

// Whether any copy of one of the two files exists, without reading it.
bool anyCopy(Dep::CopyStore* st, Dep::StoreFile which) {
  for (int slot = 0; slot < 2; slot++) {
    size_t len;
    bool exists = false;
    uint8_t probe;
    st->read(slot, &probe, 0, &len, &exists, which);
    if (exists) return true;
  }
  return false;
}

}  // namespace

// deployment.reset (AUTHORITY.md section 11): removes the record (older copy first), the marks, the local unlock secret and
// the provisioned marker; keeps the node key, device_id, configuration, contacts and channels. A healthy record: only
// signed, only over the USB cable, only in Normal. A corrupt record: the unsigned USB cable in Normal, and in Hardened the
// cable link that holds a local unlock (section 10). A healthy record in Hardened is not reset by an unlock alone: section
// 11 names a signature for it, and the stricter reading stands.
Status DeployAuth::opReset(OpContext& c) {
  JsonWriter& w = *c.out;
  const Cli::Context& cx = _ctx;
  if (_dep_ls == Dep::LS_ABSENT) { c.error = "not_enrolled"; return ST_REFUSED; }
  const bool corrupt = _dep_ls != Dep::LS_OK;
  const bool usb = cx.transport == Cli::T_USB;
  if (!corrupt) {
    if (!_signed) { if (_dep) _dep->auth_rejections++; c.error = "unauthenticated"; return ST_REFUSED; }
    if (!usb) { _dep->auth_rejections++; c.error = "usb_only"; return ST_REFUSED; }
  } else if (_signed || !usb || cx.auth != Cli::A_CABLE) {
    if (_dep) _dep->auth_rejections++;
    c.error = "deployment_record_corrupt";
    return ST_REFUSED;
  }
  if (Posture::isHardened(cx.posture) && !(corrupt && Cli::unlockManagement(cx))) {
    if (_dep) _dep->auth_rejections++;
    c.error = corrupt ? "unlock_required" : "hardened";
    return ST_REFUSED;
  }
  Dep::CopyStore* st = _env.store;
  const int rec_slot = _dep ? _dep->slot : -1;
  const int marks_slot = _dep ? _dep->marks_slot : -1;
  const bool had_record = anyCopy(st, Dep::SF_RECORD);
  const bool had_marks = anyCopy(st, Dep::SF_MARKS);
  const bool had_unlock = _dep && _dep_ls == Dep::LS_OK && _dep->rec.has_unlock;
  const bool had_marker = Dep::markerRead() == Dep::MK_PRESENT;
  const bool had_continuity = _cont_key_present;
  const bool had_delegates = _dlg_key_present;
  // The record first, the older copy first within it; the marker last, so a step that fails leaves the device reading as
  // enrolled or corrupt, never as a device with no Deployment while part of it remains.
  const bool ok = st->removeBoth(rec_slot, Dep::SF_RECORD) &&
                  st->removeBoth(marks_slot, Dep::SF_MARKS) && Dep::markerClear();
  if (ok) continuityDestroy();   // a package belongs to the Deployment it was made for
  if (ok) delegatesDestroy();    // and so do the delegated identities
  if (_dep) Dep::depFree(_dep);
  load();   // the state in memory is what is now stored
  if (!ok) { c.error = "storage"; return ST_FAILED; }
  w.key("state"); w.str("none");
  w.key("removed"); w.beginArray();
  if (had_record) w.str("record");
  if (had_marks) w.str("marks");
  if (had_unlock) w.str("unlock_secret");
  if (had_marker) w.str("marker");
  if (had_continuity) w.str("continuity");
  if (had_delegates) w.str("delegates");
  w.endArray();
  w.key("kept"); w.beginArray();
  w.str("node_key"); w.str("device_id"); w.str("configuration"); w.str("contacts"); w.str("channels");
  w.endArray();
  return ST_OK;
}

void DeployAuth::onFactoryReset() {
  delegatesDestroy();
  continuityDestroy();   // the format takes the files too; this holds where the key would outlive it
  Dep::markerClear();   // the format already takes it on ESP32 (NVS erase) and the sim; kept for a platform whose format does not
  _secret_epoch++;
  if (_dep) Dep::depFree(_dep);
  _dep = nullptr;
  _dep_ls = Dep::withMarker(Dep::LS_ABSENT, Dep::markerRead());   // a marker that would not clear reads as corrupt
  syncCaller();
}

// The four stored files and the marker, as the rescue console's rebuild must find them again.
struct DeployAuth::RecordSnapshot {
  uint8_t* data[4];   // record A, record B, marks A, marks B
  size_t len[4];
  bool exists[4];
  Dep::MarkerState marker;
  RecordSnapshot() { memset(this, 0, sizeof(*this)); }
  ~RecordSnapshot() {
    for (uint8_t* p : data) if (p) { memset(p, 0, Dep::MAX_FRAME); free(p); }   // the record holds the unlock secret
  }
};

static Dep::StoreFile whichOf(int i) { return i < 2 ? Dep::SF_RECORD : Dep::SF_MARKS; }
static size_t capOf(int i) { return i < 2 ? Dep::MAX_FRAME : Dep::MARKS_FRAME; }

DeployAuth::RecordSnapshot* DeployAuth::snapshotRecord() {
  RecordSnapshot* s = new (std::nothrow) RecordSnapshot();
  if (!s) return nullptr;
  s->marker = Dep::markerRead();
  for (int i = 0; i < 4; i++) {
    uint8_t* probe = static_cast<uint8_t*>(malloc(capOf(i)));
    if (!probe) { delete s; return nullptr; }
    size_t len = 0;
    bool exists = false;
    const bool ok = _env.store->read(i & 1, probe, capOf(i), &len, &exists, whichOf(i));
    if (exists && !ok) { memset(probe, 0, capOf(i)); free(probe); delete s; return nullptr; }   // exists, cannot be read
    if (!exists) { free(probe); continue; }
    s->data[i] = probe;
    s->len[i] = len;
    s->exists[i] = true;
  }
  return s;
}

bool DeployAuth::restoreMarker(const RecordSnapshot* s) {
  if (!s) return false;
  if (s->marker != Dep::MK_PRESENT || Dep::markerRead() == Dep::MK_PRESENT) return true;
  return Dep::markerSet();
}

bool DeployAuth::restoreRecord(RecordSnapshot* s) {
  if (!s) return false;
  bool ok = true;
  // The marker first: if a copy below fails to come back, the device then reads as corrupt, never as unenrolled.
  if (s->marker == Dep::MK_PRESENT && Dep::markerRead() != Dep::MK_PRESENT) ok = Dep::markerSet() && ok;
  uint8_t* now = static_cast<uint8_t*>(malloc(Dep::MAX_FRAME));
  if (!now) return false;
  for (int i = 0; i < 4; i++) {
    if (!s->exists[i]) continue;
    size_t len = 0;
    bool exists = false;
    const bool same = _env.store->read(i & 1, now, capOf(i), &len, &exists, whichOf(i)) && exists &&
                      len == s->len[i] && memcmp(now, s->data[i], len) == 0;
    if (same) continue;   // a rebuild that did not format leaves them as they were: no flash wear
    ok = _env.store->write(i & 1, s->data[i], s->len[i], whichOf(i)) && ok;
    ok = _env.store->read(i & 1, now, capOf(i), &len, &exists, whichOf(i)) && exists &&
         len == s->len[i] && memcmp(now, s->data[i], len) == 0 && ok;
  }
  memset(now, 0, Dep::MAX_FRAME);
  free(now);
  if (_dep) Dep::depFree(_dep);
  load();   // the state in memory is what is now stored
  return ok;
}

void DeployAuth::freeSnapshot(RecordSnapshot* s) { delete s; }

// ---- the continuity package (AUTHORITY section 10a; #118)

void DeployAuth::continuityDestroy() {
  if (!continuityBuilt()) return;
  _env.cont_key->discard();
  _env.cont_blob->discard();
  _cont_key_present = false;
}

void DeployAuth::continuityReconcile(bool hardened) {
  if (hardened && _cont_key_present) continuityDestroy();   // within one pass of entering Hardened, and at boot
}

bool DeployAuth::continuityRead(uint8_t* pkg, size_t cap, size_t* n, uint32_t* gen) {
  if (!continuityBuilt() || !_cont_key_present) return false;
  uint8_t key[Dep::CONT_KEY];
  uint8_t* sealed = static_cast<uint8_t*>(malloc(Dep::CONT_SEALED_MAX));
  bool ok = sealed && _env.cont_key->load(key, sizeof(key)) == sizeof(key);
  if (ok) {
    const size_t len = _env.cont_blob->load(sealed, Dep::CONT_SEALED_MAX);
    ok = len && Dep::contOpen(key, sealed, len, pkg, cap, n, gen);
  }
  wipe(key, sizeof(key));
  if (sealed) { wipe(sealed, Dep::CONT_SEALED_MAX); free(sealed); }
  return ok;
}

// deployment.get's "continuity": whether a package is held and its generation, never what it holds.
void DeployAuth::writeContinuity(JsonWriter& w) {
  if (!continuityBuilt()) return;
  uint8_t* pkg = static_cast<uint8_t*>(malloc(Dep::CONT_MAX));
  size_t n = 0;
  uint32_t gen = 0;
  const bool present = pkg && continuityRead(pkg, Dep::CONT_MAX, &n, &gen);
  if (pkg) { wipe(pkg, Dep::CONT_MAX); free(pkg); }
  w.key("continuity"); w.beginObject();
  w.key("present"); w.boolean(present);
  w.key("generation"); w.unum(present ? gen : 0);
  w.endObject();
}

// A member's signed package, in Normal: {"package": base64 of at most 768 bytes, "generation": above the one held}. The
// manager has already encrypted it under the user's passphrase; the device seals it again under its own key.
Status DeployAuth::opContinuityPut(OpContext& c) {
  if (!continuityBuilt()) { c.error = "not-on-this-device"; return ST_FAILED; }
  if (_dep_ls == Dep::LS_ABSENT) { c.error = "not_enrolled"; return ST_REFUSED; }
  if (!_signed) {
    if (_dep) _dep->auth_rejections++;
    c.error = _dep_ls == Dep::LS_OK ? "unauthenticated" : "deployment_record_corrupt";
    return ST_REFUSED;
  }
  if (_dep_ls != Dep::LS_OK || !_dep) { c.error = "deployment_record_corrupt"; return ST_REFUSED; }
  if (Posture::isHardened(_ctx.posture)) { c.error = "hardened"; return ST_REFUSED; }   // Hardened holds none
  const JsonDoc& d = *c.doc;
  const int tp = isObject(d, c.req->args) ? jsonFind(d, c.req->args, "package") : -1;
  const int tg = isObject(d, c.req->args) ? jsonFind(d, c.req->args, "generation") : -1;
  int64_t gen64 = 0;
  if (tp < 0 || tg < 0 || !jsonGetInt(d, tg, 1, 0xFFFFFFFFLL, &gen64)) { c.error = "bad-args"; return ST_INVALID; }
  char* b64 = static_cast<char*>(malloc(1028));
  uint8_t* pkg = static_cast<uint8_t*>(malloc(Dep::CONT_MAX));
  uint8_t* sealed = static_cast<uint8_t*>(malloc(Dep::CONT_SEALED_MAX));
  uint8_t key[Dep::CONT_KEY], nonce[Dep::CONT_NONCE];
  Status st = ST_FAILED;
  long n = -1;
  size_t old_n = 0, len = 0;
  uint32_t old_gen = 0;
  if (!b64 || !pkg || !sealed) { c.error = "no-memory"; st = ST_BUSY; goto done; }
  if (!jsonGetString(d, tp, b64, 1028, CS_ANY, 4) || (n = Upd::base64Decode(b64, strlen(b64), pkg, Dep::CONT_MAX)) <= 0) {
    c.error = "bad-args"; st = ST_INVALID; goto done;
  }
  // Generations only rise: a package once replaced cannot be put back, by replaying a signed request or otherwise.
  if (continuityRead(sealed, Dep::CONT_MAX, &old_n, &old_gen) && (uint32_t)gen64 <= old_gen) {
    c.error = "stale_generation"; st = ST_REFUSED; goto done;
  }
  if (_cont_key_present) {
    if (_env.cont_key->load(key, sizeof(key)) != sizeof(key)) { c.error = "storage"; goto done; }
  } else {
    CryptoRNG rng;   // no fallback: a predictable wrapping key would be worse than none
    rng.random(key, sizeof(key));
    bool nonzero = false;
    for (uint8_t x : key) nonzero = nonzero || x != 0;
    if (!nonzero) { c.error = "rng"; st = ST_BUSY; goto done; }
    if (!_env.cont_key->save(key, sizeof(key))) { c.error = "storage"; st = ST_BUSY; goto done; }
    _cont_key_present = true;
  }
  {
    CryptoRNG rng;
    rng.random(nonce, sizeof(nonce));
  }
  len = Dep::contSeal(key, nonce, (uint32_t)gen64, pkg, (size_t)n, sealed, Dep::CONT_SEALED_MAX);
  if (!len || !_env.cont_blob->save(sealed, len)) { c.error = "storage"; st = ST_BUSY; goto done; }
  c.out->key("continuity"); c.out->str("stored");
  c.out->key("generation"); c.out->unum((uint32_t)gen64);
  st = ST_OK;
done:
  wipe(key, sizeof(key));
  if (b64) { wipe(b64, 1028); free(b64); }
  if (pkg) { wipe(pkg, Dep::CONT_MAX); free(pkg); }
  if (sealed) { wipe(sealed, Dep::CONT_SEALED_MAX); free(sealed); }
  return st;
}

// The package as it was put, to the unsigned cable, in Normal: someone present with the device, who still needs the
// passphrase to read it (section 10a). Never over BLE, a broker, TCP or LoRa, and never cached.
Status DeployAuth::opContinuityExport(OpContext& c) {
  if (!continuityBuilt()) { c.error = "not-on-this-device"; return ST_FAILED; }
  const bool cable = !_signed && _ctx.transport == Cli::T_USB && _ctx.auth == Cli::A_CABLE && !_ctx.remote &&
                     Cli::principalOf(_ctx) == Cli::P_CABLE;
  if (!cable) { c.error = "usb_only"; return ST_REFUSED; }
  if (Posture::isHardened(_ctx.posture)) { c.error = "hardened"; return ST_REFUSED; }
  uint8_t* pkg = static_cast<uint8_t*>(malloc(Dep::CONT_MAX));
  char* b64 = static_cast<char*>(malloc(1028));
  size_t n = 0;
  uint32_t gen = 0;
  Status st = ST_FAILED;
  if (!pkg || !b64) { c.error = "no-memory"; st = ST_BUSY; }
  else if (!_cont_key_present) { c.error = "no_continuity"; st = ST_FAILED; }
  else if (!continuityRead(pkg, Dep::CONT_MAX, &n, &gen)) { c.error = "continuity_corrupt"; st = ST_FAILED; }
  else {
    base64Encode(b64, pkg, n);
    c.out->key("package"); c.out->str(b64);
    c.out->key("generation"); c.out->unum(gen);
    st = ST_OK;
  }
  if (pkg) { wipe(pkg, Dep::CONT_MAX); free(pkg); }
  if (b64) { wipe(b64, 1028); free(b64); }
  return st;
}

// ---- the delegated receive identities (AUTHORITY section 10b; Issue #552)

// The table at rest is one sealed file (Dep::dlgSeal) of records {slot, private key, public key} under a wrapping key the
// device makes itself and never exports. A key is never read back by any operation: list gives public keys only.

const mesh::LocalIdentity* DeployAuth::delegated(int n) const {
  for (int i = 0; i < DELEGATES_MAX; i++)
    if (_dlg[i] && n-- == 0) return _dlg[i];
  return nullptr;
}

int DeployAuth::delegatedChannel(int n) const {
  for (int i = 0; i < DELEGATES_MAX; i++)
    if (_dlg[i] && n-- == 0) return _dlg_ch[i];
  return -1;
}

bool DeployAuth::localChannel(int slot) const {
  for (int i = 0; i < DELEGATES_MAX; i++)
    if (_dlg[i] && _dlg_ch[i] == slot) return true;
  return false;
}

void DeployAuth::delegatesDestroy() {
  if (!delegatesBuilt()) return;
  _env.dlg_key->discard();
  _env.dlg_blob->discard();
  _dlg_key_present = false;
  for (int i = 0; i < DELEGATES_MAX; i++) {
    if (_dlg[i]) { wipe(_dlg[i], sizeof(mesh::LocalIdentity)); delete _dlg[i]; _dlg[i] = nullptr; }
    _dlg_ch[i] = -1;
  }
}

void DeployAuth::delegateReconcile(bool hardened) {
  if (hardened && _dlg_key_present) delegatesDestroy();   // within one pass of entering Hardened, and at boot
}

void DeployAuth::delegatesLoad() {
  if (!delegatesBuilt()) return;
  uint8_t key[Dep::DLG_KEY];
  _dlg_key_present = _env.dlg_key->load(key, sizeof(key)) == sizeof(key);
  if (_dlg_key_present) {
    uint8_t* sealed = static_cast<uint8_t*>(malloc(Dep::DLG_SEALED_MAX));
    uint8_t* plain = static_cast<uint8_t*>(malloc(Dep::DLG_PLAIN_MAX));
    size_t n = 0;
    if (sealed && plain) {
      const size_t len = _env.dlg_blob->load(sealed, Dep::DLG_SEALED_MAX);
      if (len && Dep::dlgOpen(key, sealed, len, plain, Dep::DLG_PLAIN_MAX, &n)) {
        for (size_t o = 0; o + Dep::DLG_REC <= n; o += Dep::DLG_REC) {
          const uint8_t slot = plain[o] & 3;   // the low two bits: the slot; the rest: the local channel slot plus one, 0 for none
          if (_dlg[slot]) continue;
          mesh::LocalIdentity* li = new (std::nothrow) mesh::LocalIdentity();
          if (!li) continue;
          li->readFrom(plain + o + 1, PRV_KEY_SIZE + PUB_KEY_SIZE);
          _dlg[slot] = li;
          _dlg_ch[slot] = (int8_t)((plain[o] >> 2) - 1);
        }
      }
    }
    if (sealed) { wipe(sealed, Dep::DLG_SEALED_MAX); free(sealed); }
    if (plain) { wipe(plain, Dep::DLG_PLAIN_MAX); free(plain); }
  }
  wipe(key, sizeof(key));
}

// Seals the table as it is in memory (the wrapping key is made at the first save, and goes with the last identity).
bool DeployAuth::delegatesSave() {
  int count = 0;
  for (int i = 0; i < DELEGATES_MAX; i++) if (_dlg[i]) count++;
  if (count == 0) {
    _env.dlg_key->discard();
    _env.dlg_blob->discard();
    _dlg_key_present = false;
    return true;
  }
  uint8_t key[Dep::DLG_KEY], nonce[Dep::DLG_NONCE];
  uint8_t* plain = static_cast<uint8_t*>(malloc(Dep::DLG_PLAIN_MAX));
  uint8_t* sealed = static_cast<uint8_t*>(malloc(Dep::DLG_SEALED_MAX));
  bool ok = plain && sealed;
  if (ok && _dlg_key_present) ok = _env.dlg_key->load(key, sizeof(key)) == sizeof(key);
  else if (ok) {
    CryptoRNG rng;   // no fallback: a predictable wrapping key would be worse than none
    rng.random(key, sizeof(key));
    bool nonzero = false;
    for (uint8_t x : key) nonzero = nonzero || x != 0;
    ok = nonzero && _env.dlg_key->save(key, sizeof(key));
    if (ok) _dlg_key_present = true;
  }
  if (ok) {
    size_t o = 0;
    for (int i = 0; i < DELEGATES_MAX; i++) {
      if (!_dlg[i]) continue;
      plain[o] = (uint8_t)(i | (_dlg_ch[i] + 1) << 2);
      _dlg[i]->writeTo(plain + o + 1, PRV_KEY_SIZE + PUB_KEY_SIZE);
      o += Dep::DLG_REC;
    }
    CryptoRNG rng;
    rng.random(nonce, sizeof(nonce));
    const size_t len = Dep::dlgSeal(key, nonce, plain, o, sealed, Dep::DLG_SEALED_MAX);
    ok = len && _env.dlg_blob->save(sealed, len);
  }
  wipe(key, sizeof(key));
  if (plain) { wipe(plain, Dep::DLG_PLAIN_MAX); free(plain); }
  if (sealed) { wipe(sealed, Dep::DLG_SEALED_MAX); free(sealed); }
  return ok;
}

namespace {
// The gate of the two writes: a verified signed request on a healthy record, in Normal.
bool delegateGate(bool built, Dep::LoadState ls, bool signed_, const Cli::Context& ctx, Dep::DepState* dep, const char** err) {
  if (!built) { *err = "not-on-this-device"; return false; }
  if (ls == Dep::LS_ABSENT) { *err = "not_enrolled"; return false; }
  if (!signed_) {
    if (dep) dep->auth_rejections++;
    *err = ls == Dep::LS_OK ? "unauthenticated" : "deployment_record_corrupt";
    return false;
  }
  if (ls != Dep::LS_OK || !dep) { *err = "deployment_record_corrupt"; return false; }
  if (Posture::isHardened(ctx.posture)) { *err = "hardened"; return false; }   // Hardened holds none
  return true;
}
}  // namespace

// identity.delegate.put {"slot": 0..3, "pub": 64 hex, "sealed": base64 of mecon-dl-v1 (112 bytes), "channel": 0..62 (optional)}.
// A put replaces the whole record: without "channel" the identity has no local channel. A sensitive operation:
// a member's signature, a job id and this link's channel nonce. The private key arrives only sealed to the node key.
Status DeployAuth::opDelegatePut(OpContext& c) {
  const char* err = nullptr;
  if (!delegateGate(delegatesBuilt(), _dep_ls, _signed, _ctx, _dep, &err)) {
    c.error = err;
    return strcmp(err, "not-on-this-device") == 0 ? ST_FAILED : ST_REFUSED;
  }
  const JsonDoc& d = *c.doc;
  const bool obj = isObject(d, c.req->args);
  const int ts = obj ? jsonFind(d, c.req->args, "slot") : -1;
  const int tp = obj ? jsonFind(d, c.req->args, "pub") : -1;
  const int tx = obj ? jsonFind(d, c.req->args, "sealed") : -1;
  int64_t slot = 0, chan = -1;
  const int tc = obj ? jsonFind(d, c.req->args, "channel") : -1;
  char pub_hex[2 * PUB_KEY_SIZE + 1], b64[4 * ((Iface::Dl::SEALED + 2) / 3) + 1];
  uint8_t pub[PUB_KEY_SIZE], sealed[Iface::Dl::SEALED + 1], shared[32], k[32], prv[PRV_KEY_SIZE];
  if (ts < 0 || tp < 0 || tx < 0 || !jsonGetInt(d, ts, 0, DELEGATES_MAX - 1, &slot) ||
      !jsonGetString(d, tp, pub_hex, sizeof(pub_hex), CS_ANY, 2 * PUB_KEY_SIZE) || strlen(pub_hex) != 2 * PUB_KEY_SIZE ||
      !mesh::Utils::fromHex(pub, PUB_KEY_SIZE, pub_hex) ||
      !jsonGetString(d, tx, b64, sizeof(b64), CS_ANY, 4) ||
      Upd::base64Decode(b64, strlen(b64), sealed, sizeof(sealed)) != (long)Iface::Dl::SEALED ||
      (tc >= 0 && !jsonGetInt(d, tc, 0, 62, &chan))) {
    c.error = "bad-args";
    return ST_INVALID;
  }
  // A reserved one-byte hash is never a destination, and the node's own key is not a delegate; the same key in two slots
  // would be tried twice for nothing.
  if (pub[0] == 0x00 || pub[0] == 0xFF) { c.error = "reserved_hash"; return ST_REFUSED; }
  if (memcmp(pub, _env.node_id->pub_key, PUB_KEY_SIZE) == 0) { c.error = "same_as_node"; return ST_REFUSED; }
  for (int i = 0; i < DELEGATES_MAX; i++)
    if (i != (int)slot && _dlg[i] && memcmp(_dlg[i]->pub_key, pub, PUB_KEY_SIZE) == 0) { c.error = "duplicate"; return ST_REFUSED; }
  Status st = ST_REFUSED;
  mesh::LocalIdentity* li = nullptr;
  _env.node_id->calcSharedSecret(shared, sealed);   // the ephemeral key is the first 32 bytes
  Iface::Dl::kdf(shared, _answering.job, (uint8_t)slot, sealed, pub, k);
  if (!Iface::Dl::open(k, sealed + Iface::Dl::EPH, prv)) { c.error = "seal_invalid"; goto done; }
  if (!mesh::LocalIdentity::validatePrivateKey(prv)) { c.error = "bad_key"; goto done; }
  li = new (std::nothrow) mesh::LocalIdentity();
  if (!li) { c.error = "no-memory"; st = ST_BUSY; goto done; }
  li->readFrom(prv, PRV_KEY_SIZE);   // the public key is derived, and must be the one named
  if (memcmp(li->pub_key, pub, PUB_KEY_SIZE) != 0) { c.error = "key_mismatch"; goto done; }
  {
    mesh::LocalIdentity* old = _dlg[slot];
    const int8_t old_ch = _dlg_ch[slot];
    _dlg[slot] = li;
    _dlg_ch[slot] = (int8_t)chan;
    if (!delegatesSave()) {
      _dlg[slot] = old;   // the table in memory stays what is stored
      _dlg_ch[slot] = old_ch;
      c.error = "storage";
      st = ST_BUSY;
      goto done;
    }
    li = nullptr;
    if (old) { wipe(old, sizeof(mesh::LocalIdentity)); delete old; }
  }
  c.out->key("delegate"); c.out->str("stored");
  c.out->key("slot"); c.out->num((int)slot);
  c.out->key("pub"); c.out->str(pub_hex);
  if (chan >= 0) { c.out->key("channel"); c.out->num((int)chan); }
  st = ST_OK;
done:
  if (li) { wipe(li, sizeof(mesh::LocalIdentity)); delete li; }
  wipe(shared, sizeof(shared));
  wipe(k, sizeof(k));
  wipe(prv, sizeof(prv));
  wipe(sealed, sizeof(sealed));
  return st;
}

// identity.delegate.delete {"slot": 0..3}: a member's signed request, in Normal. An empty slot is answered, not refused.
Status DeployAuth::opDelegateDelete(OpContext& c) {
  const char* err = nullptr;
  if (!delegateGate(delegatesBuilt(), _dep_ls, _signed, _ctx, _dep, &err)) {
    c.error = err;
    return strcmp(err, "not-on-this-device") == 0 ? ST_FAILED : ST_REFUSED;
  }
  const JsonDoc& d = *c.doc;
  const int ts = isObject(d, c.req->args) ? jsonFind(d, c.req->args, "slot") : -1;
  int64_t slot = 0;
  if (ts < 0 || !jsonGetInt(d, ts, 0, DELEGATES_MAX - 1, &slot)) { c.error = "bad-args"; return ST_INVALID; }
  const bool had = _dlg[slot] != nullptr;
  if (had) {
    mesh::LocalIdentity* old = _dlg[slot];
    const int8_t old_ch = _dlg_ch[slot];
    _dlg[slot] = nullptr;
    _dlg_ch[slot] = -1;
    if (!delegatesSave()) { _dlg[slot] = old; _dlg_ch[slot] = old_ch; c.error = "storage"; return ST_BUSY; }
    wipe(old, sizeof(mesh::LocalIdentity));
    delete old;
  }
  c.out->key("slot"); c.out->num((int)slot);
  c.out->key("removed"); c.out->boolean(had);
  return ST_OK;
}

// identity.delegate.list: the public keys only, never a private key, on any link.
Status DeployAuth::opDelegateList(OpContext& c) {
  if (!delegatesBuilt()) { c.error = "not-on-this-device"; return ST_FAILED; }
  JsonWriter& w = *c.out;
  w.key("max"); w.num(DELEGATES_MAX);
  w.key("identities"); w.beginArray();
  for (int i = 0; i < DELEGATES_MAX; i++) {
    if (!_dlg[i]) continue;
    char hex[2 * PUB_KEY_SIZE + 1];
    hexTo(hex, _dlg[i]->pub_key, PUB_KEY_SIZE);
    w.beginObject();
    w.key("slot"); w.num(i);
    w.key("pub"); w.str(hex);
    if (_dlg_ch[i] >= 0) { w.key("channel"); w.num(_dlg_ch[i]); }
    w.endObject();
  }
  w.endArray();
  return ST_OK;
}

}  // namespace Iface
