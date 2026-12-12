#pragma once

#ifdef ENABLE_MECON_IFACE
#include <helpers/iface/KeptReports.h>
#endif
#include <Arduino.h>   // needed for PlatformIO
#include <Mesh.h>
#include <helpers/PrefsBatch.h>

#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  #include <InternalFileSystem.h>
#elif defined(RP2040_PLATFORM)
  #include <LittleFS.h>
#elif defined(ESP32)
  #include <SPIFFS.h>
#endif

#include <helpers/ArduinoHelpers.h>
#include <helpers/StaticPoolPacketManager.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/IdentityStore.h>
#include <helpers/AdvertDataHelpers.h>
#include <helpers/TxtDataHelpers.h>
#include <helpers/CommonCLI.h>
#include <helpers/StatsFormatHelper.h>
#include <helpers/ClientACL.h>
#ifdef ENABLE_MECON_IFACE
  #include <helpers/iface/IdentityRotationFile.h>
  #include <helpers/iface/ResetOps.h>
  #include <helpers/iface/FmcPing.h>
#endif
#include <helpers/ReplyEchoGuard.h>
#include <helpers/RegionMap.h>
#include <helpers/RoutingPolicy.h>
#include <RTClib.h>
#include <target.h>

/* ------------------------------ Config -------------------------------- */

#ifndef FIRMWARE_BUILD_DATE
  #define FIRMWARE_BUILD_DATE   "3 Dec 2026"
#endif

#include <helpers/MeconVersion.h>

#ifndef FIRMWARE_VERSION
  #define FIRMWARE_VERSION   mecon::versionShort()
#endif

#ifndef LORA_FREQ
  #define LORA_FREQ   915.0
#endif
#ifndef LORA_BW
  #define LORA_BW     250
#endif
#ifndef LORA_SF
  #define LORA_SF     10
#endif
#ifndef LORA_CR
  #define LORA_CR      5
#endif
#ifndef LORA_TX_POWER
  #define LORA_TX_POWER  20
#endif

#ifndef ADVERT_NAME
  #define  ADVERT_NAME   "Test BBS"
#endif
#ifndef ADVERT_LAT
  #define  ADVERT_LAT  0.0
#endif
#ifndef ADVERT_LON
  #define  ADVERT_LON  0.0
#endif

#ifndef ADMIN_PASSWORD
  #define  ADMIN_PASSWORD  "password"
#endif

#ifndef MAX_UNSYNCED_POSTS
  #define MAX_UNSYNCED_POSTS    32
#endif

#ifndef SERVER_RESPONSE_DELAY
  #define SERVER_RESPONSE_DELAY   300
#endif

#ifndef TXT_ACK_DELAY
  #define TXT_ACK_DELAY     200
#endif

#define PACKET_LOG_FILE  "/packet_log"

#define MAX_POST_TEXT_LEN    (160-9)

struct PostInfo {
  mesh::Identity author;
  uint32_t post_timestamp;   // by OUR clock
  char text[MAX_POST_TEXT_LEN+1];
};

class MyMesh : public mesh::Mesh, public CommonCLICallbacks {
  FILESYSTEM* _fs;
  unsigned long next_local_advert, next_flood_advert;
  uint32_t advert_air_ms = 0;        // estimated airtime of this node's own advert, from the last one built
  uint32_t advert_air_total_ms = 0;  // own adverts' estimated airtime since boot, for `get dutycycle`
  uint32_t advertSpacingMs(uint32_t configured_ms);
  void sendOwnAdvert(bool flood);
  bool _logging;
  bool region_load_active;
  NodePrefs _prefs;
  TransportKeyStore key_store;
  RegionMap region_map, temp_map;
  ClientACL acl;
#ifdef ENABLE_MECON_IFACE
  Iface::RoleRotation<FILESYSTEM> _rotation;
  Iface::FmcPing _fmc;
  bool dropOldKeyState();
  static bool rotSaveKey(void* u, const mesh::LocalIdentity& id);
  static bool rotDrop(void* u);
#endif
  ReplyEchoGuard _reply_echo;
  CommonCLI _cli;
  unsigned long dirty_contacts_expiry;
  uint8_t reply_data[MAX_PACKET_PAYLOAD];
  unsigned long next_push;
  uint16_t _num_posted, _num_post_pushes;
  int next_client_idx;  // for round-robin polling
  int next_post_idx;
  PostInfo posts[MAX_UNSYNCED_POSTS];   // cyclic queue
  CayenneLPP telemetry;
  RegionEntry* load_stack[8];
  RegionEntry* recv_pkt_region;
  TransportKey default_scope;
  unsigned long set_radio_at, revert_radio_at;
  float radio_freq = 0, radio_bw = 0;   // as applied to the radio
  uint8_t radio_sf = 0, radio_cr = 0;   // likewise
  float pending_freq;
  float pending_bw;
  uint8_t pending_sf;
  uint8_t pending_cr;
  int  matching_peer_indexes[MAX_CLIENTS];

  void addPost(ClientInfo* client, const char* postData);
  void storePost(const mesh::Identity& author, const char* postData);
  void pushPostToClient(ClientInfo* client, PostInfo& post);
  uint8_t getUnsyncedCount(ClientInfo* client);
  bool processAck(const uint8_t *data);
  mesh::Packet* createSelfAdvert();
  File openAppend(const char* fname);
  int handleRequest(ClientInfo* sender, uint32_t sender_timestamp, uint8_t* payload, size_t payload_len);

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

  void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) override;
  void logRx(mesh::Packet* pkt, int len, float score) override;
  void logTx(mesh::Packet* pkt, int len) override;
  void logTxFail(mesh::Packet* pkt, int len) override;

  int calcRxDelay(float score, uint32_t air_time) const override;
  const char* getLogDateTime() override;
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

  mesh::DispatcherAction onRecvPacket(mesh::Packet* pkt) override;

  bool allowPacketForward(const mesh::Packet* packet) override;
  void onAnonDataRecv(mesh::Packet* packet, const uint8_t* secret, const mesh::Identity& sender, uint8_t* data, size_t len) override;
  int searchPeersByHash(const uint8_t* hash) override ;
  void getPeerSharedSecret(uint8_t* dest_secret, int peer_idx) override;
  void onPeerDataRecv(mesh::Packet* packet, uint8_t type, int sender_idx, const uint8_t* secret, uint8_t* data, size_t len) override;
  bool onPeerPathRecv(mesh::Packet* packet, int sender_idx, const uint8_t* secret, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len) override;
  void onAckRecv(mesh::Packet* packet, uint32_t ack_crc) override;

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

  void sendFloodReply(mesh::Packet* packet, unsigned long delay_millis, uint8_t path_hash_size);

public:
#ifdef ENABLE_MECON_IFACE
  bool loraReply(const uint8_t* key, const uint8_t* secret, const uint8_t* path, uint8_t path_len, const uint8_t* frame, size_t n,
                 bool flood_ok);
  bool loraChannelReply(const uint8_t* to_key, const uint8_t* frame, size_t n);
  bool fmcMay() const;
  void fmcTick();   // the answer to a ping on the management channel, when due
  bool reportSend(const uint8_t* to, int slot, const uint8_t* bytes, size_t n);
#endif
  MyMesh(mesh::MainBoard& board, mesh::Radio& radio, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::MeshTables& tables);

  void begin(FILESYSTEM* fs);
  void addSystemPost(const char* postData);
  // Inventory counts for the device interface's telemetry (docs/contract/TELEMETRY.md).
  int clientCount() const { return acl.getNumClients(); }
  int clientCapacity() const { return MAX_CLIENTS; }

  const char* getFirmwareVer() override { return mecon::versionFull(); }
  const char* getBuildDate() override { return FIRMWARE_BUILD_DATE; }
  const char* getRole() override { return "room_server"; }
  const char* getNodeName() { return _prefs.node_name; }
  NodePrefs* getNodePrefs() {
    return &_prefs;
  }

  // An ACL change still waiting for its lazy save (dirty_contacts_expiry) is saved before a CLI reboot or power-off.
  void beforeGoingDown() override {
#ifdef ENABLE_MECON_IFACE
    Iface::KeptReports::flushAll();   // reports still waiting for their write (nRF52)
#endif
    if (dirty_contacts_expiry) { acl.save(_fs, MyMesh::saveFilter); dirty_contacts_expiry = 0; }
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
  // log.read: up to cap bytes of the packet log from offset, the whole file's size in *size; -1 when there is no log.
  int readLog(uint32_t offset, uint8_t* buf, size_t cap, uint32_t* size);
  void guessClockForReboot() { getRTCClock()->setGuess(1715770351); }   // clkreboot's clock, as the CLI sets it
  void setTxPower(int8_t power_dbm) override;
  bool setRxBoostedGain(bool enable) override;

  void formatNeighborsReply(char *reply) override {
    strcpy(reply, "not supported");
  }
  void formatStatsReply(char *reply) override;
  void formatRadioStatsReply(char *reply) override;
  void formatPacketStatsReply(char *reply) override;
  void startRegionsLoad() override;
  RegionMap& regions() { return region_map; }   // the device interface's region operations (OPERATIONS.md)
  ClientACL& clients() { return acl; }   // the remote-admin ACL, for acl.list and acl.put
  bool saveRegions() override;
  void onDefaultRegionChanged(const RegionEntry* r) override;

  mesh::LocalIdentity& getSelfId() override { return self_id; }

  static bool saveFilter(ClientInfo* client);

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
};
