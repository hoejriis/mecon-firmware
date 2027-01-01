#pragma once
// The device interface on the Repeater and Room server console (docs/contract/DEVICE_INTERFACE.md section 7). A
// console line that starts with "mecon> " carries one request envelope; its result, and any event, goes back as one
// line "mecon> <envelope>". Every other line stays the stock CLI. The caller is the console: the cable, decided by
// the CLI privilege table like any console line. Where the build has a broker, the same operations answer over MQTT
// too (onMqtt), as that session's caller, with the session's own subscriptions, nonce and unlock state.
//
// The stock console reads at most 160 characters and echoes each one. Once a line has shown the prefix, this class
// takes the rest of it without echo, into its own buffer of MAX_LINE bytes, allocated only while such a line is
// arriving. A longer line is refused with busy (its id unread) and never truncated.
#include "NetProfileOps.h"
#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "DeployAuth.h"
#include "IfaceConfig.h"
#include "IfaceDispatch.h"
#include "ResetOps.h"
#include "KeyExportOps.h"
#include "JobService.h"
#include "helpers/updates/UpdService.h"
#include "CableLine.h"
#include "LoraLink.h"
#include "LoraDispatch.h"
#include "Provenance.h"
#include "ScreenFeed.h"
#include "StandingOps.h"
#include "Streams.h"
#include "DebugOps.h"
#include "MgmtChannel.h"
#include "RegionOps.h"
#include "MgmtSlot.h"
#include "PacketTransmit.h"

namespace Iface {

class ConsoleIface {
public:
  static const size_t MAX_LINE = 4096;   // the request bound of the frame transports (section 3); results stay OUT_MAX
  static constexpr const char* PREFIX = "mecon> ";
  static const size_t PREFIX_LEN = 7;

  // What the role provides. run() executes one CLI line as the local console and returns false for an unknown line.
  struct Host {
    bool (*run)(void* user, const char* line, char* reply, size_t cap);
    uint8_t (*posture)(void* user);       // Posture value, for the CLI gate and status
    uint16_t (*battery_mv)(void* user);   // 0 when the board cannot measure it
    const char* role;                     // "repeater" or "room"
    const char* hardware;
    const uint8_t* node_key;              // 32 bytes
    void* user;
    // For the radio, power and runtime streams.
    mesh::Dispatcher* dispatcher;
    mesh::Radio* radio;
    mesh::MainBoard* board;
    void (*radio_counts)(void* user, RadioCounts* out);
    SensorManager* sensors;
    void (*inventory)(void* user, JsonWriter& w);   // the role's counts (TELEMETRY.md, inventory)
    // Where the Deployment record's files live (docs/contract/AUTHORITY.md section 4): the role's own file system. Null
    // leaves the device a standalone one that cannot be enrolled.
    Dep::CopyStore* dep_store;
    // Wall-clock seconds for the audit entries of the unlock handshake and for job events, 0 while the clock is not set
    // (RTCClock::knownTime); null: seconds since boot for the audit, and no time on an event.
    uint32_t (*clock_s)(void* user);
    // The node identity, to sign results and events with (AUTHORITY.md section 3.4); null: nothing is signed.
    const mesh::LocalIdentity* identity;
    // The job table's file (OPERATIONS.md section 3); null keeps the table in RAM only.
    JobStore* job_store;
    // The commit-or-revert snapshot's file (OPERATIONS.md 3.4); null: nothing is applied tentatively, so only the
    // cable may change the radio.
    SnapStore* snap_store;
    // identity.rotate (AUTHORITY.md section 11). rotate returns as rotationRun does; removed names what the role drops.
    int (*rotate)(void* user, const char* device_id_hex, uint32_t job_id, const char** err);
    bool (*read_rotation)(void* user, char* text, size_t tcap, char* sig_b64, size_t scap);
    const char* const* removed;   // null-terminated
    // The management channel (MANAGEMENT_CHANNEL.md section 6): its slot, binding record and pending change's snapshot.
    // Null: the role offers none.
    SnapStore* mgmt_slot;
    SnapStore* mgmt_record;
    SnapStore* mgmt_snap;
    // Where the build has Wi-Fi and a broker. read_secret: a write-only setting, for a confirm-or-revert snapshot only.
    // profile_exists: an MQTT profile is configured (the Deployment's broker roles). Null: no such settings.
    bool (*read_secret)(void* user, const KeyDef& k, unsigned idx, char* out, size_t cap);
    bool (*profile_exists)(void* user, uint8_t index);
    // The native region tree (OPERATIONS.md, "Region scopes"): the map, its atomic save, the hook that updates the live default
    // scope, and the file for a pending change's copy of the map. Null map: the role has none, and the region operations are
    // neither listed nor answered.
    RegionMap* regions;
    bool (*regions_save)(void* user);
    void (*regions_default_changed)(void* user, const RegionEntry* r);
    SnapStore* region_snap;
    // The remote-admin ACL (acl.list): how many entries, and one entry's key and permissions. Null: the role has none.
    int (*acl_count)(void* user);
    bool (*acl_entry)(void* user, int idx, uint8_t key[32], uint8_t* perms);
    // device.reset: the role removes one scope (radio, network, factory) and saves it; the interface reboots afterwards.
    bool (*reset)(void* user, ResetScope s, uint8_t caller);
    // The role's actions whose CLI lines answer nothing a caller can read back (neighbors cuts its list at one reply, log
    // prints to the serial port). neighbour: heard neighbour idx, newest first, false past the last; null on a role with
    // none. log_read: up to cap bytes of the packet log from offset and the file's size, -1 with no log. clock_guess: the
    // clock clkreboot sets before its reboot.
    bool (*neighbour)(void* user, int idx, uint8_t key[32], uint32_t* heard_ago_s, int8_t* snr4);
    int (*log_read)(void* user, uint32_t offset, uint8_t* buf, size_t cap, uint32_t* size);
    void (*clock_guess)(void* user);
    // The Deployment continuity package and its wrapping key (AUTHORITY section 10a), two files apart from the record.
    // Null: the role holds none, and the continuity operations are neither listed nor answered.
    SnapStore* cont_blob;
    SnapStore* cont_key;
  };
  static const uint32_t STREAMS_PRODUCED = (1u << SID_HEALTH) | (1u << SID_RADIO) | (1u << SID_POWER) |
                                           (1u << SID_RUNTIME) | (1u << SID_OBSERVATIONS) | (1u << SID_INVENTORY) |
                                           (1u << SID_LOGS) | (1u << SID_DEBUG);

  // epoch_saved: false when this boot's epoch could not be written, so it may repeat and nothing is signed.
  void begin(const Host& host, const uint8_t device_id[16], uint32_t epoch, bool epoch_saved);

  // The console has just read the prefix: the rest of the line is this class's.
  void startLine();
  bool collecting() const { return _collecting; }
  // One more character of the line being collected; at its end the request is answered on out.
  void feed(char c, Print& out);
  // Health events while a subscription runs.
  void loop(uint32_t now, Print& out);

  // The device interface over the broker (DEVICE_INTERFACE.md section 7): one request as the session's caller. Returns
  // the result's length (0: nothing to send).
  size_t onMqtt(const Cli::Context& ctx, const uint8_t* msg, size_t len, char* out, size_t cap);
  // The LoRa link (LORA_MANAGEMENT.md): a complete message runs as the broker's does, as its own caller. The role's main
  // gives the way to send a reply.
  void setLoraSend(LoraLink::SendFn fn, void* user) {
    _lora_send = fn; _lora_send_user = user;
    loraSink().fn = onLoraFrame; loraSink().user = this;
    loraChannelSink().key = loraChannelKey; loraChannelSink().frame = onLoraChannelFrame; loraChannelSink().ping_ok = loraPingOk; loraChannelSink().user = this;
  }
  // The role's duty window, for the multi-frame messages over this link: a reply starts once it fits, and rf.request answers
  // busy/duty at once when its message does not.
  void setLoraDuty(DutyWaitFn fn, void* user) { _duty_wait = fn; _duty_user = user; }
  // The role's airtime: a reply on the management channel waits out its repeaters' copies (LoraLink::channelWait).
  void setLoraAirtime(AirtimeFn fn, void* user) { _lora.setAirtime(fn, user); }
  LoraLink::Counts loraCounts() const { return _lora.counts(); }
  // The role's way to put a report on the air: to a node, or on the bound channel.
  typedef bool (*ReportSendFn)(void* user, const uint8_t* to, int slot, const uint8_t* bytes, size_t n);
  void setReportSend(ReportSendFn fn, void* user, SnapStore* store, KeptStore* kept = nullptr);
  StandingService& standing() { return _standing; }
  // packet.transmit (OPERATIONS.md, "Packet transmission"): the Repeater's way to put a manager's native packet on the air.
  // seen: the packet's hash is in the mesh's seen table (heard over RF, or sent). send: a pool packet, marked seen and
  // queued as given; false when none is free. Unset (the Room server): the operation is neither listed nor answered.
  struct RawTxHost {
    bool (*seen)(void* user, const mesh::Packet& p);
    uint32_t (*airtime_ms)(void* user, size_t raw_len);
    uint32_t (*budget_ms)(void* user);   // airtime the duty window has left now
    uint32_t (*limit_ms)(void* user);    // the whole window's limit
    int (*free_packets)(void* user);
    bool (*send)(void* user, const mesh::Packet& p);
    bool (*cancel)(void* user, const uint8_t* hash);   // take the queued packet with this hash out of the send queue and free it; false when it is not queued
    void* user;
  };
  void setRawTx(const RawTxHost& h) { _raw = h; }
  bool rawTxBuilt() const { return _raw.send != nullptr; }
  // From the role's logTx / logTxFail: a packet went on the air, or the radio refused it.
  void onRawTx(const mesh::Packet* p, bool ok);
  // From the role's onDutyHold: the radio put this packet back in the queue to wait wait_ms for airtime.
  void onRawHeld(const mesh::Packet* p, uint32_t wait_ms);
  Status rawTransmit(OpContext& c);   // the packet.transmit operation
  Status cliRunOp(OpContext& c);      // the cli.run operation (CliRunOps.h)
  // rf.request (OPERATIONS.md): an enrolled Repeater carries a manager's signed request to another node over LoRa, point to
  // point, as a Companion does (LORA_MANAGEMENT.md). send puts one request frame on the air to `to`; false when no packet is
  // free. Unset (the Room server): the operation is neither listed nor answered, and the rf stream is not produced.
  typedef bool (*RfSendFn)(void* user, const uint8_t* to, const uint8_t* frame, size_t n);
  void setRfSend(RfSendFn fn, void* user) { _rf_send = fn; _rf_send_user = user; }
  bool rfBuilt() const { return _rf_send != nullptr; }
  Status rfRequest(OpContext& c);
  // A reply frame from a node rf.request sent to, as the role's mesh opened it: reassembled, then out on the rf stream.
  void onRfReply(const uint8_t* key, const uint8_t* frame, size_t n);
  const LoraLink& lora() const { return _lora; }
  bool onLora() const { return _on_lora; }
  typedef bool (*EventPublishFn)(const char* stream, const char* payload, size_t len);
  typedef bool (*SessionUpFn)();
  void setMqttEvents(EventPublishFn publish, SessionUpFn up) { _ev_publish = publish; _ev_up = up; }
  void setRolesListener(DeployAuth::RolesListener f, void* user) { _auth.setRolesListener(f, user); }
  // The connectivity stream (TELEMETRY.md): the links the role's main owns. Null: the stream is not produced.
  typedef void (*ConnWriteFn)(JsonWriter& w);
  typedef uint32_t (*ConnSignatureFn)();
  void setConnectivity(ConnWriteFn write, ConnSignatureFn signature) { _conn_write = write; _conn_sig = signature; }
  int computeMqtt(const Cli::Context& ctx, const char* msg, size_t len, char* out, size_t cap);

  // For the operations.
  const Host& host() const { return _host; }
  DeployAuth& auth() { return _auth; }
  const Cli::Context& callerContext() const { return _ctx; }
  // What the shared operations ask of a transport (SharedOps.h); MeconIface has the same.
  // What a signed hello's body may fill before its list goes on a next page (DEVICE_INTERFACE.md: one page unless it would
  // outgrow the 1,536-byte result). The body is counted without the envelope and the signature: measured on a simulated
  // Repeater, signing added 189 bytes, and the longest nonce's second device-id signature 156 more. A signed hello with that
  // nonce then needs the body to page at about 1,250 bytes; 1,150 leaves margin. An unsigned hello (1,458 bytes with every
  // capability and the longest nonce) fits in one page.
  enum : size_t { HELLO_SIGNED_BUDGET = 1150 };
  static const OpEntry* transportOps(size_t* n);   // the operations of the servers alone
  bool offers(Offer o) const;
  const uint8_t* nodeKey() const { return _host.node_key; }
  const mesh::LocalIdentity* nodeIdentity() const { return _host.identity; }   // null: nothing is signed with it
  const char* roleName() const { return _host.role; }
  const char* hardwareName() const { return _host.hardware; }
  void helloBeforeList(JsonWriter&) {}             // hello's own members, before and after its capability list
  void helloAfterList(JsonWriter& w);
  bool helloOverCable() const { return !onBroker(); }   // hello gives the board's address here only (HelloBuild.h)
  void writeStatusHealth(JsonWriter& w);
  void writeStatusMore(JsonWriter&) {}             // status.get's own members: none
  uint32_t clockKnown();                           // wall-clock seconds, 0 while the clock is not set
  const char* clockForward(uint32_t t, uint32_t* now);   // null once set, with the clock after it; else the error
  const char* advertise(bool flood);               // null once sent; else the error
  KeyExportHost keyExportHost();
  bool mayReadChannels() const { return true; }    // one slot, the management channel's: a plain read
  void channelWritten() {}
  bool readRotation(char* text, size_t tcap, char* sig, size_t scap);
  bool rotates() const { return _host.rotate && _host.identity; }
  int rotateKey(uint32_t job, const char** err);   // as rotationRun
  void keepRetired(mesh::LocalIdentity* old) { _old_id = old; }   // signs this result, then compute() wipes it
  const char* const* rotationRemoves() const { return _host.removed; }
  bool rotationKeepsChannels() const { return false; }
  JobService& jobs() { return _jobs; }
  Upd::UpdateService& updates() { return _updates; }
  // The channel nonce hello reports: the console and the broker session are one link each, and hold their own.
  const char* helloNonce() { return _auth.helloNonce(_on_mqtt ? _mqtt_nonce : _nonce); }
  const char* deviceIdHex() const { return _id_hex; }
  uint32_t epoch() const { return _epoch; }
  ConfigHost configHost();
  ChannelHost channelHost() { return _mgmt_slot.host(); }
  MgmtHost mgmtHost();
  RegionHost regionHost();
  bool hasRegions() const { return _host.regions != nullptr; }
  SubSet* currentSubs() { return _on_mqtt ? &_mqtt_subs : &_subs; }   // of the link whose request is being handled
  bool onBroker() const { return _on_mqtt; }
  uint32_t streamsProduced() const {
    return STREAMS_PRODUCED | (_env_ok ? (1u << SID_ENVIRONMENT) : 0) | (_loc_ok ? (1u << SID_LOCATION) : 0) |
           (_conn_write ? (1u << SID_CONNECTIVITY) : 0) | (_screen.available() ? (1u << SID_SCREEN) : 0) |
           (_rf_send ? (1u << SID_RF) : 0);
  }
  void attachScreen(DisplayDriver* d) { _screen.attach(d); }   // the screen stream, on a board whose display can be read
  uint8_t postureNow() const { return _host.posture(_host.user); }
  // The caller's audit identity (Posture::CALLER_*), as cli.run names it: the console, or the broker session.
  uint8_t auditCaller() const;
  ResetHost resetHost();
  NetProfileHost netHost() { return netProfileHost(cliRun, this, Cli::principalOf(_ctx) == Cli::P_CABLE); }
  void rebootSoon() { _reboot_at = millis() + (_on_lora ? LORA_REBOOT_MS : 1500); }
  void scheduleStream(int stream, uint32_t now) {
    _clock.scheduleNow(stream, now);
    if (stream == SID_RUNTIME && !_boot_sent) _boot_pending = true;
  }
  static bool streamAllow(void* self, uint8_t cls);
  // The debug stream and debug.list (DebugOps.h): null to allow, else the reason; a refusal is audited.
  static const char* debugAllow(void* self, uint8_t cls);
  void debugReplay() { _debug.replay(); }

private:
  static bool authorize(void* self, const OpEntry& op, const Request& req);
  static const char* denyReason(void* self);
  static int runSigned(void* user, const Cli::Context& ctx, const char* body, size_t len, char* out, size_t cap);
  int run(const Cli::Context& ctx, const char* msg, size_t len, char* out, size_t cap, ResultCache* cache);
  static bool cliRun(void* self, const char* line, char* reply, size_t cap);
  // Commit-or-revert: the hooks config.apply and the job table call.
  static bool confirmCable(void* self);
  static uint8_t confirmLineClass(void* self, const char* line);
  static void confirmRecordCaller(void* self, Job& j);
  static bool confirmRunAs(void* self, const Job& j, const char* line, char* reply, size_t cap);
  static bool confirmJobId(void* self, const Request& req, char* out, size_t cap);
  static bool jobRevert(void* self, Job& j);
  static bool jobConfirm(void* self, Job& j);
  static bool updSigned(void* self);
  static bool updClock(void* self, uint32_t* unix_s);
  static void updReboot(void* self);
  static bool jobClasses(void* self, uint8_t cls);
  static void jobChanged(void* self, const Job& j);
  mesh::LocalIdentity* _old_id = nullptr;   // the key identity.rotate retired: signs that one result, then is wiped
  MgmtSlot _mgmt_slot;
  ChannelHost _chan_host = {};
  uint8_t _public_fp[MGMT_FP_BYTES] = {0};
  static bool mgmtSlotFp(void* user, int slot, uint8_t out[MGMT_FP_BYTES]);
  static void mgmtKeyFp(void* user, const uint8_t key[CHANNEL_SECRET_BYTES], uint8_t out[MGMT_FP_BYTES]);
  static bool mgmtReadSlot(void* user, int slot, char name[CHANNEL_NAME_MAX + 1], uint8_t key[CHANNEL_SECRET_BYTES]);
  ConfirmHost _confirm = {};
  uint32_t _reboot_at = 0;     // a revert restored a key, or an update activated or reverted an image (0: none)
  static bool cliAllow(void* self, const char* line);
  void answer(Print& out);
public:
  // One request's work from the parse to the signed result (run on the nRF52 worker); returns the length written.
  int compute(char* res, char* small, size_t small_cap);
  static const size_t OUT_MAX = 1600;
private:
  void printLine(Print& out, const char* msg, size_t len);

  Host _host = {};
  char _id_hex[33] = {0};
  uint32_t _epoch = 0;
  char* _line = nullptr;       // allocated while a line is arriving
  size_t _len = 0;
  bool _collecting = false;
  bool _overflow = false;
  ResultCache* _cache = nullptr;
  Provenance _prov;            // signs every result and event while a record exists
  DeployAuth _auth;            // the Deployment record and the signed-request checks (shared with the Companion)
  JobService _jobs;            // config.apply with confirm creates the jobs (OPERATIONS.md 3.4)
  Upd::UpdateService _updates; // the update operations and their install (UPDATES.md sections 5 to 8)
  Cli::Context _ctx;           // the caller of the request being handled: the cable, or the signed principal on it
  const char* _deny = nullptr; // why authorize() refused, when it has a contract code for it
  char _nonce[33] = {0};       // the console's channel nonce (AUTHORITY.md section 7.1)
  LinkUnlock _unlock;          // the console's local unlock challenge and state (section 10). The console is the cable and
                               // has no link-drop signal: an unlock ends after 5 minutes (LinkUnlock::UNLOCK_MS) or at a reboot.
  static bool consoleUnlocked(void* self);
  static bool confirmReadSecret(void* self, const KeyDef& k, unsigned idx, char* out, size_t cap);
  static bool authProfileExists(void* self, uint8_t index);
  // The broker session, while the build has one: one more link beside the console.
  static void onLoraFrame(void* user, const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len,
                          const uint8_t* frame, size_t n);
  void loraTick(uint32_t now);
  // A bulk frame (LORA_UPDATES.md section 6): to the update transfer; the peer it came from is kept once the frame is accepted,
  // and is where the block answers go. `_bulk_cand` is the sender while its frame is in the transfer's hands.
#ifdef UPD_LORA
  void onBulkFrame(const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len, const uint8_t* frame, size_t n);
  static int updLoraAnswer(void* user, const uint8_t* answer, size_t n);
  BulkPeer _bulk_peer = {}, _bulk_cand = {};
  bool _bulk_in = false;
#endif
  LoraLink _lora;
  LoraLink::SendFn _lora_send = nullptr;
  DutyWaitFn _duty_wait = nullptr;
  void* _duty_user = nullptr;
  void* _lora_send_user = nullptr;
  bool _on_lora = false, _lora_channel = false;
  static bool loraChannelKey(void* user, uint8_t out[16]);
  static bool onLoraChannelFrame(void* user, const uint8_t* data, size_t n);
  void loraKeyRefresh();
  static bool loraPingOk(void* user);
  uint8_t _lora_key[16] = {0};   // the bound channel's key, read on the main pass: the mesh asks on each group packet
  bool _lora_key_ok = false, _lora_key_read = false, _lora_key_dirty = false;
  StandingService _standing;
  ReportSendFn _report_send = nullptr;
  void* _report_user = nullptr;
  static bool reportSend(void* user, uint8_t fields, const uint8_t* to, int slot, uint32_t* seq, uint8_t* built, size_t* built_len);
  static size_t reportPageBudget(void* user);
  static uint8_t reportProduced(void* user);
  static bool reportAirtimeOk(void* user);
  static uint32_t reportAirtimeWaitMs(void* user);
  static bool reportCanSend(void* user, const uint8_t* to, int slot);
  static bool reportMayRead(void* user);
  static const char* reportIssuer(void* user);
  static bool reportIssuerValid(void* user, const char* issuer);
  static uint32_t reportRandom(void* user);
  bool _on_mqtt = false;       // the request being handled came over the broker
  Cli::Context _link_ctx;      // its transport's own context, before any signature replaced it
  char _mqtt_nonce[33] = {0};
  LinkUnlock _mqtt_unlock;     // the broker has no cable: its unlock state never leaves cleared (the handshake refuses)
  SubSet _mqtt_subs;
  bool _mqtt_may_read = false;
  EventPublishFn _ev_publish = nullptr;
  SessionUpFn _ev_up = nullptr;
  ConnWriteFn _conn_write = nullptr;
  ConnSignatureFn _conn_sig = nullptr;
  uint32_t _conn_last = 0;
  static uint32_t authClock(void* self);
  // One event to the console, unless a request is being typed, and to the broker while it is subscribed.
  void emit(int stream, const char* ev, size_t n);
  bool mqttSubscribed() const;
  // The stream's seconds, when the clock knows them.
  uint32_t knownSeconds(bool* known);
  SubSet _subs;
  StreamClock _clock;
  bool writeStream(int stream, JsonWriter& w);
  static void onObserve(void* self, float snr, float rssi, const uint8_t* raw, int len, const Iface::ObserveInfo& info);
  static bool observeWanted(void* self);
  ObsLimiter _obs;
  bool _env_ok = false, _env_checked = false;
  bool _loc_ok = false;   // the build has a location provider (the location stream)
  void refreshEnvironment(uint32_t now);
  uint32_t _env_at = 0;
  void screenTick(uint32_t now);
  ScreenFeed _screen;
  LoopGap _gap;
  bool _boot_sent = false, _boot_pending = false;   // the runtime boot event: once per epoch
  LogFeed _logs;
  DebugFeed _debug;
  Print* _out = nullptr;   // the console, for events raised outside loop()
  // packet.transmit: one packet at a time, held here until the duty window lets it go now, so that its deadline is the
  // interface's to keep (a queued packet has none); its job ends transmitted, expired, failed or unknown.
  RawTxHost _raw = {};
  struct RawPending {
    bool active = false, submitted = false;
    bool held = false;       // the radio put the queued packet back to wait for airtime (onRawHeld)
    uint32_t held_until = 0; // when that wait ends
    mesh::Packet pkt;
    uint8_t hash[8];
    size_t raw_len = 0;
    uint32_t deadline = 0;   // the packet goes on air by then, or the job ends expired
    char job[Job::ID_CAP + 1] = {0};
  } _raw_p;
  uint32_t _raw_tokens = 0, _raw_tok_ms = 0;   // the rate: thousandths of a send
  bool _raw_tok_init = false;
  static const uint32_t RAW_RATE_PER_MIN = 6, RAW_BURST = 3, RAW_MIN_FREE = 8, RAW_SENT_GRACE_MS = 30000;
  bool rawTake(uint32_t now);
  void rawDropCancelled();
  void rawTick(uint32_t now);
  void rawFinish(uint8_t state, const char* outcome);
  // rf.request: the message being sent, a frame at a time, LORA_FRAME_GAP_MS apart; the replies, reassembled.
  RfSendFn _rf_send = nullptr;
  void* _rf_send_user = nullptr;
  LoraLink _rf;
  uint8_t* _rf_out = nullptr;
  size_t _rf_len = 0, _rf_off = 0;
  uint8_t _rf_to[32] = {0};
  uint8_t _rf_xid = 0, _rf_idx = 0, _rf_count = 0;
  uint32_t _rf_next = 0;
  void rfTick(uint32_t now);
};

}  // namespace Iface
