// Companion prefs across the MeshCore 1.19.0 merge: a prefs file the 1.18.0-based firmware saved loads into the
// 1.19.0-based one with every setting kept and the new settings at their defaults, and is saved again in a form that
// loads back the same.
#define ENABLE_WIFI_INTERFACE 1
#define ENABLE_CONNMODE 1
#define BLE_PIN_CODE 123456
#define ENABLE_USB_INTERFACE 1
#include <gtest/gtest.h>
#include <cstdio>
#include <cstring>
#include <string>

#include "../../src/helpers/CompanionNodePrefs.h"


// CommonRadioPrefs.cpp needs the board layer (target.h); the radio settings are not under test here.
bool CommonRadioPrefs::setByKey(const char*, const char*) { return false; }
bool CommonRadioPrefs::getByKey(const char*, char*, size_t) { return false; }
bool CommonRadioPrefs::handleCommand(const char*, uint32_t, char*) { return false; }

class ReplayStream : public Stream {
  const char* _text;
  int _pos = 0;
  int _len;
public:
  explicit ReplayStream(const char* text) : _text(text), _len(strlen(text)) { }
  int available() override { return _len - _pos; }
  int read() override { return _pos < _len ? _text[_pos++] : -1; }
  int peek() override { return _pos < _len ? _text[_pos] : -1; }
};

class CaptureStream : public Stream {
  std::string _text;
  size_t emit(long long value) {
    char text[24];
    int length = snprintf(text, sizeof(text), "%lld", value);
    return write(reinterpret_cast<const uint8_t*>(text), length);
  }
public:
  size_t write(uint8_t value) override { _text.push_back(static_cast<char>(value)); return 1; }
  size_t write(const uint8_t* buffer, size_t size) override { _text.append(reinterpret_cast<const char*>(buffer), size); return size; }
  size_t print(unsigned char value, int = DEC) override { return emit(value); }
  size_t print(int value, int = DEC) override { return emit(value); }
  size_t print(unsigned int value, int = DEC) override { return emit(value); }
  size_t print(long value, int = DEC) override { return emit(value); }
  size_t print(unsigned long value, int = DEC) override { return emit(value); }
  size_t print(long long value, int = DEC) override { return emit(value); }
  size_t print(unsigned long long value, int = DEC) override { return emit(value); }
  size_t print(double value, int digits = 2) override {
    char text[40];
    int length = snprintf(text, sizeof(text), "%.*f", digits, value);
    return write(reinterpret_cast<const uint8_t*>(text), length);
  }
  const std::string& text() const { return _text; }
};


// What the 1.18.0-based Companion (main before the merge, a Wi-Fi and connectivity-mode build) saved for these settings,
// recorded from that build's own NodePrefs::saveSerial; the radio floats as the device's Print writes them (4 places).
static const char* SAVED_118 =
  "{name:\"Old118\",posture:1,lat:0,lon:0,radio:{freq:869.5250,bw:250.0000,sf:11,cr:5,cad:0,int_thr:0,rxgain:0,"
  "fem_rxgain:0,fem_txgain:0,tx:14,af:0,rxdelay:0,f_txdelay:0,d_txdelay:0,agc_int:0,hash_mode:0,multi_ack:0},"
  "gps:{en:1,int:0,adv_loc:1},repeat:{disable:1},comp:{auto_max:0,defs_nm:\"\","
  "defs_key:\"00000000000000000000000000000000\",pin:654321,buzz_q:1,vibe_q:0,auto_add:0,man_add:1,tel_base:0,"
  "tel_loc:2,tel_env:0,tz_offset:-5,conn_mode:1},batt_guard:{en:0,low:3550,crit:3400,margin:100,wake:900},custom:{},"
  "wifi:{ssid:\"net0\",pwd:\"pw0-fake\",enabled:1,p0:50,p1:50,s1:\"\",w1:\"\",p2:50,s2:\"\",w2:\"\",p3:50,s3:\"\",w3:\"\","
  "p4:50,s4:\"\",w4:\"\",p5:50,s5:\"\",w5:\"\",p6:50,s6:\"\",w6:\"\",p7:50,s7:\"\",w7:\"\",p8:50,s8:\"\",w8:\"\",p9:50,"
  "s9:\"\",w9:\"\"}}";

static void expectOldSettings(const NodePrefs& p) {
  EXPECT_STREQ("Old118", p.node_name);
  EXPECT_EQ(1, p.posture);
  EXPECT_NEAR(869.525f, p.freq, 0.001f);
  EXPECT_NEAR(250.0f, p.bw, 0.001f);
  EXPECT_EQ(11, p.sf);
  EXPECT_EQ(5, p.cr);
  EXPECT_EQ(14, p.tx_power_dbm);
  EXPECT_EQ(1, p.gps_enabled);
  EXPECT_EQ(1, p.advert_loc_policy);
  EXPECT_EQ(654321u, p.ble_pin);
  EXPECT_EQ(1, p.buzzer_quiet);
  EXPECT_EQ(1, p.manual_add_contacts);
  EXPECT_EQ(2, p.telemetry_mode_loc);
  EXPECT_FLOAT_EQ(-5.0f, p.tz_offset);   // an int8 then, a float now: the same number
  EXPECT_EQ(1, p.connectivity_mode);
  EXPECT_STREQ("net0", p.wifi_profiles.ssid(0));
  EXPECT_STREQ("pw0-fake", p.wifi_profiles.pwd(0));
  EXPECT_EQ(1, p.wifi_enabled);
}

TEST(PrefsUpgrade, A118FileLoadsWithEverySettingKeptAndTheNewOnesAtTheirDefaults) {
  ReplayStream in(SAVED_118);
  NodePrefs p;
  ASSERT_TRUE(p.loadSerial(in));
  expectOldSettings(p);
  NodePrefs fresh;   // what 1.19.0 added keeps its default: no key for it in the old file
  EXPECT_FLOAT_EQ(fresh.adc_multiplier, p.adc_multiplier);
  EXPECT_EQ(fresh.gps_period, p.gps_period);
  EXPECT_EQ(fresh.ble_name[0], p.ble_name[0]);
}

TEST(PrefsUpgrade, ThatFileSavedAgainLoadsBackTheSame) {
  ReplayStream in(SAVED_118);
  NodePrefs p;
  ASSERT_TRUE(p.loadSerial(in));
  CaptureStream out;
  ASSERT_TRUE(p.saveSerial(out));
  ReplayStream again(out.text().c_str());
  NodePrefs q;
  ASSERT_TRUE(q.loadSerial(again));
  expectOldSettings(q);
}

// For the reverse check (a 1.18.0-based image reading what this build saves after a revert): the file this build writes
// with a fractional time-zone offset. Printed, not asserted; the PR records what the old image made of it.
TEST(PrefsUpgrade, PrintsAFileWithAFractionalOffset) {
  ReplayStream in(SAVED_118);
  NodePrefs p;
  ASSERT_TRUE(p.loadSerial(in));
  p.tz_offset = 5.5f;
  CaptureStream out;
  ASSERT_TRUE(p.saveSerial(out));
  EXPECT_NE(std::string::npos, out.text().find("tz_offset:5.5"));
  printf("NEW119<<%s>>NEW119\n", out.text().c_str());
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
