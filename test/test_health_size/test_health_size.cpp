// The health snapshot at its longest fits the stream's data buffer, and the signed event around it fits the event buffer
// (Streams.h STREAM_DATA_BYTES and STREAM_EVENT_BYTES). Every member is written by the code the firmware runs
// (writeHealthHead, writeContactCounts), with the guard's block and the bench offset in, as on a bench build of a
// board with the protective sleep. Numbers the test can set are set to the widest their type holds; the three it cannot
// reach from here (the level's change count, the recovery voltage and the guard's effective state) are counted at their
// widest instead. A new numeric member is caught: every number in the output must have a known width.
//
// This translation unit is built as a bench build of a guard board. No other native source writes the guard's members.
#define BATTERY_SLEEP_BOARD
#define MECON_BATTERY_TEST_OFFSET
#include <gtest/gtest.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <regex>
#include <string>
#include "helpers/iface/Streams.h"

namespace BatterySleep {
int16_t& testOffset() {
  static int16_t v = 2000;   // the CLI's largest offset (CLI_REFERENCE.md: battery test offset 0-2000)
  return v;
}
void testOffsetCommit() {}
}  // namespace BatterySleep

using namespace Iface;
using namespace BatterySleep;

namespace {

struct FakeBoard {
  bool hasUsbPowerDetect() const { return true; }
  bool isUsbPowered() const { return true; }   // "external", the longest power_source
};

// The widest each numeric member can be, from its type at the source (HealthHead, State, BatteryLevel, the CLI's bound).
const std::map<std::string, size_t> WIDEST = {
    {"uptime_s", 10},            // uint32_t
    {"free", 10}, {"largest", 10}, {"min_free", 10}, {"loop_stack_free", 10},
    {"worker_stack_free", 10}, {"psram_free", 10},   // uint32_t
    {"battery_mv", 5},           // uint16_t
    {"battery_level_changes", 5},   // uint16_t
    {"failed_recoveries", 3},    // uint8_t
    {"sleeps", 5}, {"interval_s", 5}, {"recover_mv", 5},   // uint16_t
    {"test_offset_mv", 4},       // 0-2000
    {"count", 5}, {"capacity", 5},   // a contact store: far below 65536 on every board
};
const size_t EFFECTIVE_WIDEST = 39;   // writeSleepState's eff[40]

// The size the snapshot would have with every number and the effective state at their widest.
size_t widest(const std::string& json) {
  size_t extra = 0;
  std::regex num("\"([a-z_]+)\":([0-9]+)");
  for (std::sregex_iterator it(json.begin(), json.end(), num), end; it != end; ++it) {
    const std::string key = (*it)[1], digits = (*it)[2];
    auto w = WIDEST.find(key);
    EXPECT_NE(w, WIDEST.end()) << "a numeric member with no known width: " << key;
    if (w != WIDEST.end() && w->second > digits.size()) extra += w->second - digits.size();
  }
  std::smatch m;
  std::regex eff("\"effective\":\"([^\"]*)\"");
  EXPECT_TRUE(std::regex_search(json, m, eff));
  if (m.size() > 1 && m[1].length() < (long)EFFECTIVE_WIDEST) extra += EFFECTIVE_WIDEST - m[1].length();
  return json.size() + extra;
}

// The guard on, a critical level, and its block at the widest values it can hold.
State g_state;
void guardAtItsWidest() {
  BatteryLevel& bl = batteryLevel();
  bl.settings().enabled = 1;
  uint32_t now = 0;
  for (int k = 0; k < 2; k++)
    for (int i = 0; i < BatteryLevel::WINDOW_READINGS; i++) {
      bl.sample(now, 3300);
      now += BatteryLevel::SAMPLE_MS;
    }
  clear(g_state);
  g_state.enabled = 1;
  g_state.low_mv = 3550; g_state.critical_mv = 3400; g_state.margin_mv = 100; g_state.wake_s = 900;
  g_state.interval_s = 900;
  seal(g_state);
  controller().tick(now, g_state, bl, false, 0, nullptr, nullptr);
  g_state.entry = E_EMERGENCY;            // the longest entry name
  g_state.recovery = V_SENSOR_INVALID;    // the longest recovery name
  g_state.failed = UINT8_MAX;
  g_state.sleeps = UINT16_MAX;
  g_state.interval_s = UINT16_MAX;
  seal(g_state);
}

std::string snapshot(bool nrf52) {
  HealthHead h;
  h.uptime_s = UINT32_MAX;
  h.heap_known = true;
  h.free = h.largest = h.min_free = h.loop_stack_free = UINT32_MAX;
  if (nrf52) h.worker_stack_free = UINT32_MAX;   // the nRF52 worker's stack (#158)
  else h.psram = UINT32_MAX;                     // an ESP32's PSRAM; no board has both
  h.battery_mv = UINT16_MAX;
  static char data[STREAM_DATA_BYTES * 2];   // room to see how far past the buffer it would go
  JsonWriter w(data, sizeof(data));
  w.beginObject();
  FakeBoard b;
  writeHealthHead(w, h, &b, true);
  writeContactCounts(w, 65535, 65535);
  w.endObject();
  EXPECT_TRUE(w.ok());
  return std::string(data, w.size());
}

}  // namespace

TEST(HealthSize, TheGuardMembersAreAllWritten) {
  guardAtItsWidest();
  const std::string j = snapshot(true);
  for (const char* k : {"\"last_entry\":\"emergency\"", "\"last_recovery\":\"sensor-invalid\"", "\"failed_recoveries\":255",
                        "\"sleeps\":65535", "\"interval_s\":65535", "\"recover_mv\":", "\"test_offset_mv\":2000",
                        "\"power_source\":\"external\"", "\"worker_stack_free\":4294967295"})
    EXPECT_NE(j.find(k), std::string::npos) << k << " in " << j;
}

TEST(HealthSize, TheWidestSnapshotFitsTheStreamBufferOnEveryPlatform) {
  guardAtItsWidest();
  for (bool nrf52 : {true, false}) {
    const size_t n = widest(snapshot(nrf52));
    printf("widest health snapshot, %s: %u bytes (buffer %u)\n", nrf52 ? "nRF52" : "ESP32", (unsigned)n, (unsigned)STREAM_DATA_BYTES);
    EXPECT_LE(n + 1, STREAM_DATA_BYTES) << (nrf52 ? "nRF52" : "ESP32") << ": " << n << " bytes and the terminator";
  }
}

TEST(HealthSize, TheSignedEventAroundTheWidestDataFitsTheEventBuffer) {
  guardAtItsWidest();
  // The data as wide as the buffer allows, in the longest envelope: every number at its widest and the longest name.
  std::string data = snapshot(true);
  data.insert(data.size() - 1, std::string(STREAM_DATA_BYTES - 1 - data.size(), ' '));
  ASSERT_EQ(data.size(), STREAM_DATA_BYTES - 1);
  static char ev[STREAM_EVENT_BYTES];
  const std::string name(STREAM_NAME_MAX, 'n');
  const int n = writeEvent(ev, sizeof(ev), name.c_str(), UINT32_MAX, UINT32_MAX, true, INT64_MIN, data.c_str());
  ASSERT_GT(n, 0) << "the envelope did not fit";
  EXPECT_LE((size_t)n, EVENT_ENVELOPE_FIXED + STREAM_NAME_MAX + data.size());
  // Provenance::sign needs its tail and the signature member beside the event, and the terminator (EVENT_SIGN_ROOM)
  EXPECT_LE((size_t)n + EVENT_SIGN_ROOM, sizeof(ev));
}

TEST(HealthSize, TheSignatureRoomIsWhatTheSignerAdds) {
  // Provenance::sign, with no extra members: the event's closing brace gives way to ,"usig_boot":<u32>,"usig_seq":<u32>
  // (45 at their widest), then ,"usig":"<88 base64>"} (99), then the terminator.
  EXPECT_EQ(EVENT_SIGN_ROOM, 45u + 99u + 1u);
  // writeEvent at its widest is the fixed envelope (written for a two-digit version) less one digit, the name, the data
  char ev[EVENT_ENVELOPE_FIXED + 8];
  const int n = writeEvent(ev, sizeof(ev), "nn", UINT32_MAX, UINT32_MAX, true, INT64_MIN, "{}");
  EXPECT_EQ((size_t)n, EVENT_ENVELOPE_FIXED - 1 + 2 + 2);
}

TEST(HealthSize, AWriterThatOverflowsSaysHowMuchItNeeded) {
  char small[8];
  JsonWriter w(small, sizeof(small));
  w.beginObject();
  w.key("uptime_s"); w.unum(UINT32_MAX);
  w.endObject();
  EXPECT_FALSE(w.ok());
  EXPECT_EQ(w.wanted(), strlen("{\"uptime_s\":4294967295}") + 1);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
