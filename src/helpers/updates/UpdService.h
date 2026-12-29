#pragma once
// The update operations (docs/contract/UPDATES.md sections 5 to 8): update.manifest, update.status, update.offer and
// update.chunk, and the install they drive. One instance per device interface; the Companion and the Repeater and Room
// server console share the code.
//
// update.manifest keeps up to two manifests in RAM, keyed by their SHA-256, for an update.offer to name. A stage
// verifies the release signature and the target at once (preflight steps 5 to 7) and answers what the rest of
// preflight would say. The slots are heap, freed on eviction; a reboot empties them.
//
// update.offer runs preflight and opens the update job. This build delivers by push only (source {"push": true}): the
// offer's result carries the job's transfer token, and update.chunk writes the bytes, in order, into the inactive slot.
// source {"lora": {...}} is the same job over LoRa (docs/contract/LORA_UPDATES.md): the bytes arrive as bulk frames, which
// loraFrame() takes, and a transfer that pauses keeps its token and progress in the job.
// The last chunk starts the read-back: the slot's SHA-256, one piece per loop pass, against the manifest. A match
// activates the image (the job awaits confirmation across the reboot); the image that boots attests, and job.confirm or
// the deadline decides. The role passes the job service and its hooks (Host) and calls loop(), and its job hooks hand
// an update job to jobRevert() and jobConfirm().
#include <stddef.h>
#include <stdint.h>
#include "UpdFeatures.h"
#include "UpdFloor.h"
#include "UpdPreflight.h"
#ifdef UPD_LORA
#include "UpdLoraOffer.h"
#include "UpdManifestParts.h"
#endif
#include "UpdUrl.h"

// A download over IP (source.url) needs a network: the builds with the MQTT controller's, on ESP32 and the simulated board.
#if defined(ENABLE_MQTT) && (defined(ESP_PLATFORM) || defined(SIM_FREE_HEAP))
#define UPD_DOWNLOAD 1
#endif
#include "helpers/deployment/DepHmac.h"
#include "helpers/iface/IfaceDispatch.h"
#include "helpers/iface/JobService.h"
#ifdef UPD_LORA
#include "helpers/iface/LoraBulk.h"
#include "helpers/iface/LoraTransfer.h"
namespace Iface { struct JobLora; }
namespace Upd { class PieceInflater; }
#endif

#ifndef MECON_LAYOUT
#define MECON_LAYOUT 1           // the partition or flash-layout version this build is made for
#endif
#ifndef MECON_DATA_FORMAT
#define MECON_DATA_FORMAT 1      // the version of the on-flash data this build reads and writes (section 9)
#endif
#ifndef MECON_HARDWARE_REV
#define MECON_HARDWARE_REV "1"   // this board's revision, as a manifest's hardware_rev lists it
#endif

namespace Upd {

struct Record;

class UpdateService {
public:
  static const uint32_t STAGE_GAP_MS = 1000;              // at most one stage a second: each costs a signature check
  static const uint32_t OFFER_GAP_MS = 60 * 1000;         // an offer that would erase the slot again (preflight 2)
  static const uint32_t STALL_MS = 10 * 60 * 1000;        // no chunk for this long fails the job (section 6)
  static const uint32_t VALID_AFTER_MS = 20 * 1000;       // the start-up checks: the loop has run this long (stage 1)
  static const uint8_t MAX_SEND_BACK = 3;                   // boots that send an unconfirmed image back to the previous one
  static const uint32_t CONFIRM_MIN_S = 30, CONFIRM_MAX_S = 3600, CONFIRM_DEFAULT_S = 900;
  static const size_t CHUNK_MAX = 2304;                    // decoded bytes per update.chunk
  static const uint32_t DOWNLOAD_MS = 30 * 60 * 1000;      // a download not finished this long after accepted fails
  static const uint32_t HEAD_TIMEOUT_MS = 15 * 1000;       // the connect, and the response head
  static const uint32_t DOWNLOAD_PIECE = 4096;             // body bytes taken per loop pass
  // A download's own connection (UPDATES.md section 4, step 12), from readings on real boards. Beside a verified broker
  // session a Heltec V3 fell to 2 KB over plain HTTP, so HTTP asks for more than a V3 has with a session up, and a push is
  // its path there. A V4 (2026-11-05) cost 59 KB over HTTPS beside one and kept 40 KB, so its build asks for less.
  static const uint32_t HEAP_NEEDED_HTTP = 64 * 1024;
#ifndef UPD_HEAP_NEEDED_HTTPS
  #define UPD_HEAP_NEEDED_HTTPS (96 * 1024)
#endif
  static const uint32_t HEAP_NEEDED_HTTPS = UPD_HEAP_NEEDED_HTTPS;
  static const uint32_t READBACK_PIECE = 4096;             // bytes hashed per loop pass
  // A push, chunks over any link. Read inside the request, with its buffers taken: on an offer, 12 to 15 KB under what
  // `get mecon.mem` reads idle. A Heltec V3 beside a verified session reads 34 to 39 KB idle and ends at 11.7 to 15.6 KB
  // (2026-11-05). HEAP_FLOOR_BYTES is a warning about the largest block, already crossed there while idle.
  static const uint32_t HEAP_NEEDED = 20 * 1024;
  static constexpr const char* OP = "update.offer";

  struct Slot {
    char* text;            // the manifest's bytes, heap; nullptr when free
    uint16_t len;
    uint8_t sha256[32];
    uint8_t sig[SIG_LEN];
    uint32_t staged_ms;
  };

  // What the role lends the service: its job service, and how it names a request's job, records the caller, says
  // whether the request is Deployment-signed, and reboots (after the answer has gone out).
  struct Host {
    Iface::JobService* jobs;
    void* user;
    bool (*job_id)(void* user, const Iface::Request& req, char* out, size_t cap);
    void (*record_caller)(void* user, Iface::Job& j);
    bool (*signed_now)(void* user);
    void (*reboot)(void* user);
    // The device's wall clock in unix seconds, or false while it is not set. A LoRa offer's window is bounded by it.
    bool (*clock)(void* user, uint32_t* unix_s);
    // A LoRa transfer's block answer, to be sent at once to the peer its frames came from, through the duty window: 1 sent, 0 no
    // room now (the transfer asks again and pauses `duty` after 10 minutes), -1 no peer is known (the answer then waits for
    // loraAnswer(), as the simulator's test hook reads it). Null: always the latter.
    int (*lora_answer)(void* user, const uint8_t* answer, size_t n);
  };

  // hardware and role as hello reports them; both outlive the service. Runs the simulated bootloader's slot switch and
  // hashes the running image, so call it before the job table is loaded (its revert hook needs both).
  // `hardware_names`: every name the board can report, '|'-separated (MainBoard::getManufacturerNames), or null.
  void begin(const char* hardware, const char* role, const char* hardware_names = nullptr);
  void setHost(const Host& h) { _host = h; }

  // After the job table is loaded: an update job that activated learns whether its image runs (attestation) or the
  // bootloader rolled it back.
  void bootReconcile();

#ifdef MECON_BOOT_TRACE
  // Read-only, for the diagnostic trace (helpers/BootTrace.h): what bootReconcile did ("nothing", "attested",
  // "confirmed-by-record", "reverted", "revert-failed", "stranded"), and the open update job's id and state (false if none).
  const char* reconcileOutcome() const { return _recon; }
  bool traceOpenJob(char* id, size_t cap, uint8_t* state) const;
  const char* attestedJob() const { return _attested ? _attested_job : ""; }
#endif

  // { "manifest": "<text>", "manifest_sig": "<base64>" } -> { "sha256", "version", "preflight" }
  Iface::Status opManifest(Iface::OpContext& c, uint32_t now_ms);
  // { "job", "running": { "version", "sha256" }, "security_floor", "staged": [{ "sha256", "version" }] }
  Iface::Status opStatus(Iface::OpContext& c);
  // { "manifest_sha256", "source": {"push": true}, "confirm": {"within_s"} } -> { "job", "state", "transfer_token", "next" }
  Iface::Status opOffer(Iface::OpContext& c, uint32_t now_ms);
  // { "job", "token", "offset", "data" } -> { "next" }
  Iface::Status opChunk(Iface::OpContext& c, uint32_t now_ms);
#ifdef UPD_FLOOR_RECOVER
  // update.floor.recover {} -> { "floor", "source", "slot_max", "holds_dropped", "torn_slots" } (UPDATES.md section 4): a
  // floor store that cannot be read is rewritten to max(the compiled version, the highest floor slot that still verifies),
  // dropping any hold. Signed only; runs at once, no job. `audit_caller` is the caller's Posture::CALLER_*, for the ring.
  Iface::Status opFloorRecover(Iface::OpContext& c, uint8_t audit_caller);
#endif
#ifdef UPD_LORA
  // { "sha256", "part", "parts", "data" } -> { "sha256", "part", "parts", "held" } until the last part arrives, then what
  // update.manifest answers (LORA_UPDATES.md section 5)
  Iface::Status opManifestPart(Iface::OpContext& c, uint32_t now_ms);

  // The LoRa transfer's intake: one bulk frame as the target heard it (padding and all). True when it was a bulk frame of the
  // open transfer with a good tag, so its sender may be taken as the manager's address. A block's answer goes out through
  // Host::lora_answer; with no peer to send to it waits for loraAnswer(), and until it is taken no other can be queued.
  bool loraFrame(const uint8_t* frame, size_t n, uint32_t now_ms);
  bool loraAnswer(uint8_t out[Iface::ANSWER_LEN]);
#endif

  // One piece of work: the stall deadline, a piece of the read-back, a sector of erase, the end of the rollback window.
  void loop(uint32_t now_ms);
  // The interface calls this once a request's reply is written: an offered bootloader-dfu reset counts its delay from
  // here, so a slow job-table save inside the offer cannot spend it before the answer goes out.
  void replyWritten(uint32_t now_ms) { if (_dfu_pending) _dfu_at = now_ms + DFU_DELAY_MS; }

  // An image is being received, downloaded, verified or erased, or a reset into the bootloader is pending: the battery
  // guard does not sleep then (BusyGate.h).
  bool transferBusy() const { return _phase != IDLE || _erasing || _dfu_pending; }

  // The role's job hooks, for a job whose op is OP. revert: puts the previous image back (or abandons the transfer) and
  // sets the terminal state; confirm: only once the new image runs.
  static bool owns(const Iface::Job& j);
  bool jobRevert(Iface::Job& j);
  bool jobConfirm(Iface::Job& j);

  // "update": {"job", "version", "sha256"} while the image of an update job runs unconfirmed (attestation, section 7
  // step 3), into hello and the status snapshot, with "unconfirmed": true once its job is over without a confirmation
  // and the previous image kept failing its trial (step 6); nothing otherwise.
  void writeAttestation(Iface::JsonWriter& w) const;
  // hello's image_sha256: the application in flash, also where the attestation says null (UpdSlot.h, applicationHash()).
  void writeImageHash(Iface::JsonWriter& w) const;

  // The staged manifest with this hash, or nullptr (manifest-not-staged).
  const Slot* staged(const uint8_t sha256[32]) const;

  // The device's facts for preflight, read now (heap, slot, floor and running version included).
  Device device() const;

private:
  enum Phase : uint8_t { IDLE, RECEIVING, DOWNLOADING, VERIFYING
#ifdef UPD_LORA
    , LORA
#endif
  };
  // Putting the previous image back: it already runs (and the next boot runs it too), the next boot runs it, which slot
  // holds it cannot be told, or the slots could not be changed.
  enum Back : uint8_t { BACK_RUNS, BACK_REBOOT, BACK_UNKNOWN, BACK_FAILED };

  Slot _s[2] = {};
#ifdef UPD_LORA
  ManifestParts _mp;   // a manifest arriving in parts (update.manifest.part)
#endif
  uint32_t _last_stage_ms = 0;
  bool _staged_once = false;
  uint32_t _last_offer_ms = 0;
  bool _offered_once = false;
  const char* _hardware = "";
  const char* _hardware_names = nullptr;
  const char* _role = "";
  Host _host = {};

  // The running image, hashed at boot.
  uint8_t _running_sha[32] = {};
  bool _running_known = false;
  uint8_t _app_sha[32] = {};
  bool _app_known = false;
#ifdef MECON_BOOT_TRACE
  const char* _recon = "nothing";
#endif
  bool _attested = false;     // an update job's image runs and awaits confirmation
  bool _stranded = false;     // an image never confirmed runs, and the previous one kept failing its trial (section 7)
  char _stranded_job[33] = {};
  char _attested_job[33] = {};
  bool _valid_marked = false;

  // The transfer of the open update job (RAM: a reboot before activation reverts the job).
  Phase _phase = IDLE;
  char _job[33] = {};
  uint8_t _token[16] = {};
  uint8_t _image_sha[32] = {};
  char _version[25] = {};
  uint32_t _size = 0, _received = 0, _readback_at = 0, _last_chunk_ms = 0, _within_s = 0;
  Dep::Sha256Ctx* _readback = nullptr;
  bool _erasing = false;

#ifdef UPD_LORA
  // A LoRa transfer (phase LORA): its state machine, the keys its token gives, and the answer waiting to be taken. What
  // survives a reboot (token, manifest, next) is in the job (Iface::JobLora).
  Iface::LoraTransfer* _xfer = nullptr;
  Iface::BulkKeys _keys = {};
  uint8_t _ans[Iface::ANSWER_LEN] = {};
  bool _ans_ready = false;
  uint32_t _lora_no = 0;                 // the number bulk frames name the transfer by
  char _orphan[33] = {};                 // a paused LoRa job found at boot: its slot is erased if the job is cancelled
  // A deflate transfer (LORA_UPDATES.md section 6): the inflater the frames go through, heap, held while the transfer is
  // open and freed when it pauses; the bytes that travel; and whether a failed write was the stream's fault.
  PieceInflater* _inflate = nullptr;
  uint32_t _xsize = 0;
  bool _inflate_bad = false;
  static bool sinkWrite(void* ctx, uint32_t offset, const uint8_t* data, size_t len);
  static bool inflateWrite(void* ctx, uint32_t offset, const uint8_t* data, size_t len);
  static bool sinkAnswer(void* ctx, const uint8_t* bytes, size_t len);
  static void sinkSave(void* ctx, uint32_t next);
  static void sinkErase(void* ctx);
  static uint32_t loraNumber(const char* job_id);
  bool loraBegin(const char* job_id, const uint8_t token[16], unsigned block, uint32_t deadline_ms, uint32_t now_ms,
                 uint32_t next, PieceInflater* inflate);
  void loraKeep(Iface::JobLora& l) const;   // the `next` (and piece) a resume starts from, into the job's entry
  void loraDetach();
  Iface::Status loraResume(Iface::OpContext& c, Iface::Job& j, const LoraSource& ls, uint32_t within, const Manifest& m,
                           uint32_t now_ms);
  void loraAfter(uint32_t now_ms);
  void loraComplete(Iface::Job& j);
  uint32_t loraDeadline(const LoraSource& ls, uint32_t now_ms) const;
  bool deviceClock(uint32_t* unix_s) const { return _host.clock && _host.clock(_host.user, unix_s) && *unix_s; }
  bool stageRateLimited(uint32_t now_ms) const { return _staged_once && (uint32_t)(now_ms - _last_stage_ms) < STAGE_GAP_MS; }
#endif
  Iface::Status stage(Iface::OpContext& c, char* text, size_t len, const uint8_t sig[SIG_LEN], uint32_t now_ms);

#ifdef UPD_DOWNLOAD
  // The download (source.url). The connect and the response head run on the network's worker, which writes _dl_err
  // (nullptr: the body follows) and _dl_status; the main loop reads them once the worker is idle. Only in the builds
  // that can download: the URL alone is about 270 bytes of RAM the others would carry for nothing.
  Url _url = {};
  uint32_t _accepted_ms = 0;
  bool _dl_started = false, _dl_connected = false, _dl_close_pending = false;
  const char* _dl_err = nullptr;
  int _dl_status = 0;
  static void dlJob(void* self);
  const char* dlConnect();
  void downloadStep(uint32_t now_ms);
#endif

  // Every path but an offer works on a job that exists, or asks whether one does: the table is not allocated for that.
  Iface::JobTable* table() const { return _host.jobs ? _host.jobs->peek() : nullptr; }
  Iface::JobTable* tableForNewJob() const { return _host.jobs ? _host.jobs->table() : nullptr; }
  void persist() { if (_host.jobs) _host.jobs->persist(); }
  Iface::Job* openUpdateJob() const;
  void endTransfer(bool erase);
  void failJob(const char* error, const char* extra = nullptr);
  void activate();
  void stagedEnd();
  int writeRunning(char* out, size_t cap, bool previous, const char* prev_version, const uint8_t* prev_sha) const;
  size_t resultObject(char* out, size_t cap, const char* members, bool previous, const char* prev_version,
                      const uint8_t* prev_sha) const;
  void markProven();
  Back backToPrevious(const Record* r);
  bool revertJob(Iface::Job& j, const Record* r, const char* reason);
  void confirmFromRecord(Iface::Job& j);
  void settleRecord();
  void reconcile();
  void dfuReconcile();
  bool _dfu_pending = false;   // an offered bootloader-dfu image: reset into the bootloader at _dfu_at
  uint32_t _dfu_at = 0;
  char _dfu_job[33] = {};      // the job that offer opened: a job.cancel before the reset stops it
  static const uint32_t DFU_DELAY_MS = 1500;
  void finish(Iface::Job& j, uint8_t state, const char* members);
};

}  // namespace Upd
