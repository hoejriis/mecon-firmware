#pragma once
// MQTT controller for the Companion `_wifi` builds: the thin platform layer over MqttCore (the decisions), MqttNet (the
// network) and PubSubClient (the MQTT 3.1.1 protocol). One broker session at a time. It asks the Wi-Fi controller's
// link state (through MqttNet) and never joins a network itself. It carries a retained status topic and the command
// line over MQTT (docs/CLI.md): a request topic it subscribes to and a response topic it publishes on. Who may run
// what is the engine's table; this class only frames the exchange and says how the session was authenticated.
// MECON services are separate work.
//
// A connect attempt (DNS, the TCP connect, the TLS handshake, the MQTT CONNECT and its CONNACK; each bounded, about 6 s
// for the transport and 6 s for the CONNACK) runs as a job on the platform's worker (MqttNet::asyncStart), never on the
// main loop. The loop only starts it, polls for it and takes the result. While the job runs it owns the transport and
// PubSubClient; the main loop touches neither, and a cancellation (profile edit, posture, link loss, disable) only
// raises a flag that the job honours between its steps, so no client is freed under it and none is leaked. Once the
// session is up, PubSubClient::loop() and every publish stay on the main loop. The mDNS browse never blocks.
#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include "MqttCore.h"
#include "MqttNet.h"
#include "MqttWsClient.h"
#include "../cli/CliMqtt.h"
#if defined(SIM_FREE_HEAP) && defined(ESP32)
  // The simulator builds libraries without ESP32 (variants/sim/platformio.ini) and PubSubClient picks its callback type
  // (std::function or a plain pointer) by that macro. Read the header here as the library was built, so setCallback()
  // links and the object has the layout the library expects.
  #pragma push_macro("ESP32")
  #undef ESP32
  #include <PubSubClient.h>
  #pragma pop_macro("ESP32")
#else
  #include <PubSubClient.h>
#endif

class MqttController {
public:
  // `profiles` and `posture` must outlive the controller. `node_id` (8 hex digits) names the client and the topic.
  void begin(MqttProfiles* profiles, MqttNet* net, const uint8_t* posture, const char* node_id,
             const MqttTiming& timing = MqttTiming());
  void loop();                                              // call from the main loop
  void profileChanged(uint8_t index, bool credentials);     // a profile was edited; applied at once, no reboot
  void setEnabled(bool enabled);
  // net.restart (#800): `delay_ms` from now, close the session cleanly (no last will) and start the controller afresh
  // (cooldowns and back-off forgotten). The delay lets an answer leave on the session first. False: not started or disabled.
  bool requestRestart(uint32_t delay_ms);
  bool started() const { return _started; }
  // The command line over MQTT: `fn` runs a request for the role (it is given the context built from the session).
  // Without a handler nothing is subscribed.
  void setCliHandler(Cli::Mqtt::RunFn fn, void* user) { _cli_fn = fn; _cli_user = user; }
  // The device interface over MQTT (docs/contract/DEVICE_INTERFACE.md): `fn` answers one request envelope with its
  // result envelope, run with the session's context, and returns the result's length (0: nothing to send). Set before
  // begin(): the device then publishes its status under mecon/<device_id>/ instead of mecon/<node id>/, and takes
  // requests on mecon/<device_id>/req, answering on .../resp.
  typedef size_t (*IfaceFn)(void* user, const Cli::Context& ctx, const uint8_t* msg, size_t len, char* out, size_t cap);
  // One interface event on mecon/<device_id>/ev/<stream>, QoS 0, never retained. False when no session is up.
  bool publishIfaceEvent(const char* stream, const char* payload, size_t len);
  // The broker tiers from the Deployment record (MqttCore::setTiers), pushed by the device interface when it changes.
  void setBrokerTiers(const uint8_t* tiers, uint8_t n) { _core.setTiers(tiers, n); }
  bool sessionUp() const { return _started && _core.state() == MqttState::Connected; }
  // A planned departure (#789): with a session up, publishes the retained status {"online":false,"reason","mode"},
  // then closes with a clean DISCONNECT (so the broker drops the last will) and stays off until the restart. False
  // with no session: nothing is sent.
  bool leave(const char* reason, const char* mode);
  // Before a planned reboot (#821; run by the board's reboot() through MainBoard::runBeforeReboot): with a session up,
  // a clean DISCONNECT and nothing else, so the broker publishes no last will and the retained status stands until the
  // new boot reconnects. No session, or a connect attempt in flight: nothing to close.
  void closeForReboot();
  // The broker of the session that is up, as a screen names it: the profile's host, or the address it reached when the
  // profile names none (a broker found on the LAN). False, and "" in out, while no session is up.
  bool connectedBroker(char* out, size_t cap) const;
  // While `fn(user)` is true (an update is transferring an image, #796), the silent-upstream probe pauses (#804).
  void setProbeHold(bool (*fn)(void*), void* user) { _hold_fn = fn; _hold_user = user; }
  void setIfaceHandler(IfaceFn fn, void* user, const char* device_id_hex) {
    _iface_fn = fn;
    _iface_user = user;
    snprintf(_device_id, sizeof(_device_id), "%s", device_id_hex);
  }
  const MqttCore* core() const { return &_core; }
  // Seconds clock for the audit entry of a refused profile (a stored anchor that cannot be used); without one, 0.
  void setAuditClock(uint32_t (*now)()) { _audit_now = now; }
  // Whether a real source has set the clock, asked at each connect; without one, dates are judged.
  void setClockKnown(bool (*known)()) { _clock_known = known; }

  // One status line: state, profile, broker address, TLS state, time connected. Never contains a credential.
  void formatStatus(char* out, size_t cap);
  // The session as plain values, for telemetry (docs/contract/TELEMETRY.md, connectivity).
  struct Snapshot {
    bool active = false;                // started and enabled
    MqttState state = MqttState::Off;
    uint8_t profile = MqttCore::NONE;
    uint32_t addr = 0;                  // broker IPv4, valid while connected
    uint16_t port = 0;
    uint8_t tls = 0;                    // 0 plain, 1 verified, 2 unverified
    uint32_t up_s = 0;
    bool browsing = false;
    uint32_t reconnects = 0;            // sessions after the first since boot
    uint32_t write_ms_max = 0;          // the longest one publish held the main loop, since boot
    uint32_t slow_writes = 0;           // publishes that held it for a second or more, since boot
  };
  void snapshot(Snapshot* out);
  // The retained status topic ("mecon/<node id>/status") and payload.
  const char* statusTopic() const { return _topic; }

private:
  MqttCore _core;
  MqttProfiles* _profiles = nullptr;
  MqttNet* _net = nullptr;
  const uint8_t* _posture = nullptr;
  PubSubClient _psc;
  bool _started = false;
  bool _enabled = false;
  bool _restart_due = false;   // requestRestart(): a restart is owed at _restart_at
  uint32_t _restart_at = 0;
  bool _open = false;                // a transport is open and PubSubClient points at it
  // Every publish goes through pub(), which times it: a TLS write that cannot progress holds the main loop, keepalive
  // pings included, for up to the socket's timeout (#447).
  bool pub(const char* topic, const uint8_t* payload, unsigned len, bool retained);
  uint32_t _write_ms_max = 0, _slow_writes = 0;

  // One connect attempt. `req` is a copy of everything the job needs, taken on the main loop, so a profile edited while
  // the job runs is not read by it. The job writes `result` and the main loop reads it after MqttNet::asyncIdle().
  struct ConnectJob {
    enum Result : uint8_t { Ok, Dns, Tcp, Tls, Pin, Ws, Auth, Timeout, Cancelled };
    bool resolve;                       // `host` is a name to resolve now (every attempt), not an address
    char host[MqttProfile::HOST_BUF];
    uint32_t addr;                      // host order; the resolved address once the job has run
    uint16_t port;
    bool tls;
    bool has_anchor;
    char anchor[MqttProfile::ANCHOR_BUF];   // leaf fingerprint, "" when the anchor is a CA
    char* ca;                           // a private copy of the CA certificate (base64 DER), freed by takeResult()
    bool dates_unknown;
    char name[MqttProfile::HOST_BUF];   // the broker's host name for SNI and the name check, "" when it has none
    bool ws;                            // MQTT over WebSocket: the upgrade runs after the transport (and its TLS) opens
    char http_host[MqttProfile::HOST_BUF];   // the profile's host as written, for the upgrade's Host header
    char path[MqttProfile::PATH_BUF];
    uint8_t ws_key[16];                 // the Sec-WebSocket-Key's random bytes
    char user[MqttProfile::USER_BUF];   // "" when none
    char pwd[MqttProfile::PWD_BUF];
    Result result;
    // What the debug ring reports (DEBUG.md section 5), kept by the job and written to the ring by takeResult() on the main
    // loop: the ring is written from there only. No field here is a credential.
    uint32_t start_ms;                  // main loop, at the start of the attempt
    bool dns_ran, dns_ok;
    uint32_t dns_ms;
    bool open_ran;                      // the transport open was tried (after the lookup)
    bool connect_ran;                   // the MQTT CONNECT was sent
    int8_t connect_state;               // PubSubClient::state() after it: 0 or the CONNACK return code, negative when none came
    uint32_t end_ms;                    // worker, when the job ended
    MqttNetDiag net;                    // the platform's codes for the lookup and the open
  };
  ConnectJob _job;
  MqttWsClient _ws;                  // PubSubClient's connection for a ws profile; it wraps MqttNet's
  bool _job_active = false;          // a job was started and its result has not been taken yet (main loop only)
  uint8_t _job_profile = 0;          // the profile the job connects, for the posture check
  std::atomic<bool> _job_cancel{false};   // set by the main loop, read by the job between its steps
  char _client_id[24] = {0};
  char _topic[48] = {0};
  char _req_topic[40] = {0};
  char _resp_topic[40] = {0};
  Cli::Mqtt::RunFn _cli_fn = nullptr;
  void* _cli_user = nullptr;
  IfaceFn _iface_fn = nullptr;
  void* _iface_user = nullptr;
  char _device_id[33] = {0};
  char _iface_req[48] = {0};
  char _iface_resp[48] = {0};
  char _probe_topic[48] = {0};       // mecon/<device_id or node id>/probe: the silent-upstream probe (#804)
  char _probe_nonce[17] = {0};       // the latest probe's nonce, 16 hex digits
  bool (*_hold_fn)(void*) = nullptr;
  void* _hold_user = nullptr;
  uint32_t (*_audit_now)() = nullptr;
  bool (*_clock_known)() = nullptr;
  uint32_t _cur_addr = 0;
  uint32_t _sessions = 0;   // sessions established since boot
  uint16_t _cur_port = 0;
  uint32_t _next_status = 0;
  bool _status_due = false;          // a new session's first status, sent when requests open
  uint16_t _browse_raw = 0, _browse_noaddr = 0;   // the platform's counts of the last completed browse (status suffix)
  uint32_t _cli_open_at = 0;         // requests before this are ignored: a retained one is replayed to every new subscriber
  void attempt(const MqttAction& a);
  void takeResult();
  void recordAttempt(const ConnectJob& j);   // the job's steps into the debug ring
  void cancelAttempt();
  void runConnect();                 // the job body, on the worker
  static void connectEntry(void* self);
  void closeSession();
  void dropTransport();
  void publishStatus();
  void publishProbe();
  void onMessage(const char* topic, const uint8_t* payload, unsigned len);
  void onIfaceMessage(const uint8_t* payload, unsigned len);
  Cli::Context sessionContext() const;
  static void trampoline(char* topic, uint8_t* payload, unsigned int len);
};

MqttController& mqttController();
