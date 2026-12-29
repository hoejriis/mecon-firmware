#pragma once

#ifdef ENABLE_MECON_IFACE
#include <helpers/iface/KeptReports.h>
#endif
#include <Arduino.h>
#include <Mesh.h>
#include <helpers/PrefsBatch.h>
#include <RTClib.h>
#include <target.h>

#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  #include <InternalFileSystem.h>
#elif defined(RP2040_PLATFORM)
  #include <LittleFS.h>
#elif defined(ESP32)
  #include <SPIFFS.h>
  using File = fs::File;
#endif

#ifdef WITH_RS232_BRIDGE
#include "helpers/bridges/RS232Bridge.h"
#define WITH_BRIDGE
#endif

#ifdef WITH_ESPNOW_BRIDGE
#include "helpers/bridges/ESPNowBridge.h"
#define WITH_BRIDGE
#endif

#include <helpers/AdvertDataHelpers.h>
#include <helpers/ArduinoHelpers.h>
#include <helpers/ClientACL.h>
#ifdef ENABLE_MECON_IFACE
  #include <helpers/iface/IdentityRotationFile.h>
  #include <helpers/iface/ResetOps.h>
  #include <helpers/iface/FmcPing.h>
  #include <helpers/iface/RfRoute.h>
#endif
#include <helpers/ReplyEchoGuard.h>
#include <helpers/CommonCLI.h>
#include <helpers/IdentityStore.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/StaticPoolPacketManager.h>
#include <helpers/StatsFormatHelper.h>
#include <helpers/TxtDataHelpers.h>
#include <helpers/RegionMap.h>
#include <helpers/RoutingPolicy.h>
#include "RateLimiter.h"

#ifdef WITH_BRIDGE
extern AbstractBridge* bridge;
#endif

struct RepeaterStats {
  uint16_t batt_milli_volts;
  uint16_t curr_tx_queue_len;
  int16_t  noise_floor;
  int16_t  last_rssi;
  uint32_t n_packets_recv;
  uint32_t n_packets_sent;
  uint32_t total_air_time_secs;
  uint32_t total_up_time_secs;
  uint32_t n_sent_flood, n_sent_direct;
  uint32_t n_recv_flood, n_recv_direct;
  uint16_t err_events;                // was 'n_full_events'
  int16_t  last_snr;   // x 4
  uint16_t n_direct_dups, n_flood_dups;
  uint32_t total_rx_air_time_secs;
  uint32_t n_recv_errors;
};

struct NeighbourInfo {
  mesh::Identity id;
  uint32_t advert_timestamp;
  uint32_t heard_timestamp;
  int8_t snr; // multiplied by 4, user should divide to get float value
};

#ifndef FIRMWARE_BUILD_DATE
  #define FIRMWARE_BUILD_DATE   "3 Dec 2026"
#endif

#include <helpers/MeconVersion.h>

#ifndef FIRMWARE_VERSION
  #define FIRMWARE_VERSION   mecon::versionShort()
#endif

#define PACKET_LOG_FILE  "/packet_log"

class MyMesh : public mesh::Mesh, public CommonCLICallbacks {
  uint32_t _last_rx_ms = 0;
  bool _rx_seen = false;
  FILESYSTEM* _fs;
  unsigned long next_local_advert, next_flood_advert;
  uint32_t advert_air_ms = 0;        // estimated airtime of this node's own advert, from the last one built
  uint32_t advert_air_total_ms = 0;  // own adverts' estimated airtime since boot, for `get dutycycle`
  uint32_t advertSpacingMs(uint32_t configured_ms);
  void sendOwnAdvert(bool flood);
  bool _logging;
  NodePrefs _prefs;
  ClientACL  acl;
#ifdef ENABLE_MECON_IFACE
  Iface::RoleRotation<FILESYSTEM> _rotation;
  bool dropOldKeyState();
  static bool rotSaveKey(void* u, const mesh::LocalIdentity& id);
  static bool rotDrop(void* u);
#endif
  ReplyEchoGuard _reply_echo;
  CommonCLI _cli;
  uint8_t reply_data[MAX_PACKET_PAYLOAD];
  uint8_t reply_path[MAX_PATH_SIZE];
  uint8_t reply_path_len;
  TransportKeyStore key_store;
  RegionMap region_map, temp_map;
  RegionEntry* load_stack[8];
  RegionEntry* recv_pkt_region;
  bool recv_pkt_neutral;          // this packet is a scoped flood no configured region matches, let through by region.neutral
  uint32_t n_neutral_forwarded;   // floods forwarded only because of region.neutral, since boot
  TransportKey default_scope;
  uint32_t last_read_time;
  RateLimiter discover_limiter, anon_limiter;
  uint32_t pending_discover_tag;
  unsigned long pending_discover_until;
  bool region_load_active;
  unsigned long dirty_contacts_expiry;
#if MAX_NEIGHBOURS
  NeighbourInfo neighbours[MAX_NEIGHBOURS];
#endif
  CayenneLPP telemetry;
  unsigned long set_radio_at, revert_radio_at;
  float radio_freq = 0, radio_bw = 0;   // as applied to the radio
  uint8_t radio_sf = 0, radio_cr = 0;   // likewise
  float pending_freq;
  float pending_bw;
  uint8_t pending_sf;
  uint8_t pending_cr;
  int  matching_peer_indexes[MAX_CLIENTS + 1];   // the ACL's matches, and the rf.request target (RF_PEER)
#if defined(WITH_RS232_BRIDGE)
  RS232Bridge bridge;
#elif defined(WITH_ESPNOW_BRIDGE)
  ESPNowBridge bridge;
#endif

  void putNeighbour(const mesh::Identity& id, uint32_t timestamp, float snr);
  uint8_t handleLoginReq(const mesh::Identity& sender, const uint8_t* secret, uint32_t sender_timestamp, const uint8_t* data, bool is_flood);
  uint8_t handleAnonRegionsReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data, size_t data_len);
  uint8_t handleAnonOwnerReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data, size_t data_len);
  uint8_t handleAnonClockReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data, size_t data_len);
  int handleRequest(ClientInfo* sender, uint32_t sender_timestamp, uint8_t* payload, size_t payload_len);
  int handleRequest(ClientInfo *sender, uint32_t sender_timestamp, uint8_t req_type, uint8_t *payload, size_t payload_len);
  mesh::Packet* createSelfAdvert();

  File openAppend(const char* fname);
  bool isLooped(const mesh::Packet* packet, const uint8_t max_counters[]);
  bool telemHasChanged(ClientInfo* c);

protected:
#ifdef ENABLE_MECON_IFACE
  int searchChannelsByHash(const uint8_t* hash, mesh::GroupChannel channels[], int max_matches) override;
  void onGroupDataRecv(mesh::Packet* packet, uint8_t type, const mesh::GroupChannel& channel, uint8_t* data, size_t len) override;
#endif
  float getAirtimeBudgetFactor() const override {
    return _prefs.airtime_factor;
  }
  // the channel last applied to the radio (not merely stored in prefs), for the regulatory duty-cycle floor
  bool getRadioChannel(float& freq_mhz, float& bw_khz) const override {
    freq_mhz = radio_freq; bw_khz = radio_bw;
    return radio_freq > 0;
  }
  bool getRadioModulation(uint8_t& sf, uint8_t& cr) const override {
    sf = radio_sf; cr = radio_cr;
    return radio_sf > 0;
  }

  bool allowPacketForward(const mesh::Packet* packet) override;
  const char* getLogDateTime() override;
  void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) override;

  void logRx(mesh::Packet* pkt, int len, float score) override;
  void logTx(mesh::Packet* pkt, int len) override;
  void logTxFail(mesh::Packet* pkt, int len) override;
  int calcRxDelay(float score, uint32_t air_time) const override;

  uint32_t getRetransmitDelay(const mesh::Packet* packet) override;
  uint32_t getDirectRetransmitDelay(const mesh::Packet* packet) override;

  int getInterferenceThreshold() const override {
    return _prefs.interference_threshold;
  }
  bool getCADEnabled() const override {
    return _prefs.cad_enabled;
  }
  int getAGCResetInterval() const override {
    return ((int)_prefs.agc_reset_interval) * 4000;   // milliseconds
  }
  uint8_t getExtraAckTransmitCount() const override {
    return _prefs.multi_acks;
  }

#if ENV_INCLUDE_GPS == 1
  void applyGpsPrefs() {
    if (sensors.getSettingByKey("gps_interval") != nullptr) {
      // gps_interval was introduced only for EnvironmentSensorManager
      // and has little interest ... kept only as a legacy
      char interval[11];
      snprintf(interval, sizeof(interval), "%lu", (unsigned long)_prefs.gps_interval);
      sensors.setSettingValue("gps_interval", interval);
    }
    _prefs.getGpsPrefs()->apply(sensors);
  }
#endif

  mesh::DispatcherAction onRecvPacket(mesh::Packet* pkt) override;

  void onAnonDataRecv(mesh::Packet* packet, const uint8_t* secret, const mesh::Identity& sender, uint8_t* data, size_t len) override;
  int searchPeersByHash(const uint8_t* hash) override;
  void getPeerSharedSecret(uint8_t* dest_secret, int peer_idx) override;
  void onAdvertRecv(mesh::Packet* packet, const mesh::Identity& id, uint32_t timestamp, const uint8_t* app_data, size_t app_data_len);
  void onPeerDataRecv(mesh::Packet* packet, uint8_t type, int sender_idx, const uint8_t* secret, uint8_t* data, size_t len) override;
  bool onPeerPathRecv(mesh::Packet* packet, int sender_idx, const uint8_t* secret, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len) override;
  void onControlDataRecv(mesh::Packet* packet) override;

  void sendFloodReply(mesh::Packet* packet, unsigned long delay_millis, uint8_t path_hash_size);

public:
  // When a LoRa packet was last received (millis), for the front page; false before the first.
  bool lastRx(uint32_t* ms) const { if (_rx_seen) *ms = _last_rx_ms; return _rx_seen; }
#ifdef ENABLE_MECON_IFACE
  bool loraReply(const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len, const uint8_t* frame, size_t n,
                 bool flood_ok);
  bool loraChannelReply(const uint8_t* to_key, const uint8_t* frame, size_t n);
  bool fmcMay() const;
  void fmcTick();   // the answer to a ping on the management channel, when due
  bool reportSend(const uint8_t* to, int slot, const uint8_t* bytes, size_t n);
  // packet.transmit (#537): the seen table, the pool and the duty window as the interface needs them, and the send.
  bool rawSeen(const mesh::Packet& p) { return getTables()->wasSeen(&p); }
  bool rawSend(const mesh::Packet& p);
  bool rawCancel(const uint8_t* hash);   // takes the queued packet with this hash out of the send queue
  int rawFreePackets() const { return _mgr->getFreeCount(); }
  uint32_t rawAirtimeMs(size_t raw_len) { return _radio->getEstAirtimeFor((int)raw_len); }
  // Until `frames` packets of `bytes` fit the duty window if nothing else is sent: 0 now, 0xFFFFFFFF never (LoraLink.h DutyWaitFn).
  uint32_t dutyWaitFor(size_t bytes, unsigned frames) {
    const uint64_t need = (uint64_t)_radio->getEstAirtimeFor((int)bytes) * frames;
    return getDutyWaitMs(need > 0xFFFFFFFEull ? 0xFFFFFFFEu : (uint32_t)need);
  }
  typedef void (*RawTxDoneFn)(void* user, const mesh::Packet* p, bool ok);
  void setRawTxDone(RawTxDoneFn fn, void* user) { _raw_done = fn; _raw_done_user = user; }
  typedef void (*RawHeldFn)(void* user, const mesh::Packet* p, uint32_t wait_ms);
  void setRawHeld(RawHeldFn fn, void* user) { _raw_held = fn; _raw_held_user = user; }
  void onDutyHold(mesh::Packet* packet, uint32_t wait_ms) override;
  // rf.request (ConsoleIface::setRfSend): one request frame to a node, as an anonymous request datagram, zero-hop or by flood
  // as Iface::RfRoute decides. The node becomes the relay peer, whose reply datagrams this mesh opens and hands to fn.
  bool rfSend(const uint8_t* to, const uint8_t* frame, size_t n);
  typedef void (*RfReplyFn)(void* user, const uint8_t* key, const uint8_t* frame, size_t n);
  void setRfReply(RfReplyFn fn, void* user) { _rf_reply = fn; _rf_reply_user = user; }
#endif
  MyMesh(mesh::MainBoard& board, mesh::Radio& radio, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::MeshTables& tables);

  void begin(FILESYSTEM* fs);
  void sendNodeDiscoverReq();
  // neighbour.list: heard neighbour idx, newest first as `neighbors` orders them; false past the last.
  bool neighbourAt(int idx, uint8_t key[32], uint32_t* heard_ago_s, int8_t* snr4);
  // log.read: up to cap bytes of the packet log from offset, the whole file's size in *size; -1 when there is no log.
  int readLog(uint32_t offset, uint8_t* buf, size_t cap, uint32_t* size);
  void guessClockForReboot() { getRTCClock()->setGuess(1715770351); }   // clkreboot's clock, as the CLI sets it
  // Inventory counts for the device interface's telemetry (docs/contract/TELEMETRY.md).
  int neighbourCount() const {
    int n = 0;
#if MAX_NEIGHBOURS
    for (int i = 0; i < MAX_NEIGHBOURS; i++) if (neighbours[i].heard_timestamp) n++;
#endif
    return n;
  }
  int neighbourCapacity() const {
#if MAX_NEIGHBOURS
    return MAX_NEIGHBOURS;
#else
    return 0;
#endif
  }
  int clientCount() const { return acl.getNumClients(); }
  int clientCapacity() const { return MAX_CLIENTS; }
  const char* getFirmwareVer() override { return mecon::versionFull(); }
  const char* getBuildDate() override { return FIRMWARE_BUILD_DATE; }
  const char* getRole() override { return "repeater"; }
  const char* getNodeName() { return _prefs.node_name; }
  NodePrefs* getNodePrefs() {
    return &_prefs;
  }
  bool isHiddenNode() const {
    return _prefs.advert_interval == 0 && _prefs.flood_advert_interval == 0;
  }

  // An ACL change still waiting for its lazy save (dirty_contacts_expiry) is saved before a CLI reboot or power-off.
  void beforeGoingDown() override {
#ifdef ENABLE_MECON_IFACE
    Iface::KeptReports::flushAll();   // reports still waiting for their write (nRF52)
#endif
    if (dirty_contacts_expiry) { acl.save(_fs); dirty_contacts_expiry = 0; }
  }
  static void savePrefsNow(void* self) { static_cast<MyMesh*>(self)->savePrefs(); }
  void savePrefs() override {
    if (PrefsBatch::defer(savePrefsNow, this)) return;   // config.apply: once, at its end
    _cli.savePrefs(_fs);
  }

  void sendFloodScoped(const TransportKey& scope, mesh::Packet* pkt, uint32_t delay_millis, uint8_t path_hash_size);

  // CommonCLICallbacks
  void applyTempRadioParams(float freq, float bw, uint8_t sf, uint8_t cr, int timeout_mins) override;
  bool formatFileSystem() override;
#ifdef ENABLE_MECON_IFACE
  bool resetScope(Iface::ResetScope s, uint8_t caller);
#endif
  void sendSelfAdvertisement(int delay_millis, bool flood) override;
  void updateAdvertTimer() override;
  void updateFloodAdvertTimer() override;

  void setLoggingOn(bool enable) override { _logging = enable; }

  void eraseLogFile() override {
    _fs->remove(PACKET_LOG_FILE);
  }

  void dumpLogFile() override;
  void setTxPower(int8_t power_dbm) override;
  void formatNeighborsReply(char *reply) override;
  void removeNeighbor(const uint8_t* pubkey, int key_len) override;
  void formatStatsReply(char *reply) override;
  void formatRadioStatsReply(char *reply) override;
  void formatPacketStatsReply(char *reply) override;
  void startRegionsLoad() override;
  RegionMap& regions() { return region_map; }   // the device interface's region operations (OPERATIONS.md)
  ClientACL& clients() { return acl; }   // the remote-admin ACL, for acl.list and acl.put
  bool saveRegions() override;
  void onDefaultRegionChanged(const RegionEntry* r) override;

  mesh::LocalIdentity& getSelfId() override { return self_id; }

  void saveIdentity(const mesh::LocalIdentity& new_id) override;
  bool saveKey(const mesh::LocalIdentity& new_id);
#ifdef ENABLE_MECON_IFACE
  // identity.rotate (AUTHORITY.md section 11): the shared steps, this role's drop.
  Iface::RoleRotation<FILESYSTEM>& rotation() { return _rotation; }
  void rotationBegin();
  int rotateIdentity(const char* device_id_hex, uint32_t job_id, const char** err);
#endif
  void clearStats() override;

  void handleCommand(uint32_t sender_timestamp, char* command, char* reply);
  void loop();

#if defined(WITH_BRIDGE)
  void setBridgeState(bool enable) override {
    if (enable == bridge.isRunning()) return;
    if (enable)
    {
      bridge.begin();
    }
    else 
    {
      bridge.end();
    }
  }

  void restartBridge() override {
    if (!bridge.isRunning()) return;
    bridge.end();
    bridge.begin();
  }
#endif

  // To check if there is pending work
  bool hasPendingWork() const;

  bool setRxBoostedGain(bool enable) override;

  #if defined(USE_LR2021)
  virtual bool configSideDetectors(const uint8_t sideDetSFs[], uint8_t num, float bw) override;
  #endif

#ifdef ENABLE_MECON_IFACE
  RawTxDoneFn _raw_done = nullptr;
  RawHeldFn _raw_held = nullptr;
  void* _raw_held_user = nullptr;
  Iface::FmcPing _fmc;
  void* _raw_done_user = nullptr;
  static const int RF_PEER = -2;   // in matching_peer_indexes: the relay peer, no ACL entry
  bool _rf_peer = false;
  uint8_t _rf_peer_key[PUB_KEY_SIZE];
  uint8_t _rf_peer_secret[PUB_KEY_SIZE];
  Iface::RfRoute _rf_route;
  RfReplyFn _rf_reply = nullptr;
  void* _rf_reply_user = nullptr;
  bool rfReplyFrom(const uint8_t* key, uint8_t type, const uint8_t* data, size_t len);
#endif
};
