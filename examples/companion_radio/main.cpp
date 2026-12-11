#include <Arduino.h>   // needed for PlatformIO
#include <helpers/BootGuard.h>
#include <helpers/BootTimes.h>
#include <helpers/BootTrace.h>
#include <helpers/PassBlame.h>
#include <helpers/CryptoRNG.h>
#include <helpers/BootPresence.h>
#include <Mesh.h>
#include "MyMesh.h"
#include <helpers/net/NetTelemetry.h>
#include <helpers/HeapFloor.h>
#include <helpers/HeapWatch.h>
#include <helpers/BatterySleepRun.h>
#if defined(ESP32) && defined(ENABLE_CONNMODE) && !defined(SIM_BLE_STUB)   // the simulated board has no BT controller
  #include <esp_bt.h>   // esp_bt_controller_mem_release, in Wi-Fi mode
#endif

#if defined(ENABLE_WIFI_INTERFACE) && defined(ENABLE_ESP_MDNS)
#define HAS_ESP_MDNS
#include <ESPmDNS.h>
#endif

// Believe it or not, this std C function is busted on some platforms!
static uint32_t _atoi(const char* sp) {
  uint32_t n = 0;
  while (*sp && *sp >= '0' && *sp <= '9') {
    n *= 10;
    n += (*sp++ - '0');
  }
  return n;
}

// interface manager
#include <helpers/MultiSerialInterface.h>
MultiSerialInterface interface_manager;

// include bluetooth interface
#if defined(BLE_PIN_CODE)
  #ifdef ESP32
    // include esp32 bluetooth interface
    #ifdef SIM_BLE_STUB
      #include "sim_ble.h"    // the simulated board has no BLE stack: a stub (variants/sim/sim_ble.h)
    #elif defined(USE_NIMBLE)
      #include <helpers/esp32/SerialNimBLEInterface.h>   // NimBLE twin, same interface (docs/NIMBLE_EVALUATION.md)
      typedef SerialNimBLEInterface SerialBLEInterface;
    #else
      #include <helpers/esp32/SerialBLEInterface.h>
    #endif
    SerialBLEInterface bluetooth_interface;
  #elif defined(NRF52_PLATFORM)
    // include nrf52 bluetooth interface
    #include <helpers/nrf52/SerialBLEInterface.h>
    SerialBLEInterface bluetooth_interface;
  #elif defined(RP2040_PLATFORM)
    // include rp2040 (Pico W / CYW43) bluetooth interface
    #include <helpers/rp2040/SerialBLEInterface.h>
    SerialBLEInterface bluetooth_interface;
  #else
    #error "SerialBLEInterface is not defined for this platform"
  #endif
#endif

// include wifi interface
#ifdef ENABLE_WIFI_INTERFACE
  #ifndef WIFI_SSID
    #define WIFI_SSID ""
  #endif
  #ifndef WIFI_PWD
    #define WIFI_PWD ""
  #endif
  #ifndef TCP_PORT
    #define TCP_PORT 5000
  #endif
  #if defined(ESP32) || defined(RP2040_PLATFORM)
    #include <helpers/wifi/SerialWifiInterface.h>
    SerialWifiInterface wifi_interface;
    #include <helpers/wifi/WifiController.h>
  #else
    #error "SerialWifiInterface is not defined for this platform"
  #endif
  #ifdef ENABLE_MQTT
    #include <helpers/mqtt/MqttController.h>
  #endif
#endif

// include usb interface
#if defined(ENABLE_USB_INTERFACE)
  #include <helpers/ArduinoSerialInterface.h>
  ArduinoSerialInterface usb_serial_interface;
#endif

// include ethernet interface
#if defined(ETHERNET_ENABLED)
  #include <helpers/ethernet/EthernetInterface.h>
  ETHERNET_CLASS ethernet_interface;
#endif

// include hardware serial interface
#if defined(SERIAL_RX)
  #include <helpers/ArduinoSerialInterface.h>
  ArduinoSerialInterface hardware_serial_interface;
  HardwareSerial companion_serial(1);
#endif

// platform file system
#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  #include <InternalFileSystem.h>
  #if defined(QSPIFLASH)
    #include <CustomLFS_QSPIFlash.h>
    DataStore store(InternalFS, QSPIFlash, rtc_clock);
  #else
    #if defined(EXTRAFS)
      #include <CustomLFS.h>
      CustomLFS ExtraFS(0xD4000, 0x19000, 128);
      DataStore store(InternalFS, ExtraFS, rtc_clock);
    #else
      DataStore store(InternalFS, rtc_clock);
    #endif
  #endif
#elif defined(RP2040_PLATFORM)
  #include <LittleFS.h>
  DataStore store(LittleFS, rtc_clock);
#elif defined(ESP32)
  #include <SPIFFS.h>
  #include <helpers/esp32/SpiffsBoot.h>
  DataStore store(SPIFFS, rtc_clock);
#endif

/* GLOBAL OBJECTS */
StdRNG fast_rng;
SimpleMeshTables tables;
MyMesh the_mesh(radio_driver, fast_rng, rtc_clock, tables, store);

#ifdef DISPLAY_CLASS
#include <helpers/ui/companion-new/CompanionHost.h>
// The screen's view of this Companion (src/helpers/ui/companion-new/CompanionHost.h).
bool CompanionHost::lastRx(uint32_t* ms) { return the_mesh.lastRx(ms); }
#ifdef ENABLE_CONNMODE
uint8_t CompanionHost::connectivityMode() { return the_mesh.getConnectivityMode(); }
bool CompanionHost::requestConnectivityMode(uint8_t want, uint8_t caller) { return the_mesh.requestConnectivityMode(want, caller); }
#endif
#endif

#ifdef ENABLE_MQTT
// The MQTT controller hands each request from the broker here (docs/CLI.md).
#ifdef ENABLE_MECON_IFACE
static size_t mqttIfaceRun(void* user, const Cli::Context& ctx, const uint8_t* msg, size_t len, char* out, size_t cap) {
  return static_cast<MyMesh*>(user)->iface().onMqtt(ctx, msg, len, out, cap);
}
#endif
static uint8_t mqttCliRun(void* user, const Cli::Context& ctx, const char* cmd, char* reply, size_t cap) {
  return static_cast<MyMesh*>(user)->runMqttCli(ctx, cmd, reply, cap);
}
#endif

/* END GLOBAL OBJECTS */

void halt() {
  while (1) ;
}

/* WIFI: the prioritised profile controller (helpers/wifi/WifiController.h) owns joining and rejoining */
#ifdef ENABLE_WIFI_INTERFACE
  bool wifi_enabled = false;   // set at boot from prefs; false also when no profile is configured
#endif

#ifdef ENABLE_MECON_IFACE
// The USB host link: 1 or 0 where the build can tell, -1 where it cannot. A UART bridge chip (a CP210x or CH340 between
// the MCU and the connector) keeps the MCU's port open whether or not a host is attached, so the port alone says
// nothing; a native USB CDC port reports its line state, which MECON_USB_HOST_DETECT names (the simulated board's
// serial port reports its connection; no hardware board sets it yet).
static int ifaceUsbHostLink() {
#if defined(ENABLE_USB_INTERFACE) && defined(MECON_USB_HOST_DETECT)
  return Serial ? 1 : 0;
#else
  return -1;
#endif
}

// The connectivity stream (docs/contract/TELEMETRY.md): the links main.cpp owns, as plain values.
// The compact report's connectivity field (#790): the same links as the stream below, as codes.
static void ifaceConnReport(Iface::ReportData& d) {
#ifdef ENABLE_CONNMODE
  d.conn_mode = the_mesh.getConnectivityMode() == ConnMode::WIFI ? Iface::CONN_MODE_WIFI : Iface::CONN_MODE_BLE;
#else
  d.conn_mode = Iface::CONN_MODE_NONE;
#endif
  d.conn_link = Iface::CONN_MQTT_NONE;
#ifdef ENABLE_WIFI_INTERFACE
  Iface::fillNetReport(d);
#endif
#if defined(BLE_PIN_CODE)
  d.conn_link |= Iface::CONN_BLE_PRESENT;
  if (interface_manager.isInterfaceConnected(InterfaceType::Bluetooth)) d.conn_link |= Iface::CONN_BLE_CONNECTED;
#endif
}

static void ifaceConnWrite(Iface::JsonWriter& w) {
#ifdef ENABLE_CONNMODE
  w.key("mode"); w.str(the_mesh.getConnectivityMode() == ConnMode::WIFI ? "wifi" : "ble");
#endif
#ifdef ENABLE_WIFI_INTERFACE
  Iface::writeNetConnectivity(w);
#endif
#if defined(BLE_PIN_CODE)
  // false while the BLE stack is not running (Wi-Fi mode, Hardened with the default PIN): there is no link to report
  w.key("ble"); w.beginObject();
  w.key("connected"); w.boolean(interface_manager.isInterfaceConnected(InterfaceType::Bluetooth));
  w.endObject();
#endif
#if defined(ENABLE_USB_INTERFACE)
  w.key("usb"); w.beginObject();
  const int usb = ifaceUsbHostLink();
  w.key("connected"); if (usb >= 0) w.boolean(usb != 0); else w.null();
  w.endObject();
#endif
}

// Changes when any link changes state or profile: the stream then sends an event at once.
static uint64_t ifaceConnSignature() {
  uint64_t sig = 0;
#ifdef ENABLE_WIFI_INTERFACE
  sig = Iface::netConnSignature();
#endif
#if defined(BLE_PIN_CODE)
  sig |= (uint64_t)(interface_manager.isInterfaceConnected(InterfaceType::Bluetooth) ? 1 : 0) << 32;
#endif
#if defined(ENABLE_USB_INTERFACE)
  sig |= (uint64_t)(ifaceUsbHostLink() + 1) << 33;
#endif
  return sig;
}
#endif  // ENABLE_MECON_IFACE
#if defined(DISPLAY_CLASS) && defined(EINK_REFRESH_LOOP)
static void loopDuringDisplayRefresh();
#endif

void setup() {
#ifdef BATTERY_SLEEP
  BatterySleep::early();   // the pads a protective sleep held, let go of without a glitch
#endif
  CryptoRNG::seedAtBoot();
  Posture::audit().setClockCheck([]() -> bool { return rtc_clock.isSet(); });
#if defined(ENABLE_MECON_IFACE) && defined(ESP32)
  // A multi-frame interface request arrives as one burst; a native USB port (TinyUSB CDC) delivers it at full speed
  // and drops what its receive queue cannot hold (seen on v4test). Sized per board: MECON_IFACE_SERIAL_RX (MeconIface.h).
  Serial.setRxBufferSize(MECON_IFACE_SERIAL_RX);
#endif
  Serial.begin(115200);
#ifdef MECON_BOOT_TRACE
  MECON_TRACE("boot ms=%lu version=%s reset=%d", (unsigned long)millis(), mecon::versionShort(),
#ifdef ESP32
              (int)esp_reset_reason());
#else
              -1);
#endif
#endif
#if defined(ENABLE_MECON_IFACE) && defined(ESP32) && !ARDUINO_USB_CDC_ON_BOOT
  // At this baud rate the core raises the UART interrupt only at 120 of the FIFO's 128 bytes, about 0.7 ms before an
  // overflow. Mesh traffic delays that interrupt by more, and the bytes lost drop a multi-frame request (#199). At 32
  // the margin is about 8 ms: on a V3, overflows halved and dropped requests fell, though not to zero.
  Serial.setRxFIFOFull(32);
#endif
  board.begin();
#ifdef BATTERY_SLEEP
  // The battery guard's boot check (helpers/BatterySleep.h): on a wake from a protective sleep, before the display, the
  // radio, the file system or any link starts. Back to sleep from here while the battery has not recovered.
  BatterySleep::bootGuard();
#endif

#ifdef HAS_EXTERNAL_WATCHDOG
  external_watchdog.begin();
#endif

#ifdef DISPLAY_CLASS
  DisplayDriver* disp = NULL;
  if (display.begin()) {
    disp = &display;
  #ifdef ENABLE_MECON_IFACE
    the_mesh.iface().attachScreen(&display);
  #endif
    disp->startFrame();
  #ifdef ST7789
    disp->setTextSize(2);
  #endif
    disp->drawTextCentered(disp->width() / 2, 28, "Loading...");
    disp->endFrame();
  }
#endif

  if (!radio_init()) { halt(); }

  fast_rng.begin(radio_driver.getRngSeed());

#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  #ifdef MECON_BOOT_GUARD
  // A damaged file system makes LittleFS assert at the same read every boot (BootGuard.h): after boots in a row that ended
  // in this phase, format before anything reads.
    #if defined(QSPIFLASH) || defined(EXTRAFS)
  const BootGuard::Action fs_guard = BootGuard::begin(true);
    #else
  const BootGuard::Action fs_guard = BootGuard::begin(false);
    #endif
  #endif
  InternalFS.begin();
  #ifdef MECON_BOOT_GUARD
  if (fs_guard == BootGuard::ACT_FORMAT_ALL) InternalFS.format();
  #endif
  #if defined(QSPIFLASH)
    if (!QSPIFlash.begin()) {
      // debug output might not be available at this point, might be too early. maybe should fall back to InternalFS here?
      MESH_DEBUG_PRINTLN("CustomLFS_QSPIFlash: failed to initialize");
    } else {
      MESH_DEBUG_PRINTLN("CustomLFS_QSPIFlash: initialized successfully");
    #ifdef MECON_BOOT_GUARD
      if (fs_guard != BootGuard::ACT_NONE) QSPIFlash.format();
    #endif
    }
  #else
  #if defined(EXTRAFS)
      ExtraFS.begin();
    #ifdef MECON_BOOT_GUARD
      if (fs_guard != BootGuard::ACT_NONE) ExtraFS.format();
    #endif
  #endif
  #endif
  store.begin();
  mecon::boot::mark(mecon::boot::STORE, millis());
  the_mesh.begin();
  mecon::boot::mark(mecon::boot::MESH, millis());
  #ifdef MECON_BOOT_GUARD
  BootGuard::done();   // the file systems read without a reset: the count starts again
  #endif
#elif defined(RP2040_PLATFORM)
  LittleFS.begin();
  store.begin();
  mecon::boot::mark(mecon::boot::STORE, millis());
  the_mesh.begin();
  mecon::boot::mark(mecon::boot::MESH, millis());
#elif defined(ESP32)
  spiffsBeginOnBoot();   // SPIFFS.begin(true), without the first boot's log flood (#227)
  BootPresence::begin(SPIFFS);   // one listing, so boot looks up no file that is not there (helpers/BootPresence.h)
  store.begin();
  mecon::boot::mark(mecon::boot::STORE, millis());
  the_mesh.begin();
  // The listing ends after the first loop pass, not here: the rest of setup and that pass still check files that are
  // usually absent (the bond clear, the standing report, the management binding). Every writer notes what it creates.
  mecon::boot::mark(mecon::boot::MESH, millis());
#else
  #error "need to define filesystem"
#endif

#ifdef BLE_PIN_CODE // 123456 by default
  if (the_mesh.getNodePrefs()->ble_pin == 0) {
#ifdef DISPLAY_CLASS
    if (disp != NULL && BLE_PIN_CODE == 123456) {
      CryptoRNG rng(&fast_rng);   // a PIN must not follow from a small seed (the sim uses the seeded fallback)
      the_mesh.setBLEPin(rng.nextInt(100000, 999999)); // random pin each session
    } else {
      the_mesh.setBLEPin(BLE_PIN_CODE); // otherwise static pin
    }
#else
    the_mesh.setBLEPin(BLE_PIN_CODE); // otherwise static pin
#endif
  } else {
    the_mesh.setBLEPin(the_mesh.getNodePrefs()->ble_pin);
  }
#else
  the_mesh.setBLEPin(0);
#endif

  // Hardened posture: no BLE with a default PIN, no TCP servers (Wi-Fi, Ethernet). See helpers/Posture.h.
  const uint8_t posture = the_mesh.getNodePrefs()->posture;

#ifdef ENABLE_CONNMODE
  // Connectivity mode: exactly one of the BLE and the Wi-Fi stacks is brought up. USB (below) is up in both.
  const uint8_t conn_mode = the_mesh.getConnectivityMode();
#endif

// add bluetooth interface
#if defined(BLE_PIN_CODE)
#ifdef ENABLE_CONNMODE
  if (!ConnMode::bleMayStart(conn_mode)) {
    // Wi-Fi mode: the BLE stack is never initialised, and a mode change takes effect only through a restart. Arduino hands
    // the BT controller's memory to the heap only in builds that link no BLE library; this build links one, so release it
    // here: about 4 KB more heap low-water on a Heltec V3 with a TLS MQTT session (docs/PLATFORM.md).
#if defined(ESP32) && !defined(SIM_BLE_STUB)
    esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
#endif
  } else
#endif
  if (Posture::bleMayStart(posture, the_mesh.getBLEPin())) {
#if defined(NRF52_PLATFORM)
    bluetooth_interface.setPinChosenByUser(the_mesh.getNodePrefs()->ble_pin != 0);   // issue #143: BLE DFU only then
#endif
    // the advertised name: the prefix and the node name, or the custom BLE name in full when one is set (set ble.name)
    const char* prefix = BLE_NAME_PREFIX;
    char* ble_name = the_mesh.getNodePrefs()->node_name;
    if (the_mesh.getNodePrefs()->ble_name[0]) {
      prefix = "";
      ble_name = the_mesh.getNodePrefs()->ble_name;
    }
    bluetooth_interface.begin(prefix, ble_name, the_mesh.getBLEPin());
#ifdef ENABLE_MECON_IFACE
    // device.reset bonds: the clear asked for runs here, the stack up and not yet advertising, and is then checked
    if (the_mesh.bondsClearPending()) the_mesh.bondsCleared(bluetooth_interface.clearBonds() && bluetooth_interface.bondCount() == 0);
#endif
    interface_manager.addInterface(InterfaceType::Bluetooth, &bluetooth_interface);
  } else {
    Posture::audit().addOnce(rtc_clock.getCurrentTime(), Posture::EV_REFUSED, Posture::CALLER_BLE, Posture::W_BLE_START);
  }
#endif

// add wifi interface
#ifdef ENABLE_WIFI_INTERFACE
  // only start wifi if enabled and at least one profile (or the build-time default network) is configured
  wifi_enabled = the_mesh.getNodePrefs()->wifi_enabled;
#ifdef ENABLE_CONNMODE
  if (!ConnMode::wifiMayStart(conn_mode)) wifi_enabled = false;   // BLE mode: the Wi-Fi stack is never initialised
#endif
  const bool wifi_has_profile = the_mesh.getNodePrefs()->wifi_profiles.configuredCount() > 0;
  const bool tcp_may_start = Posture::tcpServerMayStart(posture);
  // Hardened keeps the Wi-Fi link only for MQTT with a profile Hardened permits (TLS); the TCP server stays off.
  bool mqtt_may_run = false;
#ifdef ENABLE_MQTT
  mqtt_may_run = the_mesh.getNodePrefs()->mqtt_enabled && the_mesh.getNodePrefs()->mqtt_profiles.anyPermitted(posture);
#endif
  if (wifi_enabled && wifi_has_profile && !tcp_may_start && !mqtt_may_run) {
    // Hardened: the Wi-Fi link exists only to serve the TCP companion port, so neither is started
    wifi_enabled = false;
    Posture::audit().addOnce(rtc_clock.getCurrentTime(), Posture::EV_REFUSED, Posture::CALLER_NET, Posture::W_NET_START);
  }
  if (wifi_enabled && wifi_has_profile) {
#if defined(ESP32)
    board.setInhibitSleep(true);   // prevent sleep when WiFi is active
#endif
    wifiController().begin(&the_mesh.getNodePrefs()->wifi_profiles);
    if (tcp_may_start) {
      wifi_interface.begin(TCP_PORT);
      interface_manager.addInterface(InterfaceType::WiFi, &wifi_interface);
    } else {
      Posture::audit().addOnce(rtc_clock.getCurrentTime(), Posture::EV_REFUSED, Posture::CALLER_NET, Posture::W_NET_START);
    }
#ifdef ENABLE_MQTT
    if (the_mesh.getNodePrefs()->mqtt_enabled) {
      char node_id[9];
      for (int k = 0; k < 4; k++) sprintf(&node_id[k * 2], "%02x", the_mesh.self_id.pub_key[k]);
      mqttController().setAuditClock([]() -> uint32_t { return rtc_clock.getCurrentTime(); });
      mqttController().setClockKnown([]() -> bool { return rtc_clock.isSet(); });
      mqttController().setCliHandler(&mqttCliRun, &the_mesh);   // the command line over MQTT (docs/CLI.md)
#ifdef ENABLE_MECON_IFACE
      mqttController().setIfaceHandler(&mqttIfaceRun, &the_mesh, the_mesh.iface().deviceIdHex());   // DEVICE_INTERFACE.md
      // No silent-upstream probe while an update transfers an image over this link (#804, #796).
      mqttController().setProbeHold([](void*) { return the_mesh.iface().updates().transferBusy(); }, nullptr);
      // The Deployment's broker roles order the brokers (#218); pushed now and whenever the record changes.
      the_mesh.iface().setRolesListener([](const uint8_t* t, uint8_t n, void*) { mqttController().setBrokerTiers(t, n); }, nullptr);
      the_mesh.iface().setMqttEvents(
          [](const char* stream, const char* payload, size_t len) { return mqttController().publishIfaceEvent(stream, payload, len); },
          []() { return mqttController().sessionUp(); });
#endif
      mqttController().begin(&the_mesh.getNodePrefs()->mqtt_profiles, &mqttPlatformNet(),
                             &the_mesh.getNodePrefs()->posture, node_id);
    }
#endif
  } else {
    WIFI_DEBUG_PRINTLN("wifi disabled");
  }
#endif

// add usb interface
#if defined(ENABLE_USB_INTERFACE)
  usb_serial_interface.begin(Serial);
  interface_manager.addInterface(InterfaceType::USB, &usb_serial_interface);
#endif

// add ethernet interface
#if defined(ETHERNET_ENABLED)
  if (Posture::tcpServerMayStart(posture)) {
    ethernet_interface.begin();
    interface_manager.addInterface(InterfaceType::Ethernet, &ethernet_interface);
  } else {
    Posture::audit().addOnce(rtc_clock.getCurrentTime(), Posture::EV_REFUSED, Posture::CALLER_NET, Posture::W_NET_START);
  }
#endif

#ifdef HAS_ESP_MDNS
  const char* nodeName = the_mesh.getNodeName();

  // "meshcore_" prefix + sanitized node name, capped at 63 chars (max DNS label length)
  char mdnsName[64];
  const size_t prefixLen = snprintf(mdnsName, sizeof(mdnsName), "meshcore_");
  size_t pos = prefixLen;
  for (size_t i = 0; nodeName[i] != '\0' && pos < sizeof(mdnsName) - 1; ++i) {
    const char c = nodeName[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_') {
      mdnsName[pos++] = c;
    }
  }
  mdnsName[pos] = '\0';

  if (!MDNS.begin(mdnsName)) {
    WIFI_DEBUG_PRINTLN("mDNS failed to start!");
  } else {
    MDNS.addService("meshcore", "tcp", TCP_PORT);
    MDNS.addServiceTxt("meshcore", "tcp", "node-name", nodeName);
    MDNS.addServiceTxt("meshcore", "tcp", "firmware-version", FIRMWARE_VERSION);
    char protocol[12];
    snprintf(protocol, sizeof(protocol), "%d", (int)FIRMWARE_VER_CODE);
    MDNS.addServiceTxt("meshcore", "tcp", "protocol-version", (const char*)protocol);
    MDNS.addServiceTxt("meshcore", "tcp", "build-date", __DATE__);
    MDNS.addServiceTxt("meshcore", "tcp", "build-time", __TIME__);
  }
#endif

// add hardware serial interface
#if defined(SERIAL_RX)
  companion_serial.setPins(SERIAL_RX, SERIAL_TX);
  companion_serial.begin(115200);
  hardware_serial_interface.begin(companion_serial);
  interface_manager.addInterface(InterfaceType::HardwareSerial, &hardware_serial_interface);
#endif

#ifdef ENABLE_MECON_IFACE
  the_mesh.iface().setConnectivity(ifaceConnWrite, ifaceConnSignature);   // reported even while Wi-Fi is off
  Iface::setReportConnectivity(ifaceConnReport);
#if defined(BLE_PIN_CODE)
  the_mesh.iface().setBleBonds([]() { return bluetooth_interface.bondCount(); });
#endif
#endif

  heapFloor().begin(HEAP_FLOOR_BYTES);   // the enforced heap floor (helpers/HeapFloor.h): first look in loop(), then every 60 s

  the_mesh.startInterface(interface_manager);
  sensors.begin();

#if ENV_INCLUDE_GPS == 1
  the_mesh.applyGpsPrefs();
#endif

#ifdef DISPLAY_CLASS
  ui_task.begin(disp, &sensors, the_mesh.getNodePrefs(), &interface_manager, &the_mesh, the_mesh.getBLEPin(), FIRMWARE_VERSION, FIRMWARE_BUILD_DATE);
  the_mesh.setListener(&ui_task);
#ifdef EINK_REFRESH_LOOP
  if (disp != NULL) disp->setBusyHook(loopDuringDisplayRefresh);
#endif
#endif

  board.onBootComplete();
  mecon::boot::mark(mecon::boot::SETUP, millis());
}

// Work that must keep running even while the UI is blocked (e.g. by an e-ink refresh).
// Called from loop() and from the display busy hook, so both always run the same set.
static void loopCore() {
  { TimeScope ts("mesh"); the_mesh.loop(); }
  heapFloor().loop(millis(), rtc_clock.getCurrentTime());
  heapWatchTick();   // what the heap was doing at its lowest (helpers/HeapWatch.h)
  { TimeScope ts("interfaces"); interface_manager.loop(); }
  { TimeScope ts("sensors"); sensors.loop(); }
}

#if defined(DISPLAY_CLASS) && defined(EINK_REFRESH_LOOP)
// Runs from inside the e-ink busy wait, so radio/BLE/sensors keep going during a panel refresh.
// Must not touch the display: UI listener callbacks only update state and schedule the next frame.
static void loopDuringDisplayRefresh() {
  static bool active = false;
  if (active) return;
  active = true;
  loopCore();
  active = false;
}
#endif

void loop() {
#ifdef ENABLE_MECON_IFACE
  passBlame().begin(millis());   // which section of the longest pass took its time (helpers/PassBlame.h)
#endif
  loopCore();
  {
    static bool first_pass = true;   // the boot listing answers through setup and this first pass (BootPresence.h)
    if (first_pass) { first_pass = false; BootPresence::end(); }
  }
#ifdef DISPLAY_CLASS
  { TimeScope ts("screen"); ui_task.loop(); }
#endif
  rtc_clock.tick();
  { TimeScope ts("board"); board.loop(); }
#ifdef HAS_EXTERNAL_WATCHDOG
  external_watchdog.loop();
#endif

  if (!the_mesh.hasPendingWork()) {
#if defined(NRF52_PLATFORM)
    board.sleep(0); // nrf ignores seconds param, sleeps whenever possible
#endif
  }

#ifdef ENABLE_WIFI_INTERFACE
  if (wifi_enabled) {
    { TimeScope ts("wifi"); wifiController().loop(); }
    static bool wifi_reboot_asked = false;   // rebootSoon() restarts its delay on every call: ask once
    if (!wifi_reboot_asked && wifiController().rebootWanted()) {   // the stack restarts did not bring a join back (#787)
      wifi_reboot_asked = true;
#ifdef ENABLE_MECON_IFACE
      the_mesh.iface().rebootSoon();   // the interface's own reboot: kept reports and dirty contacts are saved first
#else
      board.reboot();
#endif
    }
#ifdef ENABLE_MQTT
    { TimeScope ts("mqtt"); mqttController().loop(); }
#ifdef ENABLE_CONNMODE
    // A switch to BLE restarts in 1.5 s: tell the broker first, so the Backend records why the device went (#789).
    static bool mode_notice_sent = false;
    if (!mode_notice_sent && the_mesh.connectivityRestartPending() &&
        the_mesh.getNodePrefs()->connectivity_mode == ConnMode::BLE) {
      mode_notice_sent = true;
      mqttController().leave("connectivity-mode", "ble");
    }
#endif
#endif
  }
#endif
#ifdef ENABLE_MECON_IFACE
  passBlame().end(millis(), millis() / 1000);
#endif
}
