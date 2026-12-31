#include "MqttController.h"
#include <MeshCore.h>
#include "../iface/Wipe.h"
#include "../MemStats.h"
#include "../DebugRing.h"
#include "../HeapWatch.h"
#include "../PassBlame.h"
#include "../CryptoRNG.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

MqttController& mqttController() {
  static MqttController c;
  return c;
}

namespace {
const uint32_t OPEN_TIMEOUT_MS = 6000;         // DNS aside: the TCP connect and the TLS handshake
const uint32_t STATUS_REPUBLISH_MS = 300000;   // the retained status is refreshed this often
const uint16_t KEEPALIVE_S = 20;
const uint16_t SOCKET_TIMEOUT_S = 6;           // CONNACK wait
const uint32_t CLI_SETTLE_MS = 1500;           // after subscribing, requests are ignored: see onMessage()
const uint16_t PACKET_BUFFER = 512;
#if defined(SIM_FREE_HEAP)
// The simulated heap is a number the test sets: a block larger than it cannot be had.
static void* ifaceAlloc(size_t n) { return memStats().largest < n ? nullptr : malloc(n); }
#else
static void* ifaceAlloc(size_t n) { return malloc(n); }
#endif
const uint16_t IFACE_PACKET_BUFFER = 1600;     // an interface result page (up to 1,536 bytes) and the topic            // one request or response (docs/CLI.md); PubSubClient's default is 256

void strlcpy_(char* dst, const char* src, size_t cap) {
  size_t n = strlen(src);
  if (n >= cap) n = cap - 1;
  memcpy(dst, src, n);
  dst[n] = 0;
}

bool parseIPv4(const char* s, uint32_t& out) {
  uint32_t v = 0;
  int parts = 0;
  const char* p = s;
  while (*p) {
    if (*p < '0' || *p > '9') return false;
    unsigned n = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') { n = n * 10 + (*p - '0'); p++; if (++digits > 3) return false; }
    if (n > 255) return false;
    v = (v << 8) | n;
    parts++;
    if (*p == '.') { p++; if (!*p) return false; }
    else if (*p) return false;
  }
  if (parts != 4) return false;
  out = v;
  return true;
}
}  // namespace

void MqttController::begin(MqttProfiles* profiles, MqttNet* net, const uint8_t* posture, const char* node_id,
                           const MqttTiming& timing) {
  _profiles = profiles;
  _net = net;
  mesh::MainBoard::beforeRebootHook() = []() { mqttController().closeForReboot(); };   // every planned reboot ends the session cleanly (#821)
  _posture = posture;
  snprintf(_client_id, sizeof(_client_id), "mecon-%s", node_id);
  if (_iface_fn) {   // one status topic per build (DEVICE_INTERFACE.md section 7): the interface's, under device_id
    snprintf(_topic, sizeof(_topic), "mecon/%s/status", _device_id);
    snprintf(_iface_req, sizeof(_iface_req), "mecon/%s/req", _device_id);
    snprintf(_iface_resp, sizeof(_iface_resp), "mecon/%s/resp", _device_id);
    snprintf(_probe_topic, sizeof(_probe_topic), "mecon/%s/probe", _device_id);
  } else {
    snprintf(_topic, sizeof(_topic), "mecon/%s/status", node_id);
    snprintf(_probe_topic, sizeof(_probe_topic), "mecon/%s/probe", node_id);
  }
  Cli::Mqtt::requestTopic(_req_topic, sizeof(_req_topic), node_id);
  Cli::Mqtt::responseTopic(_resp_topic, sizeof(_resp_topic), node_id);
  _net->init(node_id);
  _core.configure(profiles, timing);
  _core.setLoopbackLan(_net->loopbackLan());
  _psc.setKeepAlive(KEEPALIVE_S);
  _psc.setSocketTimeout(SOCKET_TIMEOUT_S);
  _psc.setBufferSize(_iface_fn ? IFACE_PACKET_BUFFER : PACKET_BUFFER);
  _psc.setCallback(&MqttController::trampoline);
  _started = true;
  _enabled = true;
  _core.setPosture(*_posture);
  _core.setLink(millis(), _net->linkUp());
  _core.begin(millis());
}

void MqttController::setEnabled(bool enabled) {
  if (!_started || enabled == _enabled) return;
  _enabled = enabled;
  if (enabled) {
    _core.setPosture(*_posture);
    _core.begin(millis());
  } else {
    _restart_due = false;   // a restart owed to a session that is now switched off has nothing left to restart
    closeSession();
    _core.stop();
  }
}

bool MqttController::requestRestart(uint32_t delay_ms) {
  if (!_started || !_enabled) return false;
  _restart_at = millis() + delay_ms;
  _restart_due = true;
  return true;
}

void MqttController::profileChanged(uint8_t index, bool credentials) {
  if (_started) _core.profileChanged(millis(), index, credentials);
}

// PubSubClient keeps a pointer to the transport, so it is only touched while a transport is open.
void MqttController::dropTransport() {
  _net->close();
  _open = false;
}

void MqttController::closeSession() {
  if (_job_active) {   // the job owns the transport and PubSubClient: ask it to stop and let takeResult() tidy up
    _job_cancel = true;
    return;
  }
  if (_open && _psc.connected()) _psc.disconnect();   // a clean DISCONNECT, so the broker does not publish the last will
  dropTransport();
}

bool MqttController::leave(const char* reason, const char* mode) {
  if (!sessionUp()) return false;
  char payload[96];
  snprintf(payload, sizeof(payload), "{\"online\":false,\"reason\":\"%s\",\"mode\":\"%s\"}", reason, mode);
  const bool ok = pub(_topic, (const uint8_t*)payload, (unsigned)strlen(payload), true);
  setEnabled(false);   // closeSession(): the DISCONNECT follows the publish on the same connection, then the core stops
  return ok;
}

void MqttController::closeForReboot() {
  if (_started && !_job_active) closeSession();
}

void MqttController::publishStatus() {
  char payload[96];
  uint8_t cur = _core.current();
  const char* tls = !_profiles->p[cur].useTls() ? "plain" : (_core.verified() ? "verified" : "unverified");
  snprintf(payload, sizeof(payload), "{\"online\":true,\"profile\":%u,\"tls\":\"%s\"}", (unsigned)cur, tls);
  pub(_topic, (const uint8_t*)payload, (unsigned)strlen(payload), true);
  _next_status = millis() + STATUS_REPUBLISH_MS;
}

// Start one connect attempt: copy what the job needs and hand it to the worker. Nothing here blocks.
// An attempt that failed, for the debug ring and the core. `code`: the broker's CONNACK return code, when it gave one.
void MqttController::connectFailed(uint32_t now, MqttFail why, int code) {
  {
    Debug::Rec r(Debug::E_MQTT_SESSION);
    if (code > 0) r.code(code);
    r.unum("profile", _core.current()).boolean("ok", false).str("name", MqttCore::failName(why)).unum("ms", now - _attempt_at);
  }
  _core.onConnectFailed(now, why);
}

// The end of a session, whoever ended it, once the core has left Connected.
void MqttController::noteSessionEnd() {
  if (!_said_up || _core.state() == MqttState::Connected) return;
  _said_up = false;
  const MqttFail why = _core.lastFail(_said_profile);
  Debug::Rec r(Debug::E_MQTT_DROP);
  if (_drop_code) r.code(_drop_code);
  r.unum("profile", _said_profile)
   .str("name", why != MqttFail::None ? MqttCore::failName(why) : _core.state() == MqttState::NoLink ? "link" : "left");
}

void MqttController::attempt(const MqttAction& a) {
  const uint32_t now = millis();
  if (_job_active) return;   // never two attempts at once (the core does not ask for one)
  const MqttProfile& q = _profiles->p[a.profile];
  _attempt_at = now;
  if (q.useTls() && !MqttProfiles::anchorUsable(q)) {
    // The profile is pinned but its anchor is damaged (a CA that no longer decodes, a malformed fingerprint). Connecting
    // anyway would be the unverified TLS the anchor exists to prevent: fail closed, without touching the network.
    Posture::audit().addOnce(_audit_now ? _audit_now() : 0, Posture::EV_REFUSED, Posture::CALLER_MQTT, Posture::W_MQTT_SESSION);
    connectFailed(now, MqttFail::Pin);
    return;
  }
  ConnectJob& j = _job;
  memset(&j, 0, sizeof(j));
  if (q.kind == MqttProfile::Static) {
    // A name is resolved again on every attempt (by the job), so a dynamic-DNS name keeps working when its address
    // changes. An address literal needs no lookup.
    j.resolve = !parseIPv4(q.host, j.addr);
    if (j.resolve) { strlcpy_(j.host, q.host, sizeof(j.host)); strlcpy_(j.name, q.host, sizeof(j.name)); }
    j.port = q.effectivePort();
    j.ws = q.useWs();
    if (j.ws) {
      strlcpy_(j.http_host, q.host, sizeof(j.http_host));
      strlcpy_(j.path, q.wsPath(), sizeof(j.path));
      CryptoRNG rng;
      rng.random(j.ws_key, sizeof(j.ws_key));
    }
  } else {
    MqttCandidate c;
    if (!_core.candidate(a.cand, c)) { connectFailed(now, MqttFail::Lost); return; }
    j.addr = c.addr;
    j.port = c.port;
    // A provisioned broker name goes out as SNI and, with a CA anchor, must be in the certificate; the advertised name never is.
    strlcpy_(j.name, q.name, sizeof(j.name));
  }
  j.tls = q.useTls();
  j.has_anchor = j.tls && q.hasAnchor();
  j.dates_unknown = _clock_known && !_clock_known();
  if (j.tls && q.hasCa()) {
    j.ca = (char*)malloc(strlen(q.ca) + 1);
    if (!j.ca) { connectFailed(now, MqttFail::Tls); return; }
    strcpy(j.ca, q.ca);
  } else if (j.has_anchor) {
    strlcpy_(j.anchor, q.anchor, sizeof(j.anchor));
  }
  if (!j.tls) j.name[0] = 0;
  if (q.user[0]) {
    strlcpy_(j.user, q.user, sizeof(j.user));
    if (q.pwd[0]) strlcpy_(j.pwd, q.pwd, sizeof(j.pwd));
  }
  {
    char ip[16];
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", (unsigned)(j.addr >> 24), (unsigned)((j.addr >> 16) & 255),
             (unsigned)((j.addr >> 8) & 255), (unsigned)(j.addr & 255));
    // the host last: a long one is left out of the entry, not what comes before it
    Debug::Rec(Debug::E_MQTT_CONNECT).unum("profile", a.profile).unum("port", j.port).boolean("tls", j.tls)
        .str("host", j.resolve ? j.host : ip);
  }
  _job_cancel = false;
  _job_profile = a.profile;
  _job_active = true;
  heapWatch().setBackground("mqtt.connect");   // the handshake runs on the worker (HeapWatch.h)
  if (!_net->asyncStart(&MqttController::connectEntry, this)) {
    // No worker (it could not be created, or the previous job is somehow still running): this attempt fails like a
    // connect that could not open, and the profile cools down before the next try.
    _job_active = false;
    free(j.ca);
    memset(&j, 0, sizeof(j));
    connectFailed(now, MqttFail::Tcp);
  }
}

void MqttController::connectEntry(void* self) { static_cast<MqttController*>(self)->runConnect(); }

// The job, on the worker: resolve, open the transport, MQTT CONNECT. It checks the cancel flag between the steps and
// closes whatever it opened on every way out except success; on success the open transport and the connected
// PubSubClient are handed to the main loop. It uses only the request copy in `_job`, the network and PubSubClient.
void MqttController::runConnect() {
  ConnectJob& j = _job;
  if (j.resolve) {
    const uint32_t t0 = millis();
    const bool found = _net->resolve(j.host, j.addr);
    j.dns_ms = millis() - t0;
    if (!found) { j.code = _net->dnsError(); j.result = ConnectJob::Dns; return; }
  }
  if (_job_cancel) { j.result = ConnectJob::Cancelled; return; }
  MqttOpenArgs oa;
  oa.tls = j.tls;
  oa.addr = j.addr;
  oa.port = j.port;
  oa.anchor_hex = (j.has_anchor && !j.ca) ? j.anchor : nullptr;
  oa.ca_b64 = j.ca;
  oa.name = j.name[0] ? j.name : nullptr;
  oa.dates_unknown = j.dates_unknown;
  oa.timeout_ms = OPEN_TIMEOUT_MS;
  const MqttOpen r = _net->open(oa);
  j.up = r == MqttOpen::Ok;
  if (r != MqttOpen::Ok) {
    if (r == MqttOpen::Tls) j.code = _net->tlsError();
    _net->close();
    j.result = r == MqttOpen::Pin ? ConnectJob::Pin : (r == MqttOpen::Tls ? ConnectJob::Tls : ConnectJob::Tcp);
    return;
  }
  if (_job_cancel) { _net->close(); j.result = ConnectJob::Cancelled; return; }
  if (j.ws) {
    // The upgrade runs inside the connection open() returned, so the broker it reaches is the one TLS authenticated.
    MqttWs::Answer why;
    if (!_ws.begin(_net->client(), j.http_host, j.port, j.tls, j.path, j.ws_key, OPEN_TIMEOUT_MS, &why)) {
      _net->close();
      j.result = ConnectJob::Ws;
      return;
    }
    if (_job_cancel) { _ws.stop(); _net->close(); j.result = ConnectJob::Cancelled; return; }
    _psc.setClient(_ws);
  } else {
    _psc.setClient(_net->client());
  }
  const char* user = j.user[0] ? j.user : nullptr;
  const char* pwd = (user && j.pwd[0]) ? j.pwd : nullptr;
  if (!_psc.connect(_client_id, user, pwd, _topic, 1, true, "{\"online\":false}")) {
    const int st = _psc.state();
    j.code = st;
    _net->close();
    j.result = (st == MQTT_CONNECT_BAD_CREDENTIALS || st == MQTT_CONNECT_UNAUTHORIZED) ? ConnectJob::Auth
               : (st == MQTT_CONNECTION_TIMEOUT ? ConnectJob::Timeout : ConnectJob::Tcp);
    return;
  }
  j.result = ConnectJob::Ok;
}

// The attempt in flight is no longer wanted. The job is never interrupted: it notices the flag at its next step (the
// blocking calls are each bounded) and takeResult() discards what it produced.
void MqttController::cancelAttempt() { _job_cancel = true; }

// The finished job's result, on the main loop. A result nobody wants any more (cancelled, or the core has since left
// Connecting: profile edited, link lost, disabled) is dropped, closing the session if the job got that far.
void MqttController::takeResult() {
  {
    HeapScope hs("mqtt.connect");   // the connect's low (its handshake's peak, its buffers held), before the name is cleared
  }
  heapWatch().setBackground(nullptr);
  _job_active = false;
  ConnectJob& j = _job;
  free(j.ca);   // the CA copy is the job's: nothing holds it once the job is over
  j.ca = nullptr;
  if (j.resolve) {   // the lookup is the job's first step: it was done, whether or not the attempt is still wanted
    const bool ok = j.result != ConnectJob::Dns;
    Debug::Rec r(Debug::E_DNS_RESULT);
    if (!ok && j.code) r.code(j.code);
    r.boolean("ok", ok).unum("ms", j.dns_ms).str("host", j.host);   // the host last, as in mqtt/connect
  }
  const bool wanted = !_job_cancel && _core.state() == MqttState::Connecting;
  if (j.result == ConnectJob::Ok) {
    _open = true;
    if (!wanted) {
      memset(j.pwd, 0, sizeof(j.pwd));
      closeSession();
      return;
    }
  } else if (!wanted) {
    memset(j.pwd, 0, sizeof(j.pwd));
    return;
  }
  memset(j.pwd, 0, sizeof(j.pwd));
  const uint32_t now = millis();
  if (j.tls && (j.up || j.result == ConnectJob::Tls || j.result == ConnectJob::Pin)) {   // the handshake was reached
    Debug::Rec r(Debug::E_TLS_RESULT);
    if (j.result == ConnectJob::Tls && j.code) r.code(j.code);
    r.unum("profile", _job_profile).boolean("ok", j.up)
     .str("verify", j.up ? (j.has_anchor ? "verified" : "no-anchor") : j.result == ConnectJob::Pin ? "anchor-mismatch" : nullptr);
  }
  switch (j.result) {
    case ConnectJob::Ok: break;
    case ConnectJob::Dns: connectFailed(now, MqttFail::Dns); return;
    case ConnectJob::Tcp: connectFailed(now, MqttFail::Tcp, j.code); return;
    case ConnectJob::Tls: connectFailed(now, MqttFail::Tls); return;
    case ConnectJob::Pin: connectFailed(now, MqttFail::Pin); return;
    case ConnectJob::Ws: connectFailed(now, MqttFail::Ws); return;
    case ConnectJob::Auth: connectFailed(now, MqttFail::Auth, j.code); return;
    case ConnectJob::Timeout: connectFailed(now, MqttFail::Timeout); return;
    case ConnectJob::Cancelled: _core.onConnectCancelled(); return;
  }
  _cur_addr = j.addr;
  _cur_port = j.port;
  _core.onConnected(now, j.tls && j.has_anchor);
  Debug::Rec(Debug::E_MQTT_SESSION).code(0).unum("profile", _job_profile).boolean("ok", true).unum("ms", now - _attempt_at);
  _said_up = true;
  _said_profile = _job_profile;
  _drop_code = 0;
  _sessions++;
  if (_cli_fn) _psc.subscribe(_req_topic);
  if (_iface_fn) _psc.subscribe(_iface_req);
  // The silent-upstream probe (#804). A broker that does not grant the topic answers no probe, so the watchdog never
  // arms there (MqttCore::onProbeEcho).
  _probe_nonce[0] = 0;
  _psc.subscribe(_probe_topic);
  if (_cli_fn || _iface_fn) {
    // The status waits for the window onMessage() ignores requests in, so a client that sees "online" can send at once.
    _cli_open_at = millis() + CLI_SETTLE_MS;
    _status_due = true;
  } else {
    publishStatus();
  }
}

void MqttController::trampoline(char* topic, uint8_t* payload, unsigned int len) {
  mqttController().onMessage(topic, payload, len);
}

// One request from the broker. The session decides the authentication (a TLS connection whose certificate matched
// the pinned anchor is "verified"; plain TCP and TLS without an anchor are not), the current profile decides whether
// the broker may manage the device in Hardened, and the engine's table decides the rest. A request is answered in
// every case: a refusal is a response, and the engine has already audited it.
//
// A broker hands a *retained* message to every new subscriber, and PubSubClient does not tell the callback which
// messages are retained. A retained request would then run again at every reconnect, a retained "reboot" at every
// boot. So requests that arrive in the first moments after the subscription are dropped: that is where retained
// messages arrive, and a client that sent a live request in that window simply gets no answer and sends it again.
Cli::Context MqttController::sessionContext() const {
  const uint8_t cur = _core.current();
  const bool manages = cur != MqttCore::NONE && _profiles->p[cur].manage != 0;
  return Cli::Mqtt::sessionContext(_core.verified(), *_posture, manages);
}

// One device-interface request (DEVICE_INTERFACE.md section 7). Same session context and the same retained-message
// guard as the CLI topic; the result envelope goes to .../resp, never retained.
//
// payload sits in PubSubClient's one buffer, and a job's state change publishes its event while the request is still being
// handled, which writes over that buffer. So the request is handled from a copy of its own.
void MqttController::onIfaceMessage(const uint8_t* payload, unsigned len) {
  HeapScope hs("mqtt.request");
  TimeScope ts("mqtt.request");   // a section of the loop pass (helpers/PassBlame.h)
  char* out = static_cast<char*>(ifaceAlloc(IFACE_PACKET_BUFFER));
  uint8_t* req = static_cast<uint8_t*>(ifaceAlloc(len + 1));
  if (out && req) {
    memcpy(req, payload, len);
    req[len] = 0;
    const size_t n = _iface_fn(_iface_user, sessionContext(), req, len, out, IFACE_PACKET_BUFFER - 64);
    if (n) pub(_iface_resp, (const uint8_t*)out, (unsigned)n, false);
  } else {
    // Said, not silent: a manager waiting on a timeout cannot tell this from a lost session. No id, because the request
    // could not be read, and no signature, which would want the memory that is missing.
    static const char BUSY[] = "{\"v\":1,\"id\":\"\",\"status\":\"busy\",\"error\":\"no-memory\",\"unsigned\":\"no-memory\"}";
    pub(_iface_resp, (const uint8_t*)BUSY, (unsigned)(sizeof(BUSY) - 1), false);
  }
  if (req) {
    Iface::wipe(req, len + 1);   // a write may have carried a secret
    free(req);
  }
  free(out);
}

bool MqttController::pub(const char* topic, const uint8_t* payload, unsigned len, bool retained) {
  HeapScope hs("mqtt.publish");
  TimeScope ts("mqtt.publish");
  const uint32_t t0 = millis();
  const bool ok = _psc.publish(topic, payload, len, retained);
  const uint32_t ms = millis() - t0;
  if (ms > _write_ms_max) _write_ms_max = ms;
  if (ms >= 1000) _slow_writes++;
  return ok;
}

bool MqttController::publishIfaceEvent(const char* stream, const char* payload, size_t len) {
  if (!_iface_fn || !sessionUp()) return false;
  char topic[64];
  snprintf(topic, sizeof(topic), "mecon/%s/ev/%s", _device_id, stream);
  return pub(topic, (const uint8_t*)payload, (unsigned)len, false);
}

void MqttController::onMessage(const char* topic, const uint8_t* payload, unsigned len) {
  if (_core.state() != MqttState::Connected) return;
  if (strcmp(topic, _probe_topic) == 0) {
    // Only the latest nonce counts: an old or foreign one proves nothing about this probe.
    if (_probe_nonce[0] && len == 16 && memcmp(payload, _probe_nonce, 16) == 0) _core.onProbeEcho();
    return;
  }
  if ((int32_t)(millis() - _cli_open_at) < 0) return;
  if (_iface_fn && strcmp(topic, _iface_req) == 0) { onIfaceMessage(payload, len); return; }
  if (!_cli_fn || strcmp(topic, _req_topic) != 0) return;
  char out[440];
  char reply[160];
  Cli::Mqtt::Request req;
  size_t n;
  if (!Cli::Mqtt::parseRequest(payload, len, req)) {
    n = Cli::Mqtt::formatResponse(out, sizeof(out), "", Cli::Mqtt::S_BAD_REQUEST, "ERR: bad request");
  } else {
    const Cli::Context ctx = sessionContext();
    reply[0] = 0;
    const uint8_t status = _cli_fn(_cli_user, ctx, req.cmd, reply, sizeof(reply));
    n = Cli::Mqtt::formatResponse(out, sizeof(out), req.id, status, reply);
  }
  if (n) pub(_resp_topic, (const uint8_t*)out, (unsigned)n, false);
}

void MqttController::loop() {
  if (!_started) return;
  noteSessionEnd();
  _profiles->stageTick(millis());   // a CA staging buffer left idle for 10 minutes is freed even when nobody types
  if (!_enabled) {
    // A finished attempt is taken even while disabled: a cancelled one must still have its transport closed.
    if (_job_active && _net->asyncIdle()) takeResult();
    return;
  }
  uint32_t now = millis();
  if (_restart_due && (int32_t)(now - _restart_at) >= 0) {   // net.restart (#800): a clean close, then a fresh start
    _restart_due = false;
    setEnabled(false);
    setEnabled(true);
    return;
  }
  _core.setPosture(*_posture);
  _core.setLink(now, _net->linkUp());

  // Before the result is taken, so an attempt that finishes in the same pass as the posture change is still dropped:
  // a plain session is never announced under Hardened.
  if (_job_active && !_job_cancel && !MqttProfiles::permitted(_profiles->p[_job_profile], *_posture)) {
    // The posture was raised and now forbids the profile being connected: stop that attempt, with no penalty.
    cancelAttempt();
    _core.onConnectCancelled();
  }
  if (_job_active && _net->asyncIdle()) takeResult();

  if (_core.state() == MqttState::Connected) {
    if (!_psc.loop()) {
      _drop_code = _psc.state();
      dropTransport();
      _core.onSessionLost(now, MqttFail::Dropped);
    } else if (_status_due ? (int32_t)(now - _cli_open_at) >= 0 : (int32_t)(now - _next_status) >= 0) {
      _status_due = false;
      publishStatus();
    }
  }

  if (_core.browsing()) {
    MqttResponder found[8];
    int n = _net->browsePoll(found, 8);
    if (n >= 0) {
      for (int k = 0; k < n; k++) _core.browseObserve(found[k].addr, found[k].port, found[k].secure, found[k].site);
      _core.browseDone(now);
      _net->browseRaw(_browse_raw, _browse_noaddr);   // the same browse as the core's counts
      noteBrowse();
    }
  }

  // While a cancelled job is still winding down, nothing new starts: its transport is not free yet.
  if (_job_active && _job_cancel) return;
  _core.setProbeHold(_hold_fn && _hold_fn(_hold_user));
  noteSessionEnd();   // before a new attempt says it connects
  MqttAction a = _core.poll(now);
  switch (a.kind) {
    case MqttAction::Browse:
      _net->browseBegin();
      break;
    case MqttAction::Connect:
      attempt(a);
      break;
    case MqttAction::Disconnect:
      closeSession();   // with an attempt in flight this cancels it
      break;
    case MqttAction::Probe:
      publishProbe();
      break;
    default:
      break;
  }
}

// A browse in the debug ring, when it found something else than the one written before it: with no broker about there is
// one every minute, and the same counts over and over would push the rest of the boot out of the ring.
void MqttController::noteBrowse() {
  const MqttCore::BrowseCounts& b = _core.lastBrowse();
  const MqttCore::BrowseCounts& s = _said_browse;
  if (s.valid && b.found == s.found && b.cand == s.cand && b.site == s.site && b.addr == s.addr && b.plain == s.plain) return;
  _said_browse = b;
  Debug::Rec(Debug::E_MDNS_BROWSE).unum("found", b.found).unum("cand", b.cand).unum("site", b.site).unum("addr", b.addr)
      .unum("plain", b.plain);
}

// One probe: a fresh 8-byte nonce as 16 hex digits, QoS 0, not retained, on the device's own probe topic (#804).
void MqttController::publishProbe() {
  uint8_t r[8];
  CryptoRNG rng;
  rng.random(r, sizeof(r));
  static const char hex_digits[] = "0123456789abcdef";
  for (int i = 0; i < 8; i++) { _probe_nonce[2 * i] = hex_digits[r[i] >> 4]; _probe_nonce[2 * i + 1] = hex_digits[r[i] & 15]; }
  _probe_nonce[16] = 0;
  pub(_probe_topic, (const uint8_t*)_probe_nonce, 16, false);
}

void MqttController::snapshot(Snapshot* out) {
  *out = Snapshot();
  out->active = _started && _enabled;
  out->reconnects = _sessions > 1 ? _sessions - 1 : 0;
  out->write_ms_max = _write_ms_max;
  out->slow_writes = _slow_writes;
  if (!out->active) return;
  out->state = _core.state();
  out->profile = _core.current();
  out->browsing = _core.browsing();
  if (out->state == MqttState::Connected && out->profile != MqttCore::NONE) {
    const MqttProfile& q = _profiles->p[out->profile];
    out->tls = !q.useTls() ? 0 : (_core.verified() ? 1 : 2);
    out->addr = _cur_addr;
    out->port = _cur_port;
    out->up_s = _core.connectedMs(millis()) / 1000;
  }
}

bool MqttController::connectedBroker(char* out, size_t cap) const {
  if (cap) out[0] = 0;
  const uint8_t cur = _core.current();
  if (!_started || !_enabled || _core.state() != MqttState::Connected || cur == MqttCore::NONE) return false;
  const MqttProfile& q = _profiles->p[cur];
  if (q.host[0]) snprintf(out, cap, "%s", q.host);
  else snprintf(out, cap, "%u.%u.%u.%u", (unsigned)(_cur_addr >> 24), (unsigned)((_cur_addr >> 16) & 255),
                (unsigned)((_cur_addr >> 8) & 255), (unsigned)(_cur_addr & 255));
  return true;
}

void MqttController::formatStatus(char* out, size_t cap) {
  if (!_started || !_enabled) { snprintf(out, cap, "> off"); return; }
  uint32_t now = millis();
  MqttState st = _core.state();
  uint8_t cur = _core.current();
  if (st == MqttState::Connected && cur != MqttCore::NONE) {
    const MqttProfile& q = _profiles->p[cur];
    const char* tls = !q.useTls() ? "plain" : (_core.verified() ? "verified" : "unverified");
    snprintf(out, cap, "> connected profile=%u broker=%u.%u.%u.%u:%u tls=%s up=%lus", (unsigned)cur,
             (unsigned)(_cur_addr >> 24), (unsigned)((_cur_addr >> 16) & 255), (unsigned)((_cur_addr >> 8) & 255),
             (unsigned)(_cur_addr & 255), (unsigned)_cur_port, tls, (unsigned long)(_core.connectedMs(now) / 1000));
  } else if (st == MqttState::Connecting && cur != MqttCore::NONE) {
    snprintf(out, cap, "> connecting profile=%u", (unsigned)cur);
  } else {
    snprintf(out, cap, "> %s%s", MqttCore::stateName(st), _core.browsing() ? " browsing" : "");
  }
  const MqttCore::BrowseCounts& b = _core.lastBrowse();
  if (b.valid) {
    size_t len = strlen(out);
    if (len < cap) snprintf(out + len, cap - len, " browse=%lus found=%u cand=%u",
                            (unsigned long)((now - b.done_at) / 1000), (unsigned)b.found, (unsigned)b.cand);
    len = strlen(out);   // the reply buffer is 150 bytes: `full` only when a responder found no candidate slot
    if (b.full && len < cap) snprintf(out + len, cap - len, " full=%u", (unsigned)b.full);
    len = strlen(out);
    if (len < cap) snprintf(out + len, cap - len, " site=%u addr=%u plain=%u", (unsigned)b.site, (unsigned)b.addr,
                            (unsigned)b.plain);
    len = strlen(out);
    if (len < cap) snprintf(out + len, cap - len, " raw=%u noaddr=%u", (unsigned)_browse_raw, (unsigned)_browse_noaddr);
  }
}
