// ESP32 network for the MQTT controller: Arduino WiFi / WiFiClientSecure (mbedTLS) and the ESP-IDF mDNS component's
// asynchronous query. Not exercised on hardware yet; compiled for the Heltec V3 and V4 Wi-Fi builds.
#if defined(ESP32) && defined(ENABLE_MQTT)
#define MBEDTLS_ALLOW_PRIVATE_ACCESS   // SecClient::dropPeerChain reaches the session's stored peer chain
#include "MqttNet.h"
#include "MqttProfiles.h"
#include "../HeapFloor.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ESPmDNS.h>
#include <esp_idf_version.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <time.h>
#include <mbedtls/ssl.h>
#include <mbedtls/platform.h>
#include <mbedtls/x509_crt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {
// The connect worker: one FreeRTOS task, created on the first connect attempt and kept (creating and deleting a task
// per attempt would churn the heap and risk a failed allocation exactly when a TLS context needs the memory). It
// sleeps on a task notification, runs one job, and sleeps again.
//
// Stack: 10240 bytes. The sequence it runs (DNS, WiFiClientSecure::connect with the mbedTLS handshake, then
// PubSubClient::connect) runs today on the Arduino loop task, whose stack is 8192 bytes and which also carries the
// Companion's call depth; the mbedTLS handshake is the deepest part (ECDHE and ECDSA/RSA verification, X.509 parsing)
// and its large buffers are on the heap, not the stack. 10 KiB is that 8 KiB plus 25 % headroom, not a measurement:
// the high-water mark of the worker's stack is read after every job (stackFree()) so the hardware run can replace the
// estimate with a figure. The stack is allocated from the internal heap when the first attempt starts, so a device
// that never connects never pays it.
//
// Core: the Arduino loop (and with it the mesh) runs on ARDUINO_RUNNING_CORE; the worker is pinned to the other core,
// so a handshake that takes hundreds of milliseconds of CPU does not compete with mesh processing. Priority 1, the
// same as the loop task: the Wi-Fi and lwIP tasks above it keep the radio and the network stack responsive.
const uint32_t WORKER_STACK_BYTES = 10240;
#ifdef ARDUINO_RUNNING_CORE
const BaseType_t WORKER_CORE = ARDUINO_RUNNING_CORE == 0 ? 1 : 0;
#else
const BaseType_t WORKER_CORE = 0;
#endif

// The browse worker: a second, small task, so a browse that blocks for its two queries never holds the connect worker
// (a connect the controller starts during a periodic browse must not find the worker busy). mdns_query_generic()
// only queues the search to the mDNS task and waits on a semaphore; 3 KiB is a margin over that, read back the same
// way (stackFree()). Created on the first browse and kept.
const uint32_t BROWSE_STACK_BYTES = 3072;

class Worker {
  const uint32_t _stack_bytes;
  const char* const _name;
  TaskHandle_t _task = nullptr;
  void (*_job)(void*) = nullptr;
  void* _arg = nullptr;
  std::atomic<bool> _busy{false};
  std::atomic<uint32_t> _stack_free{0};

  static void body(void* self) {
    Worker* w = static_cast<Worker*>(self);
    for (;;) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      w->_job(w->_arg);
      w->_stack_free.store((uint32_t)uxTaskGetStackHighWaterMark(nullptr), std::memory_order_relaxed);
#ifdef MESH_DEBUG
      Serial.printf("DEBUG: %s stack: %u of %u bytes unused at its deepest\n", w->_name,
                    (unsigned)w->_stack_free.load(std::memory_order_relaxed), (unsigned)w->_stack_bytes);
#endif
      w->_busy.store(false, std::memory_order_release);   // publishes everything the job wrote
    }
  }

public:
  Worker(uint32_t stack_bytes, const char* name) : _stack_bytes(stack_bytes), _name(name) { }
  bool start(void (*job)(void*), void* arg) {
    if (_busy.load(std::memory_order_acquire)) return false;
    if (!_task) {
      if (xTaskCreatePinnedToCore(&Worker::body, _name, _stack_bytes, this, 1, &_task, WORKER_CORE) != pdPASS) {
        _task = nullptr;
        return false;
      }
    }
    _job = job;
    _arg = arg;
    _busy.store(true, std::memory_order_relaxed);
    xTaskNotifyGive(_task);
    return true;
  }
  bool idle() const { return !_busy.load(std::memory_order_acquire); }
  // Unused stack bytes at the deepest point of any job so far (0 before the first job).
  uint32_t stackFree() const { return _stack_free.load(std::memory_order_relaxed); }
};

// WiFiClientSecure with two additions the library does not offer: connect to an address while presenting a host name
// (SNI), and verify the peer's chain against one CA certificate after an unvalidated handshake, with or without a name.
// The library's own CA validation cannot do either: it uses the host it connects to as the name to check, so a
// connection to an address checks the address text, and a discovered broker has no name at all.
class SecClient : public WiFiClientSecure {
public:
  int connectNamed(IPAddress ip, uint16_t port, const char* name, int32_t timeout_ms) {
    _timeout = timeout_ms;
    if (name) return WiFiClientSecure::connect(ip, port, name, nullptr, nullptr, nullptr);
    // No name (an address-literal profile, a discovered broker): the core falls back to the address's text as the
    // host, and sends it as SNI, which RFC 6066 section 3 does not allow. It offers no way to say "no name", so hold the
    // handshake back, clear the host and then start it (#212).
    setPlainStart();
    if (!WiFiClientSecure::connect(ip, port, nullptr, nullptr, nullptr, nullptr)) return 0;
    if (mbedtls_ssl_set_hostname(&sslclient->ssl_ctx, nullptr) != 0) { stop(); return 0; }
    return startTLS();
  }
  // Frees the peer's certificate chain the session keeps after the handshake. The broker is authenticated (or found
  // unanchored) before this runs, and nothing reads the chain later: no renegotiation, no resumption. With F2's chain of
  // three RSA certificates that is about 10 KB of heap for the whole session (#100). It is what mbedTLS does itself
  // with MBEDTLS_SSL_KEEP_PEER_CERTIFICATE off, done after our own checks rather than before them.
  void dropPeerChain() {
    if (!sslclient) return;
    mbedtls_ssl_session* s = sslclient->ssl_ctx.MBEDTLS_PRIVATE(session);
    if (!s || !s->MBEDTLS_PRIVATE(peer_cert)) return;
    mbedtls_x509_crt_free(s->MBEDTLS_PRIVATE(peer_cert));
    mbedtls_free(s->MBEDTLS_PRIVATE(peer_cert));
    s->MBEDTLS_PRIVATE(peer_cert) = nullptr;
  }
  static MqttCertTime certTime(const mbedtls_x509_time& t) { return {t.year, t.mon, t.day, t.hour, t.min, t.sec}; }

  // Every certificate presented, and the CA, inside its validity dates at the device's clock.
  static bool datesHold(const mbedtls_x509_crt* peer, const mbedtls_x509_crt& ca) {
    const time_t secs = time(nullptr);
    struct tm tm_now;
    gmtime_r(&secs, &tm_now);
    const MqttCertTime now = {tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday, tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec};
    for (const mbedtls_x509_crt* c = peer; c; c = c->next) {
      if (!mqttCertDatesHold(certTime(c->valid_from), certTime(c->valid_to), now)) return false;
    }
    return mqttCertDatesHold(certTime(ca.valid_from), certTime(ca.valid_to), now);
  }

  // True when the peer's certificate chains to the CA (base64 DER) and, when `name` is given, carries that name.
  // A device whose clock has not been set cannot judge validity dates, so for it the dates are not asked; the chain,
  // the signatures and the name are always checked.
  // `why` says what failed when it is false: the chain or the name (AnchorMismatch), or only the validity dates (Expired).
  bool chainsTo(const char* ca_b64, const char* name, bool dates_unknown, MqttVerify* why) {
    const mbedtls_x509_crt* peer = getPeerCertificate();
    uint8_t* der = (uint8_t*)malloc(MqttProfile::CA_B64_MAX / 4 * 3 + 3);   // heap: the worker's stack is sized for the handshake
    if (!peer || !der) { free(der); return false; }
    int n = mqttCaDecode(ca_b64, der, MqttProfile::CA_B64_MAX / 4 * 3 + 3);
    mbedtls_x509_crt ca;
    mbedtls_x509_crt_init(&ca);
    bool ok = false;
    if (n > 0 && mbedtls_x509_crt_parse_der(&ca, der, (size_t)n) == 0) {
      uint32_t flags = 0;
      mbedtls_x509_crt_verify(const_cast<mbedtls_x509_crt*>(peer), &ca, nullptr, name, &flags, nullptr, nullptr);
      flags &= ~(uint32_t)(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE);   // judged below, whatever the library's build
      const bool chain = flags == 0;
      ok = chain && (dates_unknown || datesHold(peer, ca));
      if (why) *why = ok ? MqttVerify::Verified : chain ? MqttVerify::Expired : MqttVerify::AnchorMismatch;
    }
    mbedtls_x509_crt_free(&ca);
    free(der);
    if (!ok && why && *why == MqttVerify::None) *why = MqttVerify::AnchorMismatch;   // no CA to judge against: not the anchor
    return ok;
  }
};

class Esp32Net : public MqttNet {
  WiFiClient* _plain = nullptr;
  SecClient* _sec = nullptr;
  uint32_t _held = 0;                 // the TLS input buffer reported to the heap floor while _sec exists
  WiFiClient _none;                   // handed out only when nothing is open
  Worker _worker{WORKER_STACK_BYTES, "mqttconn"};
  Worker _browser{BROWSE_STACK_BYTES, "mqttbrowse"};
  char _hostname[24] = {0};
  bool _mdns_up = false;
  MqttNetDiag _d;                     // the last resolve() and open(), written by the connect worker

  // One browse's findings, both service types.
  struct Found {
    MqttResponder res[8];
    int n = 0;
    uint16_t raw = 0, noaddr = 0;   // results returned, and those with no IPv4 address

    void clear() { n = 0; raw = 0; noaddr = 0; }

    void add(mdns_result_t* r, bool secure) {
      for (mdns_result_t* it = r; it; it = it->next) {
        raw++;
        uint32_t addr = 0;
        for (mdns_ip_addr_t* a = it->addr; a; a = a->next) {
          if (a->addr.type == ESP_IPADDR_TYPE_V4) {
            uint32_t v = a->addr.u_addr.ip4.addr;   // network order in memory
            addr = ((v & 0xFF) << 24) | (((v >> 8) & 0xFF) << 16) | (((v >> 16) & 0xFF) << 8) | ((v >> 24) & 0xFF);
            break;
          }
        }
        if (!addr) { noaddr++; continue; }   // counted past the cap too, so raw - noaddr is what had an address
        if (n >= 8) continue;                // no room: still counted in raw
        MqttResponder& m = res[n++];
        m.addr = addr;
        m.port = it->port;
        m.secure = secure;
        m.site[0] = 0;
        for (size_t t = 0; t < it->txt_count; t++) {
          if (it->txt[t].key && strcmp(it->txt[t].key, "site") == 0 && it->txt[t].value) {
            strncpy(m.site, it->txt[t].value, sizeof(m.site) - 1);
            m.site[sizeof(m.site) - 1] = 0;
          }
        }
      }
    }
  };
  Found _found;                       // the browse being reported (main loop)
  Found _ufound;                      // written only by the browse worker's job, read once that worker is idle
  bool _uni = false;                  // this browse runs on the browse worker
  mdns_search_once_t* _q = nullptr;   // the multicast fallback's running query
  uint8_t _phase = 0;                 // of the fallback: 0: _secure-mqtt._tcp, 1: _mqtt._tcp

  // The browse worker's job: each service type asked with the QU bit set (MDNS_QUERY_UNICAST), which asks responders
  // for a unicast answer. A responder answering a plain (QM) query multicasts it, and on the first hardware run a
  // board saw no multicast answer while a unicast one connected on the first browse. Each query waits its 2.5 s.
  static void browseJob(void* self) {
    Found& f = static_cast<Esp32Net*>(self)->_ufound;
    f.clear();
    for (int phase = 0; phase < 2; phase++) {
      mdns_result_t* r = nullptr;
      if (mdns_query_generic(NULL, phase == 0 ? "_secure-mqtt" : "_mqtt", "_tcp", MDNS_TYPE_PTR, MDNS_QUERY_UNICAST,
                             2500, 8, &r) == ESP_OK) {
        f.add(r, phase == 0);
      }
      if (r) mdns_query_results_free(r);
    }
  }

  // The fallback, when the browse worker is still busy with an abandoned browse (or on ESP-IDF 4): the component's
  // asynchronous query, which asks a PTR question as QM (multicast answers only).
  void startQuery() {
    _q = mdns_query_async_new(NULL, _phase == 0 ? "_secure-mqtt" : "_mqtt", "_tcp", MDNS_TYPE_PTR, 2500, 8, NULL);
  }

  int report(MqttResponder* out, int max) {
    int n = _found.n < max ? _found.n : max;
    for (int k = 0; k < n; k++) out[k] = _found.res[k];
    return n;
  }

public:
  void init(const char* node_id) override { snprintf(_hostname, sizeof(_hostname), "mecon-%s", node_id); }

  bool linkUp() override { return WiFi.status() == WL_CONNECTED; }

  bool resolve(const char* host, uint32_t& addr) override {
    IPAddress ip;
    _d.dns_code_set = false;
    const int hr = WiFi.hostByName(host, ip);   // 1 on success, else the resolver's error (lwIP err_t, or the library's own)
    if (hr != 1) { _d.dns_code = hr; _d.dns_code_set = true; return false; }
    addr = ((uint32_t)ip[0] << 24) | ((uint32_t)ip[1] << 16) | ((uint32_t)ip[2] << 8) | (uint32_t)ip[3];
    return addr != 0;
  }

  void browseBegin() override {
    // The responder is started once and kept: restarting it for every browse costs a task and heap each time.
    if (!_mdns_up) _mdns_up = MDNS.begin(_hostname);
    if (_q) { mdns_query_async_delete(_q); _q = nullptr; }   // a browse the controller abandoned
    _phase = 0;
    _found.clear();
    _uni = false;
    if (!_mdns_up) return;
#if ESP_IDF_VERSION_MAJOR >= 5
    if (_browser.start(&Esp32Net::browseJob, this)) { _uni = true; return; }
#endif
    startQuery();
  }

  int browsePoll(MqttResponder* out, int max) override {
    if (_uni) {
      if (!_browser.idle()) return -1;   // still asking
      _uni = false;
      _found = _ufound;                  // the job is done: everything it wrote is visible (Worker::idle)
      return report(out, max);
    }
    if (!_q) return 0;   // could not start: a browse that found nothing
    mdns_result_t* r = nullptr;
#if ESP_IDF_VERSION_MAJOR >= 5   // ESP-IDF 5 also reports the number of results
    uint8_t nres = 0;
    if (!mdns_query_async_get_results(_q, 0, &r, &nres)) return -1;   // still running
#else
    if (!mdns_query_async_get_results(_q, 0, &r)) return -1;   // still running
#endif
    _found.add(r, _phase == 0);
    mdns_query_results_free(r);
    mdns_query_async_delete(_q);
    _q = nullptr;
    if (_phase == 0) {
      _phase = 1;
      startQuery();
      if (_q) return -1;
    }
    return report(out, max);
  }

  void browseRaw(uint16_t& raw, uint16_t& noaddr) const override { raw = _found.raw; noaddr = _found.noaddr; }

  // The TLS input record buffer: the configured content length plus the 512 B record overhead (docs/PLATFORM.md).
  static uint32_t tlsInputBufferBytes() {
#if defined(MBEDTLS_SSL_IN_CONTENT_LEN)
    return (uint32_t)MBEDTLS_SSL_IN_CONTENT_LEN + 512;
#else
    return HEAP_FLOOR_TLS_SESSION_BYTES;
#endif
  }

  MqttNetDiag diag() const override { return _d; }

  MqttOpen open(const MqttOpenArgs& a) override {
    close();
    _d.tls_code_set = false;
    _d.verify = MqttVerify::None;
    IPAddress ip((a.addr >> 24) & 255, (a.addr >> 16) & 255, (a.addr >> 8) & 255, a.addr & 255);
    if (a.tls) {
      _sec = new SecClient();
      if (!_sec) return MqttOpen::Tls;
      _held = tlsInputBufferBytes(); heapFloor().holdSession(_held);   // the input record buffer is taken from here on (heap floor)
      // The handshake runs without the library's chain validation; the broker is authenticated afterwards by the
      // anchor: a leaf fingerprint, or a chain to a CA certificate (and the host name, when the profile has one). A TLS
      // profile without an anchor is encrypted but unauthenticated, and the controller reports it as such.
      _sec->setInsecure();
      _sec->setHandshakeTimeout((a.timeout_ms + 999) / 1000);
      if (!_sec->connectNamed(ip, a.port, a.name, (int32_t)a.timeout_ms)) {
        char why[2];
        _d.tls_code = _sec->lastError(why, sizeof(why));   // mbedTLS's own code for the failed connect or handshake (0: none kept)
        _d.tls_code_set = _d.tls_code != 0;
        close();
        return MqttOpen::Tls;
      }
      _d.tls_code = 0;
      _d.tls_code_set = true;   // the handshake itself went through
      if (a.ca_b64 && !_sec->chainsTo(a.ca_b64, a.name, a.dates_unknown, &_d.verify)) {
        _d.tls_code = MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
        close();
        return MqttOpen::Pin;
      }
      if (!a.ca_b64 && a.anchor_hex && !_sec->verify(a.anchor_hex, nullptr)) {
        _d.tls_code = MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
        _d.verify = MqttVerify::AnchorMismatch;
        close();
        return MqttOpen::Pin;
      }
      _d.verify = (a.ca_b64 || a.anchor_hex) ? MqttVerify::Verified : MqttVerify::NoAnchor;
      _sec->dropPeerChain();   // authenticated: the chain is not needed again
      return MqttOpen::Ok;
    }
    _plain = new WiFiClient();
    if (!_plain) return MqttOpen::Tcp;
    return _plain->connect(ip, a.port, (int32_t)a.timeout_ms) ? MqttOpen::Ok : MqttOpen::Tcp;
  }

  Client& client() override {
    if (_sec) return *_sec;
    if (_plain) return *_plain;
    return _none;
  }

  bool asyncStart(void (*job)(void*), void* arg) override { return _worker.start(job, arg); }
  bool asyncIdle() override { return _worker.idle(); }

  void close() override {
    if (_sec) { _sec->stop(); delete _sec; _sec = nullptr; }   // frees the TLS context, the large heap user
    if (_held) { heapFloor().releaseSession(_held); _held = 0; }
    if (_plain) { _plain->stop(); delete _plain; _plain = nullptr; }
  }
};
}  // namespace

MqttNet& mqttPlatformNet() {
  static Esp32Net n;
  return n;
}

MqttNet& updatePlatformNet() {
  static Esp32Net n;
  return n;
}
#endif
