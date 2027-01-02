#pragma once
// The device interface on the Companion (docs/contract/DEVICE_INTERFACE.md): CMD_MECON (0x7F) frames over USB and
// BLE are reassembled per transport, dispatched through the interface core (src/helpers/iface/) with the caller's
// real context, and the results are queued per transport and handed out one frame per loop pass.
#if defined(ENABLE_MECON_IFACE) && (!defined(MAX_GROUP_CHANNELS) || MAX_GROUP_CHANNELS < 1)
  #error "ENABLE_MECON_IFACE on a Companion needs MAX_GROUP_CHANNELS of 1 or more: the interface offers the channel operations"
#endif
#include <helpers/iface/NetProfileOps.h>
#include <stddef.h>
#include <stdint.h>
#include <helpers/iface/IfaceDispatch.h>
#include <helpers/iface/IfaceConfig.h>
#include <helpers/iface/ChannelOps.h>
#include <helpers/iface/ContactOps.h>
#include <helpers/iface/IdentityRotation.h>
#include <helpers/iface/InboxOps.h>
#include <helpers/iface/MessageOps.h>
#include <helpers/iface/MgmtChannel.h>
#include <helpers/iface/ScopeOps.h>
#include <helpers/iface/ResetOps.h>
#include <helpers/iface/KeyExportOps.h>
#include <helpers/iface/IfaceFrames.h>
#include <helpers/iface/Streams.h>
#include <helpers/iface/DebugOps.h>
#include <helpers/cli/CliPolicy.h>
#include <helpers/AuditLog.h>
#include <helpers/iface/DeployAuth.h>
#include <helpers/iface/CableLine.h>
#include <helpers/iface/LoraLink.h>
#include <helpers/iface/LoraDispatch.h>
#include <helpers/iface/FmcPing.h>
#include <helpers/iface/Provenance.h>
#include <helpers/iface/ScreenFeed.h>
#include <helpers/iface/StandingOps.h>
#include <helpers/iface/JobService.h>
#include <helpers/updates/UpdService.h>

class MyMesh;
class BaseSerialInterface;
class DataStore;

// The Companion's DataStore as the Deployment record's file store (the shared layer in helpers/iface/DeployAuth).
class DataStoreCopies : public Dep::CopyStore {
public:
  void set(DataStore* s) { _s = s; }
  bool read(int slot, uint8_t* buf, size_t cap, size_t* len, bool* exists, Dep::StoreFile which) override;
  bool write(int slot, const uint8_t* frame, size_t len, Dep::StoreFile which) override;
  bool removeBoth(int newer_slot, Dep::StoreFile which) override;
private:
  DataStore* _s = nullptr;
};

#define CMD_MECON 0x7F   // the one Companion code the interface uses, both directions

// The cable's receive ring on an ESP32 Companion (main.cpp sets it). A request whose frames fit it whole arrives whole
// however long a loop pass holds the port; hello reports what fits as limits.rx_bytes. 2 KB on a UART (a Heltec V3: a
// 4.6 KB ring cost more heap than the board has, #519); a board with native USB sets its own (the Heltec V4: 4,608).
#if defined(ESP32) && !defined(MECON_IFACE_SERIAL_RX)
  #define MECON_IFACE_SERIAL_RX 2048
#endif

class MeconIface {
public:
  // epoch_saved: false when this boot's epoch could not be written, so it may repeat and nothing is signed (AUTHORITY.md 3.4).
  void begin(MyMesh* mesh, const uint8_t device_id[16], uint32_t epoch, bool epoch_saved);
  // One CMD_MECON frame from the transport the current command arrived on (called while the reply is bound to it).
  void onFrame(const BaseSerialInterface* src, const uint8_t* frame, size_t len, uint32_t now);
  // Hands out pending frames, at most one per transport per call, and drops stale partial messages.
  void loop(uint32_t now);
  bool curLinkIsCable() const;   // the request being handled came over the cable
  bool rxPartial() const;    // a request is part-way through arriving on some link
  // One request envelope from the MQTT session (its context built by the controller); writes the result envelope and
  // returns its length.
  size_t onMqtt(const Cli::Context& ctx, const uint8_t* msg, size_t len, char* out, size_t cap);
  // How events reach the MQTT session (set by main.cpp on MQTT builds): publish one event envelope on the stream's
  // topic, and whether a session is up. A subscription made over MQTT lapses with the session.
  typedef bool (*EventPublishFn)(const char* stream, const char* payload, size_t len);
  typedef bool (*SessionUpFn)();
  void setMqttEvents(EventPublishFn publish, SessionUpFn up) { _ev_publish = publish; _ev_up = up; }

  // Subscriptions (Streams.h, TELEMETRY.md): one set per transport, and one for the MQTT session.
  static const uint32_t STREAMS_PRODUCED = (1u << Iface::SID_HEALTH) | (1u << Iface::SID_RADIO) |
                                           (1u << Iface::SID_POWER) | (1u << Iface::SID_RUNTIME) |
                                           (1u << Iface::SID_OBSERVATIONS) | (1u << Iface::SID_INVENTORY) |
                                           (1u << Iface::SID_LOGS) | (1u << Iface::SID_RF) | (1u << Iface::SID_DEBUG);
public:
  Iface::Status rfRequest(Iface::OpContext& c);
  Iface::Status rfBulk(Iface::OpContext& c);     // rf.bulk and rf.status: LORA_UPDATES.md section 6
  Iface::Status rfStatus(Iface::OpContext& c);
  uint32_t eventsDropped() const;
  void onRfReply(const uint8_t* key, const uint8_t* frame, size_t n);
  void writeRfCounts(Iface::JsonWriter& w) const;
  void writeLoraTrace(Iface::JsonWriter& w) const;   // lora.trace (#542)
  bool onLora() const { return _on_lora; }
  bool onLoraChannel(int slot, const uint8_t* data, size_t n);
  // A text heard on a channel slot: a ping on the bound management channel of an enrolled device is answered (MANAGEMENT_CHANNEL.md section 7).
  void onChannelText(int slot, const char* text);
  void onRfReport(const uint8_t* key, size_t key_len, const uint8_t* bytes, size_t n);
  Iface::StandingService& standing() { return _standing; }
  const Iface::LoraLink& lora() const { return _lora; }
  uint8_t postureNow() const;
  // A cable on an enrolled device in Hardened with no local unlock on this link (AUTHORITY.md section 9).
  bool cableLocked(const BaseSerialInterface* src, const Cli::Context& c);
  Iface::ResetHost resetHost();
  Iface::NetProfileHost netHost() {
    return Iface::netProfileHost(cliRun, this, Cli::principalOf(_ctx) == Cli::P_CABLE);
  }
  int (*_ble_bonds)() = nullptr;
  void rebootSoon() { _reboot_at = millis() + (_on_lora ? Iface::LORA_REBOOT_MS : 1500); }
  Iface::SubSet* currentSubs();   // the set of the transport whose request is being handled
  // The connectivity stream, on builds with a network (set by main.cpp, which owns the controllers): write writes the
  // stream's data; signature changes whenever a link changes state, which sends an event at once.
  typedef void (*ConnWriteFn)(Iface::JsonWriter& w);
  typedef uint64_t (*ConnSignatureFn)();
  // ble.bonds: the BLE stack's bond count, -1 when the stack is not running. Set by a build with BLE.
  void setBleBonds(int (*count)()) { _ble_bonds = count; }
  int (*bleBonds() const)() { return _ble_bonds; }
  void setConnectivity(ConnWriteFn write, ConnSignatureFn signature) {
    _conn_write = write;
    _conn_sig = signature;
  }
  uint32_t streamsProduced() const {
    return STREAMS_PRODUCED | (_conn_write ? (1u << Iface::SID_CONNECTIVITY) : 0) |
           (_env_ok ? (1u << Iface::SID_ENVIRONMENT) : 0) | (_loc_ok ? (1u << Iface::SID_LOCATION) : 0) |
           (_screen.available() ? (1u << Iface::SID_SCREEN) : 0);
  }
  void attachScreen(DisplayDriver* d) { _screen.attach(d); }   // the screen stream, on a board whose display can be read
  void scheduleStream(int stream, uint32_t now) {
    _clock.scheduleNow(stream, now);
    if (stream == Iface::SID_RUNTIME && !_boot_sent) _boot_pending = true;
  }

  static bool streamAllow(void* self, uint8_t cls);   // may the caller of the request being handled use a stream of this class
  // The debug stream and debug.list (DebugOps.h): null to allow, else the reason; a refusal is audited.
  static const char* debugAllow(void* self, uint8_t cls);
  void debugReplay() { _debug.replay(); }
  MyMesh* mesh() const { return _mesh; }
  Iface::Status cliRunOp(Iface::OpContext& c);   // the cli.run operation (CliRunOps.h)
  Iface::ConfigHost configHost() { return Iface::ConfigHost{cliRun, cliAllow, this, nullptr, 0, &_confirm, [](void* u) { return static_cast<MeconIface*>(u)->onLora(); }}; }
  Iface::ChannelHost channelHost();   // the native channel table (channel.* operations)
  Iface::ContactHost contactHost();   // the native contact table (contact.* operations)
  Iface::MessageHost messageHost(bool create);   // message.* operations; create: make the outcome table if there is none
  Iface::MessageTable* messages() const { return _messages; }
  Iface::Inbox& inbox() { return _inbox; }   // inbox.* operations: the manager's copy of what the Companion receives
  Iface::InboxHost inboxHost();
  Iface::MgmtHost mgmtHost();         // the management channel binding (mgmt.channel.*; MeconMgmt.cpp)
  Iface::ScopeHost scopeHost();       // the default flood scope (scope.default.*; MeconMgmt.cpp)
  static bool scopeGet(void* user, char name[Iface::SCOPE_NAME_MAX + 1], uint8_t key[Iface::SCOPE_KEY_BYTES]);
  static bool scopeSet(void* user, const char* name, const uint8_t key[Iface::SCOPE_KEY_BYTES]);
  void channelsChanged() { _lora_bound_dirty = true; }   // a native frame wrote the channels: a binding can have gone stale
  const char* deviceIdHex() const { return _id_hex; }
  uint32_t epoch() const { return _epoch; }

  // ---- what the shared operations ask of a transport (SharedOps.h); ConsoleIface has the same
  // What a signed hello's body may fill before its list goes on a next page: the result limit (1,536 bytes), less the signature
  // (99), the op and counters it adds (about 60), the closing of the array and result and a `next` member.
  enum : size_t { HELLO_SIGNED_BUDGET = 1350 };
  static const Iface::OpEntry* transportOps(size_t* n);   // the operations of the Companion alone
  bool offers(Iface::Offer) const { return true; }        // rf.request and the continuity package: every Companion
  const uint8_t* nodeKey() const;
  const mesh::LocalIdentity* nodeIdentity() const;        // null: nothing is signed with it
  const char* roleName() const { return "companion"; }
  const char* hardwareName() const;
  void helloBeforeList(Iface::JsonWriter& w);             // hello's own members, before and after its capability list
  void helloAfterList(Iface::JsonWriter&) {}
  void writeStatusHealth(Iface::JsonWriter& w);
  void writeStatusMore(Iface::JsonWriter& w);             // status.get's own members
  uint32_t clockKnown();                                  // wall-clock seconds, 0 while the clock is not set
  const char* clockForward(uint32_t t, uint32_t* now);    // null once set, with the clock after it; else the error
  const char* advertise(bool flood);                      // null once sent; else the error
  Iface::KeyExportHost keyExportHost();
  bool mayReadChannels();
  void channelWritten();                                  // the channel table changed: a fresh inventory
  bool readRotation(char* text, size_t tcap, char* sig, size_t scap);
  bool rotates() const { return true; }
  int rotateKey(uint32_t job, const char** err);          // as rotationRun
  void keepRetired(mesh::LocalIdentity* old) { _old_id = old; }   // signs this result, then dispatch() wipes it
  const char* const* rotationRemoves() const;             // null-terminated: what the rotation dropped beside the key
  bool rotationKeepsChannels() const { return true; }

  // ---- the Deployment authority layer (docs/contract/AUTHORITY.md; MeconDeploy.cpp)
  // Loads the record and its sequence marks from storage; called once from begin(). No record leaves a standalone device
  // with no DepState at all.
  void deployLoad();
  // Loads the job table from its file and applies the boot rule, reverting a change that was not confirmed in time;
  // called once from MyMesh::begin() after the prefs are loaded and before the radio and the links start.
  void jobsLoad();
  void mgmtLoad();   // the binding record's files and the public channel's fingerprint; from jobsLoad()
  // The channel nonce hello reports on the current link: empty when the device holds no Deployment record.
  const char* helloNonce();
  // The job operations (OPERATIONS.md section 3): job.get, job.list, job.ack, job.cancel, job.confirm.
  Iface::JobService& jobs() { return _jobs; }
  Upd::UpdateService& updates() { return _updates; }
  // Whether the link of this serial interface holds a valid local unlock (AUTHORITY.md section 10); the CLI privilege
  // table takes it as Context.unlocked, for the cable link only.
  bool unlockedFor(const BaseSerialInterface* src);
  // An app has started a session on this serial interface. A USB serial link cannot say when it drops, so a new session is
  // the drop: the link's challenge and unlock are gone (section 10).
  void onNewSession(const BaseSerialInterface* src);
  // Whether the device holds a Deployment record, healthy or corrupt: an unsigned caller then changes nothing
  // (AUTHORITY.md section 9). The CLI privilege table takes it as Context.enrolled.
  bool enrolled() const { return _auth.enrolled(); }
  const mesh::LocalIdentity* delegatedIdentity(int n) const { return _auth.delegated(n); }   // the mesh tries a DM against each
  int delegatedChannel(int n) const { return _auth.delegatedChannel(n); }   // its local channel slot, -1 for none
  bool localChannel(int slot) const { return _auth.localChannel(slot); }    // a slot no send may use
  const Cli::Context& callerContext() const { return _ctx; }
  uint8_t auditCaller() const { return _caller; }   // the caller's audit identity (Posture::CALLER_*)
  const Iface::DeployAuth& authState() const { return _auth; }
  Iface::DeployAuth& auth() { return _auth; }
  void setRolesListener(Iface::DeployAuth::RolesListener f, void* user) { _auth.setRolesListener(f, user); }   // #218
  bool hasUnlockSecret() const { return _auth.hasUnlockSecret(); }
  // After a factory reset has formatted the storage: the provisioned marker goes with the record, and the state in
  // memory follows what is now stored.
  void onFactoryReset() { _auth.onFactoryReset(); }
  // The rescue console's rebuild must not unenrol (section 9, 11): the record's two copies, the marks' two copies and
  // the provisioned marker are read before it, and written back after. A null snapshot means something exists that
  // cannot be read; the rebuild is then refused.
  typedef Iface::DeployAuth::RecordSnapshot RecordSnapshot;
  RecordSnapshot* snapshotRecord() { return _auth.snapshotRecord(); }
  bool restoreMarker(const RecordSnapshot* s) { return _auth.restoreMarker(s); }
  bool restoreRecord(RecordSnapshot* s) { return _auth.restoreRecord(s); }
  static void freeSnapshot(RecordSnapshot* s) { Iface::DeployAuth::freeSnapshot(s); }

  static const size_t QUEUE_BYTES = 2048;   // per transport, allocated on its first message
  static const size_t RESULT_MAX = 1536;    // largest result an operation writes in one piece (pages above that)

private:
  struct Link {
    const BaseSerialInterface* src = nullptr;
    Iface::Reassembler rx;
    Iface::OutQueue* q = nullptr;
    Iface::SubSet subs;
    char nonce[33] = {0};                   // the channel nonce issued for this link (AUTHORITY.md section 7.1)
    Iface::LinkUnlock unlock;               // its local unlock challenge and state (section 10); cleared when the link drops
    bool incomplete_sent = false;           // the last "incomplete" answered on this link, and when
    uint32_t incomplete_ms = 0;
    bool may_read = false;                  // its last caller may read: it gets job events (OPERATIONS.md 3.1)
  };
  static const int LINKS = 4;               // USB, BLE, TCP and one spare

  // Every operation is decided by the CLI privilege table with the caller's real context (design section 6): an
  // interface request never gets more than the same caller's CLI line would.
  static bool authorize(void* mesh, const Iface::OpEntry& op, const Iface::Request& req);
  static bool cliRun(void* self, const char* line, char* reply, size_t cap);
  // Commit-or-revert (OPERATIONS.md 3.4; MeconDeploy.cpp): the hooks config.apply and the job table call.
  static bool confirmCable(void* self);
  static uint8_t confirmLineClass(void* self, const char* line);
  static bool confirmReadSecret(void* self, const Iface::KeyDef& k, unsigned idx, char* out, size_t cap);
  static void confirmRecordCaller(void* self, Iface::Job& j);
  static bool confirmRunAs(void* self, const Iface::Job& j, const char* line, char* reply, size_t cap);
  static bool confirmJobId(void* self, const Iface::Request& req, char* out, size_t cap);
  static bool jobRevert(void* self, Iface::Job& j);
  static bool jobConfirm(void* self, Iface::Job& j);
  static bool updSigned(void* self);
  static bool updClock(void* self, uint32_t* unix_s);
  static void updReboot(void* self);
  static bool jobClasses(void* self, uint8_t cls);
  static void jobChanged(void* self, const Iface::Job& j);
  bool _mqtt_may_read = false;
  static bool cliAllow(void* self, const char* line);
  static bool contGet(void* self, const uint8_t* key, Iface::ContactRec& out);
  static bool contNext(void* self, int& cursor, Iface::ContactRec& out);
  static Iface::ContactWrite contPut(void* self, const Iface::ContactRec& in);
  static int contRemove(void* self, const uint8_t* key);
  static int contProtect(void* self, const uint8_t* key, bool on);
  static bool chanGet(void* self, int slot, Iface::ChannelInfo& out);
  static bool chanSet(void* self, int slot, const char* name, const uint8_t* secret, int favourite);
  static int chanFind(void* self, const uint8_t* secret);
  static bool mgmtSlotFp(void* self, int slot, uint8_t out[Iface::MGMT_FP_BYTES]);
  static void mgmtKeyFp(void* self, const uint8_t* key, uint8_t out[Iface::MGMT_FP_BYTES]);
  static bool mgmtReadSlot(void* self, int slot, char name[Iface::CHANNEL_NAME_MAX + 1],
                           uint8_t key[Iface::CHANNEL_SECRET_BYTES]);
  Link* linkFor(const BaseSerialInterface* src, bool create);
  int dispatch(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg, size_t len, char* out, size_t cap);
  int dispatchNow(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg, size_t len, char* out, size_t cap);
  static void dispatchJob(void* job);
  int runDispatch(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg, size_t len, char* out, size_t cap,
                  Iface::ResultCache* cache);
  int dispatchInner(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg, size_t len, char* out, size_t cap);
  int dispatchSigned(const Cli::Context& ctx, uint8_t caller, Link* link, const char* msg, size_t len, char* out,
                     size_t cap);
  struct SignedRun;
  static int runSigned(void* user, const Cli::Context& ctx, const char* body, size_t len, char* out, size_t cap);
  static const char* denyReason(void* self);
  char* nonceOf(Link* link) { return link ? link->nonce : _mqtt_nonce; }
  bool queueResult(Link& l, const char* msg, size_t len);
  bool ensureQueue(Link& l);

  Link _links[LINKS];
  Iface::MessageTable* _messages = nullptr;   // allocated on the first message.send, or at begin() in Wi-Fi mode
  uint32_t _msg_ev_seq = 0;
  void tellMessages();
  // #621: a message.send outcome no reading link's queue could take yet waits as a job event does (JOB_PEND_MS, room
  // kept by applyHolds): told once by MessageTable, a dropped outcome was never told again.
  char* _msg_pend = nullptr;
  size_t _msg_pend_len = 0;
  uint32_t _msg_pend_until = 0;
  void msgPendingTick(uint32_t now);
  Iface::Inbox _inbox;
  uint32_t _inbox_ev_seq = 0, _inbox_told = 0;
  bool _inbox_tried = false;
  void tellInbox();
  void tellReaders(const char* ev_name, uint32_t seq, const char* data);
  Iface::ResultCache* _cache = nullptr;     // one for the device (design section 3), allocated on the first request, or at begin() in Wi-Fi mode
  MyMesh* _mesh = nullptr;
  Cli::Context _ctx;                        // the caller of the request being handled (a transport, or the broker)
  Link* _cur_link = nullptr;                // its transport, or nullptr for the broker
  Iface::SubSet _mqtt_subs;
  Iface::LinkUnlock _mqtt_unlock;           // the broker has no cable: its unlock state never leaves cleared (the handshake refuses)
  EventPublishFn _ev_publish = nullptr;
  SessionUpFn _ev_up = nullptr;
  Iface::StreamClock _clock;                // per stream per device: seq (design section 3) and pacing
  void streamTick(uint32_t now);
  static void onObserve(void* self, float snr, float rssi, const uint8_t* raw, int len, const Iface::ObserveInfo& info);
  static bool observeWanted(void* self);
  Iface::ObsLimiter _obs;
  Iface::LoopGap _gap;
  bool _boot_sent = false, _boot_pending = false;   // the runtime boot event: once per epoch
  Iface::LogFeed _logs;
  Iface::DebugFeed _debug;
  void drainDebug();   // beside drainLogs, for the same reason
  static const uint32_t DEBUG_WAIT_MS = 5000;
  uint32_t _debug_room_at = 0;   // when every link subscribed to the debug stream last had room for an event
  void sendEvent(int stream, const char* ev, size_t n);
  void drainLogs();
  // The inventory stream's snapshot (TELEMETRY.md): started when the stream is due (a new subscription, each period),
  // then one page per pass, at most INV_PAGES_PER_S a second, so a long contact list never holds the RF loop.
  void startInventory(uint32_t now);
  void inventoryTick(uint32_t now);
  // The LoRa link (LORA_MANAGEMENT.md): requests to this device, and rf.request's own requests to others with their replies.
  static void onLoraFrame(void* user, const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len,
                          const uint8_t* frame, size_t n);
  uint32_t dutyWaitFor(size_t packet_bytes, unsigned frames);
  static uint32_t loraDutyWait(void* user, size_t packet_bytes, unsigned frames);
  static bool loraSend(void* user, const Iface::LoraLink::Peer& p, const uint8_t* frame, size_t n, bool flood_ok);
  void loraTick(uint32_t now);
  void fmcTick(uint32_t now);
  bool fmcMay(int slot) const;   // enrolled, and slot is the bound management channel
  void rfTick(uint32_t now);
  // The target of a LoRa update transfer (LORA_UPDATES.md section 6): its bulk frames, and the answers back to their sender.
#ifdef UPD_LORA
  void onBulkFrame(const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len, const uint8_t* frame, size_t n);
  static int updLoraAnswer(void* user, const uint8_t* answer, size_t n);
  Iface::BulkPeer _bulk_peer = {}, _bulk_cand = {};
  bool _bulk_in = false;
#endif
  // The gateway (rf.bulk, rf.status): frames queued for one node, sent point to point through the duty window as its 80%
  // bulk ceiling allows. The queue is heap, held only while frames wait.
  struct BulkQueue {
    uint8_t to[32];
    uint8_t len[Iface::BULK_QUEUE_MAX];
    uint8_t data[Iface::BULK_QUEUE_MAX][Iface::BULK_ROOM];
    uint8_t head, n;
    uint32_t last_ms;   // when a frame last went out, or the first was queued
  };
  BulkQueue* _bq = nullptr;
  uint32_t _bulk_next = 0, _bulk_sent = 0, _bulk_dropped = 0, _bulk_answers = 0;
  uint8_t _bulk_to[32] = {0};   // the node frames were last sent to: the one whose block answers are relayed
  bool _bulk_to_valid = false;
  void bulkTick(uint32_t now);
  uint32_t bulkFrameMs() const;
  void bulkFigures(uint32_t* budget_ms, unsigned* queued) const;
  void writeBulkFigures(Iface::JsonWriter& w) const;
  void bulkClear();
 public:
  // A reply datagram that is a block answer from the node frames were sent to: out on the rf stream as it came (base64),
  // never decoded or changed. False for anything else, so the native reply path goes on.
  bool onBulkAnswer(const uint8_t* key, const uint8_t* data, size_t n);
 private:
  // An rf reply whose event no subscribed link's queue could take yet: held, as inventory pages are, rather than dropped
  // behind periodic events (#531). One at a time, for at most RF_PEND_MS; then a short queue-full event says it was lost.
  static const uint32_t RF_PEND_MS = 10000;
  bool rfFitsAll(size_t n) const;
  void rfPendingTick(uint32_t now);
  // A job event no reading link's queue could take yet: held like an rf reply, one at a time, for at most JOB_PEND_MS; a
  // newer event of the same job replaces it (its state is the newer). Lost after that, counted: job.get still has the state.
  static const uint32_t JOB_PEND_MS = 10000;
  static bool jobLink(const Link& l);   // a connected link whose last caller may read: it gets job events
  bool jobFitsAll(size_t n) const;
  void jobSend(const char* ev, size_t n);
  void jobPendingTick(uint32_t now);
  // Every link's queue keeps the room of the events held for it; lifted (false) while a held one is tried, so that two held
  // events never keep each other out.
  void applyHolds(bool on);
  void rfLost(const char* from, uint32_t xid, size_t size, uint32_t seq, const char* why);
  Iface::StandingService _standing;
  Iface::SnapStore* standingStore();
  Iface::KeptStore* keptStore();
  bool _standing_begun = false;
  static bool reportSend(void* user, uint8_t fields, const uint8_t* to, int slot, uint32_t* seq, uint8_t* built, size_t* built_len);
  static size_t reportPageBudget(void* user);
  static uint8_t reportProduced(void* user);
  static bool reportMayRead(void* user);
  static const char* reportIssuer(void* user);
  static bool reportIssuerValid(void* user, const char* issuer);
  static uint32_t reportRandom(void* user);
  static bool reportAirtimeOk(void* user);
  static uint32_t reportAirtimeWaitMs(void* user);
  static bool reportCanSend(void* user, const uint8_t* to, int slot);
  Iface::LoraLink _lora, _rf;
  Link _lora_link;
  bool _on_lora = false, _lora_channel = false;
  uint8_t* _rf_out = nullptr;   // the message rf.request is sending, and where it has got to
  size_t _rf_len = 0, _rf_off = 0;
  uint8_t _rf_to[32] = {0};
  uint8_t _rf_xid = 0, _rf_idx = 0, _rf_count = 0;
  int _rf_slot = -1;            // rf.request on this channel slot, or -1: point to point
  int _lora_slot = -1;          // the bound slot a channel reply goes out on
  int _lora_bound_slot = -1;    // the binding, read on the main pass
  bool _lora_bound_read = false, _lora_bound_dirty = false;
  Iface::FmcPing _fmc;
  uint32_t _rf_next = 0;
  uint32_t _rf_frames_in = 0, _rf_completed = 0;
  struct RfHeard { uint8_t xid, idx; uint32_t ms; };
  static const int RF_HEARD = 8;
  RfHeard _rf_heard[RF_HEARD] = {};
  int _rf_hnext = 0, _rf_hcount = 0;   // status.get's rf counts (#531)
  char* _rf_pend = nullptr;           // the held rf event (signed), and what is needed to report it lost
  size_t _rf_pend_len = 0, _rf_pend_size = 0;
  uint32_t _rf_pend_until = 0, _rf_pend_seq = 0, _rf_pend_xid = 0;
  char _rf_pend_from[65] = {0};
  char* _job_pend = nullptr;          // the held job event (signed), its job, and until when
  size_t _job_pend_len = 0;
  uint32_t _job_pend_until = 0;
  char _job_pend_id[Iface::Job::ID_CAP + 1] = {0};
  uint32_t _held_lost = 0;            // held events given up, or replaced by a newer state: in events_dropped
  void screenTick(uint32_t now);
  Iface::ScreenFeed _screen;
  static const size_t INV_DATA = 1000, INV_EVENT = 1500;   // a page, and its event: under the queue's and MQTT's limits
  static const uint32_t INV_PAGE_MS = 200;
  bool _inv_active = false;
  uint32_t _inv_snapshot = 0, _inv_part = 0, _inv_next = 0;
  int _inv_channel = 0;
  int _inv_cursor = 0;   // the contact store's cursor (record ids), kept between pages
  bool _inv_again = false;   // another snapshot is due once this one ends
  Cli::Context _link_ctx;   // the transport's own context of the request being handled (a signature replaces _ctx)
  ConnWriteFn _conn_write = nullptr;
  ConnSignatureFn _conn_sig = nullptr;
  uint64_t _conn_last = 0;
  bool _env_ok = false;          // the environment stream has something to report (sensors start after the mesh)
  bool _loc_ok = false;          // the build has a location provider (the location stream)
  bool _env_checked = false;
  void refreshEnvironment(uint32_t now);
  uint32_t _env_at = 0;
  bool writeStream(int stream, Iface::JsonWriter& w);
  uint8_t _caller = 0;                      // its audit identity (Posture::CALLER_*)
  Iface::Provenance _prov;                  // signs every result and event while a record exists (section 3.4)
  mesh::LocalIdentity* _old_id = nullptr;   // the key identity.rotate retired: signs that one result, then is wiped
  void sendSmall(Link& l, Iface::Status st, const char* error);
  void sendIncomplete(Link& l, uint32_t now);
  static const uint32_t INCOMPLETE_QUIET_MS = 1000;
  Iface::DeployAuth _auth;                  // the record, its marks and the signed-request checks (shared with the servers)
  DataStoreCopies _copies;
  Iface::JobService _jobs;                  // config.apply with confirm creates the jobs (OPERATIONS.md 3.4)
  Upd::UpdateService _updates;              // the update operations and their install (UPDATES.md sections 5 to 8)
  Iface::ConfirmHost _confirm = {};         // filled by jobsLoad(); until then nothing can be applied tentatively
  bool _jobs_booting = false;
  Iface::ChannelHost _chan_host = {};       // the table mgmtHost() hands out
  uint8_t _public_fp[Iface::MGMT_FP_BYTES] = {0};   // the public channel's key fingerprint, set by mgmtLoad()
  uint32_t _reboot_at = 0;                  // a revert restored a key, or an update activated or reverted an image (0: none)
  const char* _deny = nullptr;              // why authorize() refused, when it has a contract code for it
  char _mqtt_nonce[33] = {0};               // the MQTT session is one link
  char _id_hex[33] = {0};
  uint32_t _epoch = 0;
};
