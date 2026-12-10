#pragma once
// The compact report (docs/contract/TELEMETRY.md section "Compact reports over LoRa"): a small binary subset of the telemetry
// producers, signed like every event. Little-endian. Pure logic, for the native tests.
//
//   0x1E | version | fields | boot u32 | seq u32 | time u32 (0: unknown) | the fields, in bit order | signature (64)
//
// A field the board cannot produce is absent from `fields`: never a made-up zero.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace Iface {

const uint8_t REPORT_MARKER = 0x1E;
const uint8_t REPORT_VERSION = 1;
const size_t REPORT_HEADER = 15;
const size_t REPORT_SIG = 64;
const size_t REPORT_COUNTERS_BYTES = 16;   // the counters field
const size_t REPORT_CONNECTIVITY_BYTES = 3;   // the connectivity field: all five fields still fit REPORT_MAX
const size_t REPORT_MAX = 132;   // what an anonymous datagram takes after its tag

enum ReportField : uint8_t { RF_HEALTH = 1, RF_RADIO = 2, RF_LOCATION = 4, RF_COUNTERS = 8, RF_CONNECTIVITY = 16 };
const uint8_t RF_ALL = RF_HEALTH | RF_RADIO | RF_LOCATION | RF_COUNTERS | RF_CONNECTIVITY;
const uint8_t RF_PRIVATE = RF_LOCATION;   // what a caller must be allowed to read, and what a channel never carries

const uint16_t REPORT_NONE16 = 0xFFFF;
const int8_t REPORT_NONE8 = 0x7F;

// The connectivity field (#790): mode, Wi-Fi state, MQTT state and BLE, the connectivity stream's states as codes.
const uint8_t CONN_MODE_NONE = 0, CONN_MODE_BLE = 1, CONN_MODE_WIFI = 2;   // NONE: a build with no connectivity mode
const uint8_t CONN_NONE = 0xFF;            // a byte the board has no source for (no Wi-Fi stack, ...)
const uint8_t CONN_MQTT_NONE = 0x0F;       // the low nibble of the last byte: no MQTT in this build
const uint8_t CONN_BLE_CONNECTED = 0x10;   // a central holds the BLE link
const uint8_t CONN_BLE_PRESENT = 0x20;     // the build has BLE: CONN_BLE_CONNECTED means something (0 while the stack is off)

struct ReportData {
  uint32_t uptime_s = 0;
  uint16_t heap_free_kb = REPORT_NONE16, battery_mv = REPORT_NONE16;
  uint32_t rx_total = 0, tx_total = 0;
  uint8_t err_flags = 0;
  int8_t noise_dbm = REPORT_NONE8, last_rssi = REPORT_NONE8, last_snr_q = REPORT_NONE8;   // SNR in quarters of a dB
  bool fix = false;
  int32_t lat_e6 = 0, lon_e6 = 0;
  int16_t alt_m = 0;
  uint8_t sats = 0;
  uint16_t age_s = REPORT_NONE16;
  uint16_t rx_dup = 0, rx_dropped = 0, rx_unparsable = 0, tx_failed = 0, queue_full = 0, cad_retries = 0, duty_holds = 0;   // low 16 bits
  uint8_t queue_depth = 0, queue_free = 0;   // saturating at 255
  uint8_t conn_mode = CONN_NONE, conn_wifi = CONN_NONE;   // WifiState as its code
  uint8_t conn_link = CONN_MQTT_NONE;   // low nibble: MqttState as its code (0 Off), or CONN_MQTT_NONE; then the BLE bits
};

// The size of the fields a report carries, in bit order, without header or signature.
inline size_t reportFieldsLen(uint8_t fields) {
  return ((fields & RF_HEALTH) ? 8 : 0) + ((fields & RF_RADIO) ? 12 : 0) + ((fields & RF_LOCATION) ? 14 : 0) +
         ((fields & RF_COUNTERS) ? REPORT_COUNTERS_BYTES : 0) + ((fields & RF_CONNECTIVITY) ? REPORT_CONNECTIVITY_BYTES : 0);
}

inline uint8_t* put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); return p + 2; }
inline uint8_t* put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); return p + 4; }

// The report without its signature; its length, or 0 when it does not fit with the signature. `fields`: what this board has.
inline size_t encodeReport(uint8_t* out, size_t cap, uint8_t fields, uint32_t boot, uint32_t seq, uint32_t time_s, const ReportData& d) {
  if (cap > REPORT_MAX) cap = REPORT_MAX;
  const size_t need = REPORT_HEADER + reportFieldsLen(fields) + REPORT_SIG;
  if (need > cap || (fields & ~RF_ALL)) return 0;
  uint8_t* p = out;
  *p++ = REPORT_MARKER; *p++ = REPORT_VERSION; *p++ = fields;
  p = put32(p, boot); p = put32(p, seq); p = put32(p, time_s);
  if (fields & RF_HEALTH) { p = put32(p, d.uptime_s); p = put16(p, d.heap_free_kb); p = put16(p, d.battery_mv); }
  if (fields & RF_RADIO) {
    p = put32(p, d.rx_total); p = put32(p, d.tx_total);
    *p++ = d.err_flags; *p++ = (uint8_t)d.noise_dbm; *p++ = (uint8_t)d.last_rssi; *p++ = (uint8_t)d.last_snr_q;
  }
  if (fields & RF_LOCATION) {
    *p++ = d.fix ? 1 : 0; p = put32(p, (uint32_t)d.lat_e6); p = put32(p, (uint32_t)d.lon_e6);
    p = put16(p, (uint16_t)d.alt_m); *p++ = d.sats; p = put16(p, d.age_s);
  }
  if (fields & RF_COUNTERS) {
    p = put16(p, d.rx_dup); p = put16(p, d.rx_dropped); p = put16(p, d.rx_unparsable); p = put16(p, d.tx_failed);
    p = put16(p, d.queue_full); p = put16(p, d.cad_retries); p = put16(p, d.duty_holds);
    *p++ = d.queue_depth; *p++ = d.queue_free;
  }
  if (fields & RF_CONNECTIVITY) { *p++ = d.conn_mode; *p++ = d.conn_wifi; *p++ = d.conn_link; }
  return (size_t)(p - out);
}

}  // namespace Iface
