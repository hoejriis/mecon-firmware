#pragma once

#include <MeshCore.h>
#include <Identity.h>
#include <Packet.h>
#include <helpers/iface/Observe.h>
#include <Utils.h>
#include <string.h>
#include <helpers/DutyWindow.h>

namespace mesh {


/**
 * \brief  Abstraction of local/volatile clock with Millisecond granularity.
*/
class MillisecondClock {
public:
  virtual unsigned long getMillis() = 0;
};

/**
 * \brief  Abstraction of this device's packet radio.
*/
class Radio {
public:
  virtual void begin() { }

  /**
   * \brief  polls for incoming raw packet.
   * \param  bytes  destination to store incoming raw packet.
   * \param  sz   maximum packet size allowed.
   * \returns 0 if no incoming data, otherwise length of complete packet received.
  */
  virtual int recvRaw(uint8_t* bytes, int sz) = 0;

  /**
   * \returns  estimated transmit air-time needed for packet of 'len_bytes', in milliseconds.
  */
  virtual uint32_t getEstAirtimeFor(int len_bytes) = 0;

  virtual float packetScore(float snr, int packet_len) = 0;

  /**
   * \brief  starts the raw packet send. (no wait)
   * \param  bytes   the raw packet data
   * \param  len  the length in bytes
   * \returns true if successfully started
  */
  virtual bool startSendRaw(const uint8_t* bytes, int len) = 0;

  /**
   * \returns true if the previous 'startSendRaw()' completed successfully.
  */
  virtual bool isSendComplete() = 0;

  /**
   * \brief  a hook for doing any necessary clean up after transmit.
  */
  virtual void onSendFinished() = 0;

  /**
   * \brief  do any processing needed on each loop cycle
   */
  virtual void loop() { }

  virtual int getNoiseFloor() const { return 0; }

  virtual void triggerNoiseFloorCalibrate(int threshold) { }

  virtual void setCADEnabled(bool enable) { }

  virtual void resetAGC() { }

  virtual bool isInRecvMode() const = 0;

  /**
   * \returns  true if the radio is currently mid-receive of a packet.
  */
  virtual bool isReceiving() { return false; }

  virtual float getLastRSSI() const { return 0; }
  virtual float getLastSNR() const { return 0; }
};

/**
 * \brief  An abstraction for managing instances of Packets (eg. in a static pool),
 *        and for managing the outbound packet queue.
*/
class PacketManager {
public:
  virtual Packet* allocNew() = 0;
  virtual void free(Packet* packet) = 0;

  virtual void queueOutbound(Packet* packet, uint8_t priority, uint32_t scheduled_for) = 0;
  virtual Packet* getNextOutbound(uint32_t now) = 0;    // by priority
  virtual int getOutboundCount(uint32_t now) const = 0;
  virtual int getOutboundTotal() const = 0;
  virtual int getFreeCount() const = 0;
  virtual Packet* getOutboundByIdx(int i) = 0;
  virtual Packet* removeOutboundByIdx(int i) = 0;
  virtual void queueInbound(Packet* packet, uint32_t scheduled_for) = 0;
  virtual Packet* getNextInbound(uint32_t now) = 0;
};

typedef uint32_t  DispatcherAction;

#define ACTION_RELEASE           (0)
#define ACTION_MANUAL_HOLD       (1)
#define ACTION_RETRANSMIT(pri)   (((uint32_t)1 + (pri))<<24)
#define ACTION_RETRANSMIT_DELAYED(pri, _delay)  ((((uint32_t)1 + (pri))<<24) | (_delay))

#define ERR_EVENT_FULL              (1 << 0)
#define ERR_EVENT_CAD_TIMEOUT       (1 << 1)
#define ERR_EVENT_STARTRX_TIMEOUT   (1 << 2)
#define ERR_EVENT_WORKER            (1 << 3)   // nRF52: the receive worker could not be created; packets are handled on the loop task
#define ERR_EVENT_DIAG1             (1 << 8)    // role-specific error flag

/**
 * \brief  The low-level task that manages detecting incoming Packets, and the queueing
 *      and scheduling of outbound Packets.
*/
class Dispatcher {
  Packet* outbound;  // current outbound packet
  unsigned long outbound_expiry, outbound_start, total_air_time, rx_air_time;
  unsigned long next_tx_time;
  unsigned long cad_busy_start;
  unsigned long radio_nonrx_start;
  unsigned long next_floor_calib_time, next_agc_reset_time;
  bool  prev_isrecv_mode;
  uint32_t n_sent_flood, n_sent_direct;
  uint32_t n_recv_flood, n_recv_direct;
  // Always-on diagnostic counters (TELEMETRY.md `radio`): since boot or the last resetStats(), wrapping at 2^32.
#ifdef ENABLE_MECON_IFACE
  uint8_t rx_outcome = 0;              // what handling the packet in hand came to (Iface::Outcome), for the observations stream
#endif
  uint32_t n_rx_dup, n_rx_dropped, n_rx_unparsable, n_tx_fail, n_cad_retries, n_duty_holds, n_queue_full;
  DutyWindow duty;                     // airtime of the trailing hour (see helpers/DutyWindow.h)
  uint32_t outbound_est_ms;            // estimated airtime of the packet being transmitted

  void processRecvPacket(Packet* pkt, float rssi = 0);   // rssi: 0 for a packet that waited in the inbound queue
#if defined(NRF52_PLATFORM)
  DispatcherAction recvOnLoop(Packet* pkt);
#endif
public:
  DispatcherAction handleRecv(Packet* pkt) { return onRecvPacket(pkt); }   // for the nRF52 worker job (#162)
private:
  void dutyAdvance(unsigned long now);
  void dutyRecord(unsigned long now, uint32_t air_ms);

protected:
  // Handles one packet as received (onRecvPacket): on nRF52 on the worker (#162). Every caller that feeds a packet in
  // as if received goes through here, not onRecvPacket directly.
  DispatcherAction recvOnWorker(Packet* pkt);

  PacketManager* _mgr;
  Radio* _radio;
  MillisecondClock* _ms;
  uint16_t _err_flags;

  Dispatcher(Radio& radio, MillisecondClock& ms, PacketManager& mgr)
    : _radio(&radio), _ms(&ms), _mgr(&mgr)
  {
    outbound = NULL;
    total_air_time = rx_air_time = 0;
    next_tx_time = ms.getMillis();
    cad_busy_start = 0;
    next_floor_calib_time = next_agc_reset_time = 0;
    _err_flags = 0;
    radio_nonrx_start = 0;
    prev_isrecv_mode = true;
    duty.reset(ms.getMillis());
    outbound_est_ms = 0;
  }

  virtual DispatcherAction onRecvPacket(Packet* pkt) = 0;

  // For the layer above, which alone knows why it ignores a parsed packet.
  void countRxDup() { n_rx_dup++; noteRxOutcome(Iface::OUTCOME_DUPLICATE); }          // a packet whose hash was already seen
  void countRxDropped() { n_rx_dropped++; noteRxOutcome(Iface::OUTCOME_NOT_NEXT_HOP); }  // a direct packet that is not for this node's hop
#ifdef ENABLE_MECON_IFACE
  void noteRxOutcome(uint8_t o) { if (!rx_outcome) rx_outcome = o; }   // the first reason a packet is given is the one kept
#else
  void noteRxOutcome(uint8_t) {}                                       // no device interface: nothing reads it
#endif

  virtual void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) { }   // custom hook

  virtual void logRx(Packet* packet, int len, float score) { }   // hooks for custom logging
  virtual void logTx(Packet* packet, int len) { }
  virtual void logTxFail(Packet* packet, int len) { }
  virtual void onDutyHold(Packet* packet, uint32_t wait_ms) { }   // back in the queue, waiting for airtime
  virtual const char* getLogDateTime() { return ""; }

  virtual float getAirtimeBudgetFactor() const;
  /**
   * \brief  The channel the radio is actually tuned to, so the regulatory duty-cycle floor can be derived from it.
   * \returns false if unknown (then only the user's airtime factor limits transmission).
   * Roles override this and report the parameters last applied to the radio, not merely stored in prefs.
  */
  virtual bool getRadioChannel(float& freq_mhz, float& bw_khz) const { return false; }
  // The spreading factor and coding rate (5..8) last applied to the radio, for the observations stream; false if unknown.
  virtual bool getRadioModulation(uint8_t& sf, uint8_t& cr) const { return false; }
  /**
   * \brief  Where this node's duty-window bins start, as an offset in ms into the first 30 s bin. A packet held for
   *          duty is released when a bin ages out, so nodes that boot together (a power restore) would otherwise all
   *          release on the same bin edges and collide. Mesh draws a random phase; 0 keeps the grid at boot.
  */
  virtual uint32_t getDutyPhaseMs() { return 0; }
  virtual int calcRxDelay(float score, uint32_t air_time) const;
  virtual uint32_t getCADFailRetryDelay() const;
  virtual uint32_t getCADFailMaxDuration() const;
  virtual int getInterferenceThreshold() const { return 0; }    // disabled by default
  virtual bool getCADEnabled() const { return false; }    // hardware CAD disabled by default
  virtual int getAGCResetInterval() const { return 0; }    // disabled by default

public:
  void begin();
  void loop();

  Packet* obtainNewPacket();
  void releasePacket(Packet* packet);
  void sendPacket(Packet* packet, uint8_t priority, uint32_t delay_millis=0);

  unsigned long getTotalAirTime() const { return total_air_time; }
  unsigned long getReceiveAirTime() const {return rx_air_time; }
  /** Allowed share of any hour on the air, in 0.01 %: the stricter of the user's airtime factor and the regulatory floor. */
  uint32_t getDutyLimitBp() const;
  uint32_t getDutyLimitMs() const;          // the same, as airtime per hour
  uint32_t getTrailingAirtimeMs();          // airtime used in the trailing hour
  unsigned long getRemainingTxBudget();     // limit minus trailing airtime, ms
  uint32_t getDutyWaitMs(uint32_t need_ms);   // until need_ms fits the window if nothing else is sent; 0: now
  /** Writes the `get dutycycle` reply (band, limit, floor, user setting, trailing airtime). */
  void formatDutyCycleReply(char* reply);
  uint16_t getErrFlags() const { return _err_flags; }   // ERR_EVENT_* set since the last resetStats()
  uint32_t getNumSentFlood() const { return n_sent_flood; }
  uint32_t getNumSentDirect() const { return n_sent_direct; }
  uint32_t getNumRecvFlood() const { return n_recv_flood; }
  uint32_t getNumRecvDirect() const { return n_recv_direct; }
  uint32_t getNumRxDup() const { return n_rx_dup; }
  uint32_t getNumRxDropped() const { return n_rx_dropped; }
  uint32_t getNumRxUnparsable() const { return n_rx_unparsable; }   // received frames that were not a valid packet
  uint32_t getNumTxFail() const { return n_tx_fail; }               // packets dropped for a failed or timed-out send
  uint32_t getNumCadRetries() const { return n_cad_retries; }       // sends put off because the channel was busy
  uint32_t getNumDutyHolds() const { return n_duty_holds; }         // sends put back to wait for airtime
  uint32_t getNumQueueFull() const { return n_queue_full; }         // times no packet was free (the flag says only "ever")
  int getOutboundDepth() const { return _mgr->getOutboundTotal(); } // queued to send, including those waiting for their time
  int getPoolFree() const { return _mgr->getFreeCount(); }          // unused packets left in the pool
  void resetStats() {
    n_sent_flood = n_sent_direct = n_recv_flood = n_recv_direct = 0;
    n_rx_dup = n_rx_dropped = n_rx_unparsable = n_tx_fail = n_cad_retries = n_duty_holds = n_queue_full = 0;
    _err_flags = 0;
  }

  // helper methods
  bool millisHasNowPassed(unsigned long timestamp) const;
  unsigned long futureMillis(int millis_from_now) const;

  bool tryParsePacket(Packet* pkt, const uint8_t* raw, int len);

private:
  void checkRecv();
  void checkSend();
};

}
