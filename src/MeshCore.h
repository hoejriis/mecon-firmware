#pragma once

#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include "helpers/GnssHealth.h"

#define MAX_HASH_SIZE        8
#define PUB_KEY_SIZE        32
#define PRV_KEY_SIZE        64
#define SEED_SIZE           32
#define SIGNATURE_SIZE      64
#define MAX_ADVERT_DATA_SIZE  32
#define CIPHER_KEY_SIZE     16
#define CIPHER_BLOCK_SIZE   16

// V1
#define CIPHER_MAC_SIZE      2
#define PATH_HASH_SIZE       1

#define MAX_PACKET_PAYLOAD  184
#define MAX_GROUP_DATA_LENGTH  (MAX_PACKET_PAYLOAD - CIPHER_BLOCK_SIZE - 3)
#define MAX_PATH_SIZE        64
#define MAX_TRANS_UNIT      255

#if MESH_DEBUG && ARDUINO
  #include <Arduino.h>
  #define MESH_DEBUG_PRINT(F, ...) Serial.printf("DEBUG: " F, ##__VA_ARGS__)
  #define MESH_DEBUG_PRINTLN(F, ...) Serial.printf("DEBUG: " F "\n", ##__VA_ARGS__)
#else
  #define MESH_DEBUG_PRINT(...) {}
  #define MESH_DEBUG_PRINTLN(...) {}
#endif

#if BRIDGE_DEBUG && ARDUINO
#define BRIDGE_DEBUG_PRINTLN(F, ...) Serial.printf("%s BRIDGE: " F, getLogDateTime(), ##__VA_ARGS__)
#else
#define BRIDGE_DEBUG_PRINTLN(...) {}
#endif

namespace mesh {

#define  BD_STARTUP_NORMAL     0  // getStartupReason() codes
#define  BD_STARTUP_RX_PACKET  1

class MainBoard {
public:
  virtual uint16_t getBattMilliVolts() = 0;
  virtual float getMCUTemperature() { return NAN; }
  virtual bool setAdcMultiplier(float multiplier) { return false; };
  virtual float getAdcMultiplier() const { return 0.0f; }
  virtual const char* getManufacturerName() const = 0;
  // Every name getManufacturerName() can return on this build, '|'-separated: a board whose name follows the parts it
  // finds at run time (the Heltec V4's front end) lists each, so one release manifest serves the build (UPDATES.md 4).
  virtual const char* getManufacturerNames() const { return getManufacturerName(); }
  virtual void onBeforeTransmit() { }
  virtual void onAfterTransmit() { }
  virtual void reboot() = 0;
  // A planned reboot (every path that calls reboot()) first runs this hook, so a link can end cleanly: the MQTT session
  // sends a DISCONNECT and the broker publishes no last will (#821). Boards call runBeforeReboot() at the top of reboot().
  // An unplanned reset (watchdog, panic, power loss) never goes through here.
  typedef void (*BeforeRebootFn)();
  static BeforeRebootFn& beforeRebootHook() { static BeforeRebootFn fn = nullptr; return fn; }
  static void runBeforeReboot() { BeforeRebootFn fn = beforeRebootHook(); if (fn) fn(); }
  virtual void powerOff() { /* no op */ }
  // Called by example setup() functions to signal that boot is complete.
  // Boards may override to stop a boot-indicator LED sequence or similar.
  // Default no-op: boards that don't care need not implement anything.
  virtual void onBootComplete() { /* no op */ }
  virtual uint32_t getIRQGpio() { return -1; } // not supported. Returns DIO1 (SX1262) and DIO0 (SX127x)
  virtual void sleep(uint32_t secs)  { /* no op */ }
  virtual uint32_t getGpio() { return 0; }
  virtual void setGpio(uint32_t values) {}
  virtual uint8_t getStartupReason() const = 0;
  virtual bool getBootloaderVersion(char* version, size_t max_len) { return false; }
  virtual bool startOTAUpdate(const char* id, char reply[]) { return false; }   // not supported

  // Power management interface (boards with power management override these)
  virtual bool isPwrMgtInitialised() const { return false; }
  virtual bool isExternalPowered() { return false; }
  // True while a board can identify an active battery-charging source.
  virtual bool isChargerActive() { return false; }
  // true when the board reads external power and charging from its own pins without the nRF52 power
  // manager, so the power stream reports them rather than null.
  virtual bool hasPowerDetect() const { return false; }
  // fills a GNSS receiver's state for the runtime stream; false on a board without one.
  virtual bool getGnssHealth(GnssHealth& out) { (void)out; return false; }

  // Optional, source-specific power detection. Boards that can distinguish a USB
  // supply from a solar charger override these; defaults keep every other board
  // unaffected (the generic CLI prints "n/a" when a capability is absent).
  virtual bool hasUsbPowerDetect() const { return false; }
  virtual bool isUsbPowered() { return false; }
  virtual bool hasSolarChargerDetect() const { return false; }
  virtual bool isSolarChargerActive() { return false; }
  virtual uint16_t getBootVoltage() { return 0; }
  virtual bool getWakeLpcompSupported() const { return false; }
  virtual uint32_t getResetReason() const { return 0; }
  virtual const char* getResetReasonString(uint32_t reason) { return "Not available"; }
  virtual uint8_t getShutdownReason() const { return 0; }
  virtual const char* getShutdownReasonString(uint8_t reason) { return "Not available"; }

  virtual bool handleCommand(const char* command, uint32_t sender_timestamp, char* reply) { return false; }

  // Called from the example main loops. Lets a board feed its watchdog and
  // run periodic housekeeping. Default no-op.
  virtual void loop() { /* no op */ }
};

/**
 * An abstraction of the device's Realtime Clock.
*/
class RTCClock {
  uint32_t last_unique;
protected:
  RTCClock() { last_unique = 0; }

public:
  /**
   * \returns  the current time. in UNIX epoch seconds.
  */
  virtual uint32_t getCurrentTime() = 0;

  /**
   * \param time  current time in UNIX epoch seconds.
  */
  virtual void setCurrentTime(uint32_t time) = 0;

  /**
   * \returns  true when a real source (an app, a manager, GPS) has set the time. A clock that only runs on from a seed or
   *           a guess reads as a plausible date, so the value cannot tell. Kept across a soft reset where the time is.
  */
  virtual bool isSet() { return false; }

  /**
   * \param time  a time to run on from that no real source gave (the newest contact's, a reset): isSet() stays false.
  */
  virtual void setGuess(uint32_t time) { setCurrentTime(time); }

  /**
   * \returns  the current time, or 0 while it is not set: what a report may state as the time.
  */
  uint32_t knownTime() { return isSet() ? getCurrentTime() : 0; }

  /**
   * override in classes that need to periodically update internal state
   */
  virtual void tick() { /* no op */}

  // After a set-back: the next unique time follows the clock again, not the highest ever handed out.
  void restartUnique() { last_unique = 0; }

  uint32_t getCurrentTimeUnique() {
    uint32_t t = getCurrentTime();
    if (t <= last_unique) {
      return ++last_unique;
    }
    return last_unique = t;
  }
};

}
