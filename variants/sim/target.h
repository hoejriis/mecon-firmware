// Simulated board: Linux host process, simulated LoRa radio, filesystem and serial.
#pragma once

#include <Arduino.h>
#include <Mesh.h>
#include <helpers/SensorManager.h>
#include <helpers/KeyValueStore.h>
#include "sim_toa.h"

#ifndef LORA_CR
#define LORA_CR 5
#endif

class SimBoard : public mesh::MainBoard {
public:
  void begin() {}
  void attachDynamicPrefs(KeyValueStore*) {}
  void setInhibitSleep(bool) {}
  void sleep(uint32_t) override {}
  // The battery voltage in mV, from "<dir>.batt" (one number, read at every call, so a test changes it while the node
  // runs; 0 reads as a board that cannot measure it). No file: 4000.
  uint16_t getBattMilliVolts() override;
  const char* getManufacturerName() const override { return "Simulated Board"; }
  uint8_t getStartupReason() const override { return BD_STARTUP_NORMAL; }
  void reboot() override;     // exits with status 75 so the runner can restart the node
  // The reset that started this node, from "<dir>.reset" (one line, the reason as the ESP32 board words it, such as
  // "Panic / exception reset"), read at the first look and removed, so a test stages an abnormal reset for one boot.
  // No file: "Not available", as a board that cannot tell.
  uint32_t getResetReason() const override;
  const char* getResetReasonString(uint32_t reason) override;
  void powerOff() override;   // exits with status 0
};

class SimRTCClock : public mesh::RTCClock {
  uint32_t _base;
  uint64_t _set_at_us;
  bool _init;   // epoch is read from the command line on first use
  bool _set;
public:
  SimRTCClock();
  uint32_t getCurrentTime() override;
  void setCurrentTime(uint32_t t) override;
  bool isSet() override;
  void setGuess(uint32_t t) override;
};

// Radio that exchanges raw packets with the ether broker over a unix socket.
class SimRadio : public mesh::Radio {
  struct Rx { uint8_t data[256]; int len; float rssi, snr; };
  struct Impl;
  Impl* _i;
  float _freq, _bw; uint8_t _sf, _cr;
  int8_t _tx_dbm;
  uint32_t _n_recv, _n_sent, _n_err;
public:
  SimRadio();
  void begin() override;
  void loop() override;
  int recvRaw(uint8_t* bytes, int sz) override;
  uint32_t getEstAirtimeFor(int len_bytes) override;
  float packetScore(float snr, int packet_len) override;
  bool startSendRaw(const uint8_t* bytes, int len) override;
  bool isSendComplete() override;
  void onSendFinished() override;
  bool isInRecvMode() const override;
  bool isReceiving() override;
  int getNoiseFloor() const override { return -110; }
  float getLastRSSI() const override;
  float getLastSNR() const override;

  // Surface the examples use on the RadioLib wrappers.
  void setParams(float freq, float bw, uint8_t sf, uint8_t cr) { _freq = freq; _bw = bw; _sf = sf; _cr = cr; sendParams(); }
  void sendParams();
  void setTxPower(int8_t dbm) { _tx_dbm = dbm; }
  uint32_t getRngSeed();
  bool setRxBoostedGainMode(bool) { return false; }
  bool getRxBoostedGainMode() const { return false; }
  bool configSideDetectors(const uint8_t[], uint8_t, float) { return false; }
  void powerOff() {}
  uint32_t getPacketsRecv() const { return _n_recv; }
  uint32_t getPacketsRecvErrors() const { return _n_err; }
  uint32_t getPacketsSent() const { return _n_sent; }
  void resetStats() { _n_recv = _n_sent = _n_err = 0; }
  static uint16_t preambleSymbols(uint8_t sf) { return sf <= 8 ? 32 : 16; }

  // Lock-step virtual time (--lockstep): the broker owns the clock. lockstepJoin() connects before setup() and
  // returns the broker's time at the join; lockstepAdvance() reports "done, next due at abs_us" and blocks, reading
  // the socket, until the broker grants a time >= abs_us. Both return the granted (broker) time.
  uint64_t lockstepJoin();
  uint64_t lockstepAdvance(uint64_t abs_us);
private:
  void connectEther();
  bool readEther(bool block);
  bool parseFrames(bool stop_at_grant);
};

extern SimBoard board;
extern SimRadio radio_driver;
extern SimRTCClock rtc_clock;
// Readings for the environment stream, from "<node dir>.sensors": one "<channel> <quantity> <value>" per line
// (temperature, humidity, pressure, voltage), read on every query so a test can change them while the node runs.
// A GNSS receiver for the location stream, driven by a file beside the data directory, "<dir>.gps":
//   fix <lat_e6> <lon_e6> <alt_mm> <sats> [<age_s>]   or   nofix <sats>
// No file: the board has no receiver (getLocationProvider() is null).
class SimLocationProvider : public LocationProvider {
public:
  long getLatitude() override { return read().lat; }
  long getLongitude() override { return read().lon; }
  long getAltitude() override { return read().alt; }
  long satellitesCount() override { return read().sats; }
  bool isValid() override { return read().fix; }
  long getTimestamp() override { return 0; }
  void sendSentence(const char*) override {}
  void reset() override {}
  void begin() override {}
  void stop() override {}
  void loop() override {}
  bool isActive() override { return true; }
  bool fixAgeMs(uint32_t& out) const override;
private:
  struct State { bool fix = false; long lat = 0, lon = 0, alt = 0, sats = 0, age = -1; };
  State read() const;
};

// The settings `sensor list/get/set` reach: "gps" on a build with GPS (as the environment sensor manager has it), and twelve
// plain ones, "sim.s0" to "sim.s11", so that a list runs over more than one CLI page.
class SimSensorManager : public SensorManager {
public:
  bool querySensors(uint8_t requester_permissions, CayenneLPP& telemetry) override;
  LocationProvider* getLocationProvider() override;
  int getNumSettings() const override;
  const char* getSettingName(int i) const override;
  const char* getSettingValue(int i) const override;
  bool setSettingValue(const char* name, const char* value) override;
};
extern SimSensorManager sensors;

bool radio_init();
mesh::LocalIdentity radio_new_identity();

// The standalone Companion's user interface is compiled in (the real companion-new screens): a recording display and a
// scriptable button stand in for the OLED and the PRG button.
#ifdef DISPLAY_CLASS
#include "sim_display.h"
#include <UITask.h>
extern UITask ui_task;   // the role's screen task, the board's as on the hardware variants (sim_display.cpp)
#endif
