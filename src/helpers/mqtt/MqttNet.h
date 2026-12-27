#pragma once
// The network under the MQTT controller: link state, DNS, a TCP or TLS connection, and an asynchronous mDNS browse.
// Implemented by MqttNetEsp32.cpp for ESP32 boards and by variants/sim/sim_mqtt_net.cpp for the simulated board.
// Everything above this interface (profiles, selection, the MQTT protocol through PubSubClient) is shared.
#include <Arduino.h>
#include <Client.h>
#include <stdint.h>

struct MqttResponder {
  uint32_t addr;     // IPv4, host order
  uint16_t port;
  bool secure;       // found as _secure-mqtt._tcp (TLS); false: _mqtt._tcp (plain)
  char site[24];     // the TXT "site" value, "" when absent
};

// What open() needs. `anchor_hex` (a leaf certificate's SHA-256 fingerprint, 64 hex digits) and `ca_b64` (a CA
// certificate: base64 of its DER) are alternatives; with neither, the link is encrypted but the broker is not
// authenticated. `name` is the broker's host name (a static profile whose host is not an address literal), or nullptr:
// it is sent as the TLS server name (SNI) with any TLS profile, and with a CA anchor the certificate must also carry it.
// With a CA anchor and no name (an address literal, or a discovered broker) only the chain to the CA is checked.
// `dates_unknown`: no real source has set this device's clock, so a CA anchor's validity dates cannot be judged.
struct MqttOpenArgs {
  bool tls;
  uint32_t addr;
  uint16_t port;
  const char* anchor_hex;
  const char* ca_b64;
  const char* name;
  uint32_t timeout_ms;
  bool dates_unknown = false;   // last, with a default: a download fills this struct in order and has no anchor
};

enum class MqttOpen : uint8_t { Ok, Tcp, Tls, Pin };

// What the platform can say about the last resolve() and open() beyond their result, for the debug ring (docs/contract/
// DEBUG.md section 5). Written by the connect worker, read by the main loop once asyncIdle() is true. A code the
// platform cannot give stays unset and the event says null. `verify` is how the broker was authenticated by the profile's
// anchor: None when no certificate check was reached (the handshake failed first, or the link is not TLS).
enum class MqttVerify : uint8_t { None, Verified, AnchorMismatch, Expired, NoAnchor };
struct MqttNetDiag {
  bool dns_code_set = false;
  int32_t dns_code = 0;      // the platform's resolver answer, when the lookup failed
  bool tls_code_set = false;
  int32_t tls_code = 0;      // the mbedTLS error code of the last TLS open
  MqttVerify verify = MqttVerify::None;
};

class MqttNet {
public:
  virtual ~MqttNet() { }
  virtual void init(const char* node_id) { (void)node_id; }
  virtual bool linkUp() = 0;
  // Blocking, bounded by the platform's DNS timeout. IPv4 only.
  virtual bool resolve(const char* host, uint32_t& addr) = 0;
  // Asynchronous browse of _secure-mqtt._tcp and _mqtt._tcp. browseBegin() returns at once; browsePoll() returns -1
  // while the browse runs, then the number of responders written to `out` (at most `max`). The mDNS responder is
  // initialised on the first browse and stays initialised.
  virtual void browseBegin() = 0;
  virtual int browsePoll(MqttResponder* out, int max) = 0;
  // Of the browse that just reported: mDNS results the platform returned (both service types, before any filtering) and
  // those dropped for having no IPv4 address. Platforms that do not count report zeros.
  virtual void browseRaw(uint16_t& raw, uint16_t& noaddr) const { raw = 0; noaddr = 0; }
  // Open the transport to args.addr:args.port, blocking for at most about args.timeout_ms. With `tls`, the broker is
  // authenticated by the anchor as described at MqttOpenArgs; Pin is the answer when the certificate does not satisfy it.
  virtual MqttOpen open(const MqttOpenArgs& args) = 0;
  virtual MqttNetDiag diag() const { return MqttNetDiag(); }   // of the last resolve() and open(), after the job
  virtual Client& client() = 0;   // the open connection, for PubSubClient
  virtual void close() = 0;

  // The connect sequence (DNS, open, MQTT CONNECT and CONNACK) blocks for seconds, so the controller runs it as a job
  // on a worker the platform provides: a FreeRTOS task on ESP32, a thread in the simulator. At most one job runs at a
  // time; the worker is created on first use and reused. While a job runs, the job owns resolve(), open(), close()
  // and client(), and the controller's PubSubClient: the main loop touches none of them until asyncIdle() is true.
  // Returns false if a job is still running or the worker could not be created (the controller then fails the attempt).
  virtual bool asyncStart(void (*job)(void*), void* arg) = 0;
  // True when no job is running (never started, or finished). Everything the job wrote is visible once this returns
  // true (acquire), which is how the result is handed to the main loop.
  virtual bool asyncIdle() = 0;

  // True only in the simulator, whose brokers listen on loopback addresses (127/8): a discovered responder there is
  // taken as on the LAN. A real platform keeps the default, so only IPv4 private addresses are discovery candidates.
  virtual bool loopbackLan() { return false; }
};

MqttNet& mqttPlatformNet();
// A second, independent network of the same kind, for a firmware update's download over IP (UPDATES.md section 6): its
// own connection and its own worker, so a download never touches the broker session.
MqttNet& updatePlatformNet();
