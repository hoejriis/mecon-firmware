#include <Arduino.h>   // needed for PlatformIO
#include <helpers/BootGuard.h>
#include <helpers/HeapFloor.h>
#include <helpers/HeapWatch.h>
#include <helpers/BatterySleepRun.h>
#include <helpers/updates/UpdStageBench.h>
#include <helpers/AuditLog.h>
#include <helpers/BootTimes.h>
#include <helpers/BootPresence.h>
#include <Mesh.h>
#ifdef ESP32
  #include <helpers/esp32/SpiffsBoot.h>
#endif

#include "MyMesh.h"
#include <helpers/Posture.h>
#ifdef ENABLE_WIFI_INTERFACE
  #include <helpers/wifi/WifiController.h>
  #ifdef ENABLE_MQTT
    #include <helpers/mqtt/MqttController.h>
  #endif
#endif

// The front page: on this firmware's server screen (src/helpers/ui/server), which says so with MECON_UI_FRONT_PAGE. A board
// with a screen of its own (MeshCore 1.19.0's MeshPocket V2) keeps it as it is.
#if defined(DISPLAY_CLASS) && defined(MECON_UI_FRONT_PAGE)
  #define MECON_REPEATER_FRONT_PAGE
#endif

#ifdef MECON_REPEATER_FRONT_PAGE
  #include <helpers/ui/UsbHost.h>
  // ui_task itself is the board's (target.cpp)
  static uint32_t console_ms = 0;   // when the USB console last received a byte
  static bool console_seen = false;
  static void fillFront(FrontPage::State& st, char* broker, size_t cap);
#endif

#ifdef ETHERNET_ENABLED
  #define ETHERNET_CLI_BANNER "MeshCore Repeater CLI"
  #ifdef SIM_ETHERNET_CONSOLE
    #include <SimEthernetCLI.h>   // the simulated board: same interface, a loopback listener for the W5100S (variants/sim)
  #else
    #include <helpers/nrf52/EthernetCLI.h>
  #endif
#endif

StdRNG fast_rng;
SimpleMeshTables tables;

MyMesh the_mesh(board, radio_driver, *new ArduinoMillis(), fast_rng, rtc_clock, tables);

void halt() {
  while (1) ;
}

static char command[160];
static bool command_dropping = false;   // inside an over-long console line (#165)

#ifdef ENABLE_MECON_IFACE
  // The device interface on the console (docs/contract/DEVICE_INTERFACE.md section 7): "mecon> " lines.
  #include <helpers/iface/ConsoleIface.h>
  #include <helpers/iface/MgmtFsStore.h>
  #include <helpers/iface/KeptFsStore.h>
  #include <helpers/iface/DeviceMeta.h>
  #include <helpers/CryptoRNG.h>
  #include <helpers/deployment/DepFsStore.h>
  #include <helpers/iface/JobFsStore.h>
  #include <helpers/net/ServerNet.h>
  static Iface::ConsoleIface the_iface;
  static Dep::FsStore dep_store;   // the Deployment record's files, on the role's own file system
  static Iface::JobFsStore job_store;   // the job table (OPERATIONS.md section 3), on the same file system
  static Iface::SnapFsStore snap_store; // the commit-or-revert snapshot (OPERATIONS.md 3.4)
  static Iface::PathFsStore mgmt_slot_store("/mgmt_slot");       // the management channel (MANAGEMENT_CHANNEL.md section 6)
  static Iface::PathFsStore mgmt_record_store("/mgmt_channel");
  static Iface::PathFsStore mgmt_snap_store("/mgmt_snap");
  static Iface::PathFsStore region_snap_store("/region_snap");   // a pending region change's copy of the map
  static Iface::PathFsStore standing_store("/standing");
  static Iface::KeptFsStore kept_store;   // reports kept for later (TELEMETRY.md)
  static Iface::PathFsStore cont_blob_store("/mecon_cont");   // the Deployment continuity package (AUTHORITY 10a)
  static Iface::PathFsStore cont_key_store("/mecon_contk");   // and its wrapping key, kept apart   // the standing instructions (OPERATIONS.md)
  static bool ifaceRegionsSave(void*) { return the_mesh.saveRegions(); }
  static void ifaceRegionsDefault(void*, const RegionEntry* r) { the_mesh.onDefaultRegionChanged(r); }
  static bool ifaceRun(void*, const char* line, char* reply, size_t cap) {
    char cmd[160], out[160];
    snprintf(cmd, sizeof(cmd), "%s", line);
    out[0] = 0;
    the_mesh.handleCommand(0, cmd, out);   // the local console: the CLI gate decides it as the cable
    snprintf(reply, cap, "%s", out);
    memset(out, 0, sizeof(out));
    return strncmp(reply, "??", 2) != 0 && strcmp(reply, "Unknown command") != 0;
  }
  static uint8_t ifacePosture(void*) { return the_mesh.getNodePrefs()->posture; }
  static uint16_t ifaceBattery(void*) { return board.getBattMilliVolts(); }
  static uint32_t ifaceClock(void*) { return the_mesh.getRTCClock()->knownTime(); }
  static const char* const ROT_REMOVED[] = {"acl", nullptr};
  static bool ifaceReset(void*, Iface::ResetScope s, uint8_t caller) { return the_mesh.resetScope(s, caller); }
  static int ifaceAclCount(void*) { return the_mesh.clients().getNumClients(); }
  static bool ifaceNeighbour(void*, int idx, uint8_t key[32], uint32_t* ago, int8_t* snr4) {
    return the_mesh.neighbourAt(idx, key, ago, snr4);
  }
  static int ifaceLogRead(void*, uint32_t offset, uint8_t* buf, size_t cap, uint32_t* size) {
    return the_mesh.readLog(offset, buf, cap, size);
  }
  static void ifaceClockGuess(void*) { the_mesh.guessClockForReboot(); }
  static bool ifaceAclEntry(void*, int idx, uint8_t key[32], uint8_t* perms) {
    if (idx < 0 || idx >= the_mesh.clients().getNumClients()) return false;
    const ClientInfo* c = the_mesh.clients().getClientByIdx(idx);
    memcpy(key, c->id.pub_key, 32);
    *perms = c->permissions;
    return true;
  }
  static int ifaceRotate(void*, const char* device_id_hex, uint32_t job_id, const char** err) {
    return the_mesh.rotateIdentity(device_id_hex, job_id, err);
  }
  static bool ifaceReadRotation(void*, char* text, size_t tcap, char* sig_b64, size_t scap) {
    return the_mesh.rotation().read(text, tcap, sig_b64, scap);
  }
#ifdef ENABLE_WIFI_INTERFACE
  static bool net_started = false;   // set at boot, from the prefs
  static bool ifaceReadSecret(void*, const Iface::KeyDef& k, unsigned idx, char* out, size_t cap) {
    return ServerNet::readSecret(*the_mesh.getNodePrefs(), k, idx, out, cap);
  }
  #ifdef ENABLE_MQTT
  static bool ifaceProfileExists(void*, uint8_t index) { return the_mesh.getNodePrefs()->mqtt_profiles.configured(index); }
  #endif
#endif
  static void ifaceInventory(void*, Iface::JsonWriter& w) {
    Iface::writeCount(w, "neighbours", the_mesh.neighbourCount(), the_mesh.neighbourCapacity());
    Iface::writeCount(w, "clients", the_mesh.clientCount(), the_mesh.clientCapacity());
  }
  static void ifaceRadioCounts(void*, Iface::RadioCounts* c) {
    c->known = true;
    c->rx_total = radio_driver.getPacketsRecv();
    c->tx_total = radio_driver.getPacketsSent();
    c->rx_errors = radio_driver.getPacketsRecvErrors();
  }
#endif
#ifdef ETHERNET_ENABLED
static char ethernet_command[160];
#endif

// For power saving
unsigned long POWERSAVING_FIRSTSLEEP_SECS = 120; // The first sleep (if enabled) from boot

#if defined(PIN_USER_BTN) && defined(_SEEED_SENSECAP_SOLAR_H_)
static unsigned long userBtnDownAt = 0;
#define USER_BTN_HOLD_OFF_MILLIS 1500
#endif

void setup() {
#ifdef BATTERY_SLEEP
  BatterySleep::early();   // the pads a protective sleep held, let go of without a glitch
#endif
  CryptoRNG::seedAtBoot();
  Posture::audit().setClockCheck([]() -> bool { return the_mesh.getRTCClock()->isSet(); });
#if defined(ESP_PLATFORM) && defined(ENABLE_MECON_IFACE)
  // A device-interface line is up to 4,096 bytes. Over a board's native USB (Heltec V4) the host delivers it at USB
  // speed, faster than the loop drains the default 256-byte buffer, and the rest is lost; a UART at 115200 is slow enough.
  Serial.setRxBufferSize(4352);   // a whole 4,096-byte line, its prefix and CRLF
#endif
  Serial.begin(115200);
#if defined(ENABLE_MECON_IFACE) && defined(ESP32) && !ARDUINO_USB_CDC_ON_BOOT
  // As on the Companion: at this baud rate the core raises the UART interrupt only at 120 of the FIFO's 128 bytes, about
  // 0.7 ms before an overflow, and mesh traffic delays that interrupt by more. At 32 the margin is about 8 ms (#199).
  Serial.setRxFIFOFull(32);
#endif
#ifdef BATTERY_SLEEP
  // The battery guard's boot check (helpers/BatterySleep.h), when it keeps a block (it is on): before the display, the
  // radio, the file system or any link starts, and before the second's wait for the console, so a wake that goes back
  // to sleep is short. With the guard off the order is the usual one.
  if (BatterySleep::holdsBlock()) {
    board.begin();
    BatterySleep::bootGuard();
    delay(1000);
  } else {
    delay(1000);
    board.begin();
  }
#else
  delay(1000);

  board.begin();
#endif

#ifdef HAS_EXTERNAL_WATCHDOG
  external_watchdog.begin();
#endif

#if defined(MESH_DEBUG) && defined(NRF52_PLATFORM)
  // give some extra time for serial to settle so
  // boot debug messages can be seen on terminal
  delay(5000);
#endif

#ifdef DISPLAY_CLASS
  if (display.begin()) {
    display.startFrame();
    display.setCursor(0, 0);
    display.print("Please wait...");
    display.endFrame();
  }
#endif

  if (!radio_init()) {
    MESH_DEBUG_PRINTLN("Radio init failed!");
    halt();
  }

  fast_rng.begin(radio_driver.getRngSeed());

  FILESYSTEM* fs;
#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
#ifdef MECON_BOOT_GUARD
  // A damaged file system makes LittleFS assert at the same read every boot (BootGuard.h): after boots in a row that ended
  // in this phase, format before anything reads.
  const BootGuard::Action fs_guard = BootGuard::begin(false);
#endif
  InternalFS.begin();
#ifdef MECON_BOOT_GUARD
  if (fs_guard == BootGuard::ACT_FORMAT_ALL) InternalFS.format();
#endif
  fs = &InternalFS;
  IdentityStore store(InternalFS, "");
#elif defined(ESP32)
  spiffsBeginOnBoot();   // SPIFFS.begin(true), without the first boot's log flood (#227)
  BootPresence::begin(SPIFFS);   // one listing, so boot looks up no file that is not there (helpers/BootPresence.h)
  fs = &SPIFFS;
  IdentityStore store(SPIFFS, "/identity");
#elif defined(RP2040_PLATFORM)
  LittleFS.begin();
  fs = &LittleFS;
  IdentityStore store(LittleFS, "/identity");
  store.begin();
#else
  #error "need to define filesystem"
#endif
  if (!store.load("_main", the_mesh.self_id)) {
    if (store.lastLoadFoundDamagedFile()) {
      Serial.println("WARNING: identity file was damaged and has been kept as /identity/_main.id.damaged; generating a new identity");
    }
    MESH_DEBUG_PRINTLN("Generating new keypair");
    the_mesh.self_id = radio_new_identity();   // create new random identity
    int count = 0;
    while (count < 10 && (the_mesh.self_id.pub_key[0] == 0x00 || the_mesh.self_id.pub_key[0] == 0xFF)) {  // reserved id hashes
      the_mesh.self_id = radio_new_identity(); count++;
    }
    store.save("_main", the_mesh.self_id);
  }

  Serial.print("Repeater ID: ");
  mesh::Utils::printHex(Serial, the_mesh.self_id.pub_key, PUB_KEY_SIZE); Serial.println();

  command[0] = 0;
#ifdef ETHERNET_ENABLED
  ethernet_command[0] = 0;
#endif

  sensors.begin();

  the_mesh.begin(fs);
#ifdef MECON_BOOT_GUARD
  BootGuard::done();   // the file system read without a reset: the count starts again
#endif
#ifdef ENABLE_MECON_IFACE
  the_mesh.rotationBegin();
  {
    uint8_t device_id[16];
    uint32_t epoch = 0;
    CryptoRNG crng(&fast_rng);   // device_id must not follow from a small seed
    // A failed save still leaves this boot's values, but the epoch may repeat: nothing is signed then (AUTHORITY.md 3.4).
    const bool epoch_saved = Iface::bootDeviceMeta(fs, &crng, device_id, &epoch);
    Iface::ConsoleIface::Host host = { ifaceRun, ifacePosture, ifaceBattery, "repeater", board.getManufacturerName(),
                                       the_mesh.self_id.pub_key, nullptr,
                                       &the_mesh, &radio_driver, &board, ifaceRadioCounts, &sensors, ifaceInventory,
                                       &dep_store, ifaceClock, &the_mesh.self_id, &job_store, &snap_store,
                                       ifaceRotate, ifaceReadRotation, ROT_REMOVED,
                                       &mgmt_slot_store, &mgmt_record_store, &mgmt_snap_store,
#ifdef ENABLE_WIFI_INTERFACE
                                       ifaceReadSecret,
  #ifdef ENABLE_MQTT
                                       ifaceProfileExists,
  #else
                                       nullptr,
  #endif
#else
                                       nullptr, nullptr,
#endif
                                       &the_mesh.regions(), ifaceRegionsSave, ifaceRegionsDefault, &region_snap_store,
                                       ifaceAclCount, ifaceAclEntry, ifaceReset,
                                       ifaceNeighbour, ifaceLogRead, ifaceClockGuess,
                                       &cont_blob_store, &cont_key_store,
                                     };
    dep_store.setFs(fs);
    job_store.setFs(fs);
    snap_store.setFs(fs);
    mgmt_slot_store.setFs(fs);
    mgmt_record_store.setFs(fs);
    mgmt_snap_store.setFs(fs);
    region_snap_store.setFs(fs);
    cont_blob_store.setFs(fs);
    cont_key_store.setFs(fs);
    standing_store.setFs(fs);
    kept_store.setFs(fs);
    the_iface.begin(host, device_id, epoch, epoch_saved);
    heapFloor().begin(HEAP_FLOOR_BYTES);   // the enforced heap floor (helpers/HeapFloor.h), as on the Companion: ESP32 only
    the_iface.setReportSend([](void* u, const uint8_t* to, int slot, const uint8_t* b, size_t n) {
      return static_cast<MyMesh*>(u)->reportSend(to, slot, b, n);
    }, &the_mesh, &standing_store, &kept_store);
    the_iface.setRawTx(Iface::ConsoleIface::RawTxHost{
        [](void* u, const mesh::Packet& p) { return static_cast<MyMesh*>(u)->rawSeen(p); },
        [](void* u, size_t n) { return static_cast<MyMesh*>(u)->rawAirtimeMs(n); },
        [](void* u) { return (uint32_t)static_cast<MyMesh*>(u)->getRemainingTxBudget(); },
        [](void* u) { return static_cast<MyMesh*>(u)->getDutyLimitMs(); },
        [](void* u) { return static_cast<MyMesh*>(u)->rawFreePackets(); },
        [](void* u, const mesh::Packet& p) { return static_cast<MyMesh*>(u)->rawSend(p); },
        [](void* u, const uint8_t* h) { return static_cast<MyMesh*>(u)->rawCancel(h); },
        &the_mesh});
    the_mesh.setRawTxDone([](void* u, const mesh::Packet* p, bool ok) { static_cast<Iface::ConsoleIface*>(u)->onRawTx(p, ok); },
                          &the_iface);
    the_mesh.setRawHeld([](void* u, const mesh::Packet* p, uint32_t wait) { static_cast<Iface::ConsoleIface*>(u)->onRawHeld(p, wait); },
                        &the_iface);
    the_iface.setLoraSend([](void* u, const Iface::LoraLink::Peer& p, const uint8_t* f, size_t n, bool flood_ok) {
      if (p.channel) return static_cast<MyMesh*>(u)->loraChannelReply(p.key, f, n);
      return static_cast<MyMesh*>(u)->loraReply(p.key, p.secret, p.path, p.path_len, f, n, flood_ok);
    }, &the_mesh);
    the_iface.setLoraDuty([](void* u, size_t bytes, unsigned frames) {
      return static_cast<MyMesh*>(u)->dutyWaitFor(bytes, frames);
    }, &the_mesh);
    the_iface.setLoraAirtime([](void*, size_t bytes) { return radio_driver.getEstAirtimeFor((int)bytes); }, nullptr);
    // rf.request (#800): this Repeater relays a manager's signed request to a node; the reply comes back on the rf stream
    the_iface.setRfSend([](void* u, const uint8_t* to, const uint8_t* f, size_t n) {
      return static_cast<MyMesh*>(u)->rfSend(to, f, n);
    }, &the_mesh);
    the_mesh.setRfReply([](void* u, const uint8_t* key, const uint8_t* f, size_t n) {
      static_cast<Iface::ConsoleIface*>(u)->onRfReply(key, f, n);
    }, &the_iface);
#ifdef DISPLAY_CLASS
    if (display.frameDrawn()) the_iface.attachScreen(&display);   // began at the top of setup: it drew "Please wait..."
#endif
#ifdef ENABLE_WIFI_INTERFACE
    net_started = ServerNet::begin(the_mesh, *the_mesh.getNodePrefs(), board, the_iface,
                                   []() -> uint32_t { return the_mesh.getRTCClock()->getCurrentTime(); },
                                   []() -> bool { return the_mesh.getRTCClock()->isSet(); });
#endif
  }
#endif
  BootPresence::end();

  mecon::boot::mark(mecon::boot::MESH, millis());

#ifdef DISPLAY_CLASS
  ui_task.begin(the_mesh.getNodePrefs(), FIRMWARE_BUILD_DATE, FIRMWARE_VERSION, "< Repeater >");
#ifdef MECON_REPEATER_FRONT_PAGE
  ui_task.setFrontFill(fillFront);
#endif
#endif

#ifdef ETHERNET_ENABLED
  ethernet_start_task();
#endif

  // send out initial zero hop Advertisement to the mesh
#if ENABLE_ADVERT_ON_BOOT == 1
  the_mesh.sendSelfAdvertisement(16000, false);
#endif

  board.onBootComplete();
  mecon::boot::mark(mecon::boot::SETUP, millis());
}

#ifdef MECON_REPEATER_FRONT_PAGE
// The front page's state (src/helpers/ui/FrontPage.h): only what this node measured. "Connected via USB" means the console
// spoke since boot and is still on the cable (src/helpers/ui/UsbHost.h): the port's open line where the core reports it,
// else a quiet window longer than the Connector's 10-minute poll.
static void fillFront(FrontPage::State& st, char* broker, size_t cap) {
  st.hardened = Posture::isHardened(the_mesh.getNodePrefs()->posture);
  uint32_t rx;
  if (the_mesh.lastRx(&rx)) { st.rx_seen = true; st.rx_age_s = (millis() - rx) / 1000; }
  st.mode = FrontPage::MODE_USB;
  #if defined(NRF52_PLATFORM)
  st.usb_connected = UsbHost::present(console_seen, console_ms, millis(), true, (bool)Serial);   // Adafruit core: Serial = DTR
  #else
  st.usb_connected = UsbHost::present(console_seen, console_ms, millis(), false, false);
  #endif
  #ifdef ENABLE_MQTT
  st.mqtt_built = true;
  #endif
  #if defined(ENABLE_WIFI_INTERFACE) && defined(ENABLE_MECON_IFACE)
  if (net_started) {
    st.mode = FrontPage::MODE_WIFI;
    WifiController& w = wifiController();
    st.wifi_connected = w.connected();
    const uint8_t cur = w.core()->current();
    if (st.wifi_connected && cur != WifiCore::NONE) st.ssid = the_mesh.getNodePrefs()->wifi_profiles.ssid(cur);
    #ifdef ENABLE_MQTT
    st.mqtt_connected = mqttController().connectedBroker(broker, cap);
    st.broker = broker;
    #endif
  }
  #endif
}
#endif

void loop() {
  heapFloor().loop(millis(), rtc_clock.getCurrentTime());
  heapWatchTick();   // what the heap was doing at its lowest (helpers/HeapWatch.h)
#ifdef MECON_REPEATER_FRONT_PAGE
  if (Serial.available()) { console_ms = millis(); console_seen = true; }
#endif
  // Handle Serial CLI
  int len = strlen(command);
  // `command` must stay NUL-terminated within its bounds. If it ever isn't,
  // strlen() above can return >= sizeof(command) and the loop below would then
  // index past the buffer, so clamp defensively.
  if (len >= (int)sizeof(command)) {
    command[0] = 0;
    len = 0;
  }
#ifdef ENABLE_MECON_IFACE
  // A "mecon> " line: past its prefix the interface takes the characters, unechoed, up to its own longer bound.
  while (the_iface.collecting() && Serial.available()) the_iface.feed(Serial.read(), Serial);
  if (the_iface.collecting()) len = 0;
  const bool stock_reads = !the_iface.collecting();   // a byte that arrives from here on belongs to the line being collected
#else
  const bool stock_reads = true;
#endif
  while (stock_reads && Serial.available() && len < sizeof(command)-1) {
    char c = Serial.read();
    if (command_dropping) {   // inside an over-long line: discarded up to its end, never run (#165)
      if (c == '\r') { command_dropping = false; Serial.println("\n  -> ERR: line too long"); }
      continue;
    }
    if (c != '\n') {
      command[len++] = c;
      command[len] = 0;
      Serial.print(c);
    }
    if (c == '\r') break;
#ifdef ENABLE_MECON_IFACE
    if (len == (int)Iface::ConsoleIface::PREFIX_LEN && memcmp(command, Iface::ConsoleIface::PREFIX, len) == 0) {
      command[0] = 0;
      len = 0;
      the_iface.startLine();
      while (the_iface.collecting() && Serial.available()) the_iface.feed(Serial.read(), Serial);
      break;
    }
#endif
  }
  if (len == sizeof(command)-1 && command[len - 1] != '\r') {  // buffer full with no end of line: an over-long line
    // Stock ran the first part as a line and then the rest as a new command. The line is dropped up to its end
    // instead, and answered once there (#165).
    command[0] = 0;
    len = 0;
    command_dropping = true;
  }

  if (len > 0 && command[len - 1] == '\r') {  // received complete line
    Serial.print('\n');
    command[len - 1] = 0;  // replace newline with C string null terminator
    char reply[160];
    reply[0] = 0;
    bool done = false;
#if defined(MECON_BATTERY_TEST_OFFSET) && defined(BATTERY_SLEEP)
    done = BatterySleep::testLine(command, reply, sizeof(reply));   // the bench offset: this cable's lines only
#endif
#if defined(UPD_STAGE_QSPI) && defined(MECON_STAGE_BENCH)
    if (!done) done = Upd::stageBenchLine(command, reply, sizeof(reply));   // a bench build only: this cable's lines
#endif
#ifdef ETHERNET_ENABLED
    if (!done && !ethernet_handle_command(command, reply)) {
      the_mesh.handleCommand(0, command, reply);
    }
#else
    if (!done) the_mesh.handleCommand(0, command, reply);  // NOTE: there is no sender_timestamp via serial!
#endif
    if (reply[0]) {
      Serial.print("  -> "); Serial.println(reply);
    }

    command[0] = 0;  // reset command buffer
  }

#ifdef ENABLE_MECON_IFACE
  the_iface.loop(millis(), Serial);
#ifdef ENABLE_WIFI_INTERFACE
  if (net_started) {
    ServerNet::loop();
    static bool wifi_reboot_asked = false;   // rebootSoon() restarts its delay on every call: ask once
    if (!wifi_reboot_asked && wifiController().rebootWanted()) {   // the stack restarts did not bring a join back (#787)
      wifi_reboot_asked = true;
      the_iface.rebootSoon();   // the interface's own reboot: kept reports are written first
    }
  }
#endif
#endif
  board.loop();   // let the board feed its watchdog, run periodic housekeeping

#ifdef ETHERNET_ENABLED
  ethernet_loop_maintain();
  if (ethernet_read_line(ethernet_command, sizeof(ethernet_command))) {
    char reply[160];
    reply[0] = 0;
    // Not the cable: the console is gated as the Ethernet caller (login needed) and never runs as timestamp 0.
    Cli::netConsoleRun(ethernet_console, the_mesh, ADMIN_PASSWORD, rtc_clock.getCurrentTime(), ethernet_command, reply,
                       sizeof(reply), ethernet_handle_command);
    ethernet_send_reply(reply);
    ethernet_command[0] = 0;
  }
#endif

#if defined(PIN_USER_BTN) && defined(_SEEED_SENSECAP_SOLAR_H_) && !defined(DISPLAY_CLASS)
  // Hold the user button to power off the SenseCAP Solar repeater.
  int btnState = digitalRead(PIN_USER_BTN);
  if (btnState == LOW) {
    if (userBtnDownAt == 0) {
      userBtnDownAt = millis();
    } else if ((unsigned long)(millis() - userBtnDownAt) >= USER_BTN_HOLD_OFF_MILLIS) {
      Serial.println("Powering off...");
      board.powerOff();  // does not return
    }
  } else {
    userBtnDownAt = 0;
  }
#endif

  the_mesh.loop();
  sensors.loop();
#ifdef DISPLAY_CLASS
  ui_task.loop();
#endif
  rtc_clock.tick();

#ifdef HAS_EXTERNAL_WATCHDOG
  external_watchdog.loop();
#endif
  if (the_mesh.getNodePrefs()->powersaving_enabled && !the_mesh.hasPendingWork()) {
#if defined(NRF52_PLATFORM)
    board.sleep(0); // nrf ignores seconds param, sleeps whenever possible
#else
    if (the_mesh.millisHasNowPassed(POWERSAVING_FIRSTSLEEP_SECS * 1000)) { // To check if it is time to sleep
      board.sleep(30); // Sleep. Wake up after a while or when receiving a LoRa packet
    }
#endif
  }
}
