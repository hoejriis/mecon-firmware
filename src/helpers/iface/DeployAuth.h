#pragma once
// The Deployment authority layer of the device interface (docs/contract/AUTHORITY.md), shared by the Companion
// (examples/companion_radio/MeconIface) and the Repeater and Room server console (ConsoleIface). It owns the loaded
// record and its sequence marks, checks and replay-protects signed requests before they run, issues the channel
// nonces, and implements deployment.get / provision / authority_update / reset and the unenrolment paths. It touches
// no file system itself (Dep::CopyStore), knows nothing about a transport, and never prints or returns a secret.
// Fail closed throughout: anything that cannot be decided is a refusal.
//
// The host calls setContext() with the caller of the request it is about to dispatch, asks preAuthorize() from its
// authorization callback, and routes a request that carries a `mecon_auth` wrapper through dispatchSigned(), which
// runs the inner request back through the host (RunFn) as the signed principal.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "IfaceCache.h"
#include "IfaceDispatch.h"
#include "IfaceJson.h"
#include "helpers/cli/CliPolicy.h"
#include "helpers/deployment/DepState.h"
#include "helpers/deployment/DepStore.h"
#include "helpers/deployment/DepWrapper.h"
#include "ConfigSnap.h"

namespace mesh { class LocalIdentity; }

namespace Iface {

// The local unlock state of one link (AUTHORITY.md section 10), kept by the host beside the link's channel nonce and
// cleared by it when the link drops. The challenge is not secret; the unlock is only ever honoured for the cable.
struct LinkUnlock {
  uint8_t challenge[32];
  bool have_challenge;
  uint32_t challenge_ms;
  uint32_t challenge_epoch;   // the secret it was issued against (DeployAuth::_secret_epoch)
  bool unlocked;
  uint32_t unlocked_ms;
  uint32_t unlocked_epoch;
  LinkUnlock() { clear(); }
  void clear() { memset(this, 0, sizeof(*this)); }
};

class DeployAuth {
public:
  // The challenge lives 60 s; an unlock 5 minutes; five wrong answers lock the handshake for 60 s.
  static const uint32_t CHALLENGE_MS = 60000;
  static const uint32_t UNLOCK_MS = 5 * 60 * 1000;
  static const uint32_t LOCKOUT_MS = 60000;
  static const uint8_t MAX_FAILURES = 5;

  struct Env {
    Dep::CopyStore* store = nullptr;
    const uint8_t* node_key = nullptr;   // this device's node public key, 32 bytes (the device binding of a request)
    bool (*profile_exists)(void* user, uint8_t index) = nullptr;   // an MQTT profile index exists; null: none do
    void* user = nullptr;
    // Wall-clock seconds for the audit entries of the unlock handshake; null: seconds since boot.
    uint32_t (*now_s)(void* user) = nullptr;
    // The Repeater and Room server's command handlers learn from Cli::serverCaller() whether the device is enrolled and
    // whether the console line they run is a verified signed request; the Companion has its own path for both.
    bool publish_caller = false;
    // The continuity package and its wrapping key, two files kept apart from the record (#118); null: the role holds
    // none, and the continuity operations answer not-on-this-device.
    SnapStore* cont_blob = nullptr;
    SnapStore* cont_key = nullptr;
    // The delegated receive identities (AUTHORITY section 10b; Issue #552) and their wrapping key, two files kept apart from
    // the record and from the continuity package; node_id is the node key that opens a sealed delegated key. Null: the
    // role holds none, and the identity.delegate operations answer not-on-this-device.
    SnapStore* dlg_blob = nullptr;
    SnapStore* dlg_key = nullptr;
    const mesh::LocalIdentity* node_id = nullptr;
  };

  // Loads the record and its marks from the store; called once at boot. With no record a standalone device holds no
  // DepState at all.
  void begin(const Env& env);

  // Whether the device holds a Deployment record, healthy or corrupt: an unsigned caller then changes nothing.
  bool enrolled() const { return _dep_ls != Dep::LS_ABSENT; }
  // Whether the record holds a local unlock secret (section 10): required before the device enters Hardened while enrolled.
  bool hasUnlockSecret() const { return unlockSecret() != nullptr; }
  Dep::LoadState state() const { return _dep_ls; }
  bool isSigned() const { return _signed; }
  // The caller of the request about to be dispatched (a transport, or the broker).
  void setContext(const Cli::Context& c) { _ctx = c; }
  // The unlock state of the link the request arrived on; null for a transport that has no cable link (the broker).
  void setLink(LinkUnlock* l) { _link = l; }
  // Whether the last signed request got past its signature and target checks (AUTHORITY.md section 7, check 3).
  bool lastVerified() const { return _verified; }
  // The member signing the request in hand, as 16 hex digits of its id, "" for an unsigned one; and whether an id so named is
  // still a member. A standing instruction lasts only as long as the member who set it.
  const char* signingIssuer() const { return _signing_issuer; }
  // During a signed request: the member who signed it (from the stored set) and its job id; null outside one.
  const Dep::Member* signingMember() const { return _signed && _dep && _signing_member >= 0 ? &_dep->set.members[_signing_member] : nullptr; }
  uint32_t signingJob() const { return _answering.job; }
  bool issuerValid(const char* hex) const;
  // Whether that link holds a valid local unlock now: unexpired, and issued against the secret the record holds today.
  bool unlocked(const LinkUnlock* l) const;
  // Sets c.unlocked for a request from the cable on link l; false for every other caller (CliPolicy unlockManagement).
  void stampContext(Cli::Context& c, const LinkUnlock* l) const;

  // The channel nonce hello reports on a link: empty (nullptr) when the device holds no record.
  const char* helloNonce(const char* link_nonce) const;
  static void issueNonce(char slot[33]);
  // status.deployment: nothing for a device with no record.
  void writeStatus(JsonWriter& w, bool hardened);

  // Decided before the privilege table: the open operations are allowed, an unsigned state change on an enrolled device
  // is refused with a contract code in *deny, and everything else is the table's.
  enum Pre { PRE_ALLOW, PRE_DENY, PRE_TABLE };
  Pre preAuthorize(const OpEntry& op, const char** deny);

  // ---- signed requests
  static bool isWrapper(const char* msg, size_t len);
  // Runs the inner request (body, body_len) as the signed principal ctx and writes its result envelope to out.
  typedef int (*RunFn)(void* user, const Cli::Context& ctx, const char* body, size_t body_len, char* out, size_t cap);
  // uctx: the transport's caller. nonce_slot: this link's channel nonce (replaced after a sensitive operation). cache:
  // the device's result cache, for the stored result of a duplicate (may be null).
  int dispatchSigned(const Cli::Context& uctx, char nonce_slot[33], const char* msg, size_t len, ResultCache* cache,
                     RunFn run, void* run_user, char* out, size_t cap);

  // ---- the operations (OpContext.user is the host; the host forwards to these)
  // reserve: what the caller adds to the result after this. ROTATION_MEMBER is the rotation statement with its key.
  static const size_t ROTATION_MEMBER = 330;
  // LORA_RESERVE: added over LoRa, so the answer fits a LoRa reply (1,024 bytes) with room for the manager's escaped copy
  // in its rf event; a set that would not fit then reports its length, as a long one does elsewhere.
  static const size_t LORA_RESERVE = 726;
  Status opGet(OpContext& c, size_t reserve = 0);
  Status opProvision(OpContext& c);
  Status provision(OpContext& c, bool* duplicate);   // opProvision less its debug entries
  Status opUpdate(OpContext& c);
  Status opReset(OpContext& c);
  // The local unlock (AUTHORITY.md section 10): a signed request sets or replaces the secret; the cable answers an HMAC
  // challenge to unlock its link.
  Status opSetUnlock(OpContext& c);
  Status opUnlockChallenge(OpContext& c);
  Status opUnlock(OpContext& c);
  // The Deployment continuity package (SECURITY_AND_AUTHORITY, "Protected continuity material"; AUTHORITY section 10a):
  // stored by a member's signature in Normal, exported to the unsigned cable in Normal, destroyed by Hardened.
  Status opContinuityPut(OpContext& c);
  Status opContinuityExport(OpContext& c);
  // Called on every pass with the posture: in Hardened the wrapping key goes, so the package cannot be read again.
  void continuityReconcile(bool hardened);
  // The delegated receive identities (AUTHORITY section 10b): put and delete by a member's signature in Normal, list for any
  // reader; destroyed by Hardened, deployment.reset and a factory reset, kept by identity.rotate.
  static const int DELEGATES_MAX = 4;
  Status opDelegatePut(OpContext& c);
  Status opDelegateDelete(OpContext& c);
  Status opDelegateList(OpContext& c);
  void delegateReconcile(bool hardened);
  bool delegatesBuilt() const { return _env.dlg_blob && _env.dlg_key && _env.node_id; }
  // The n-th delegated identity (in slot order), null past the last: what the mesh tries a direct message against.
  const mesh::LocalIdentity* delegated(int n) const;
  // The local channel slot of the n-th delegated identity (as delegated() numbers them), or -1 for none: its messages are
  // shown on that slot, which is never transmitted (AUTHORITY section 10b). localChannel: whether any identity holds `slot`.
  int delegatedChannel(int n) const;
  bool localChannel(int slot) const;
  // The gate of identity.rotate (AUTHORITY.md section 11): ST_OK only for a verified signed request on a device whose record
  // reads back healthy. Anything else is a refusal with a contract code and nothing changes.
  Status rotateGate(OpContext& c);
  // What the result being produced answers (op, job id); the owner clears it before each request and signs with it after.
  Answering& answering() { return _answering; }

  // After the file system has been formatted (the factory reset): the provisioned marker goes with the record, and the
  // state in memory follows what is now stored.
  void onFactoryReset();
  bool continuityBuilt() const { return _env.cont_blob && _env.cont_key; }
  // The Companion's rescue console rebuild must not unenrol (sections 9, 11): the record's two copies, the marks' two
  // copies and the marker are read before it and written back after. A null snapshot means something exists that cannot
  // be read; the rebuild is then refused.
  struct RecordSnapshot;
  RecordSnapshot* snapshotRecord();
  // Only the marker, at once after a format that erased it (ESP32 erases NVS with the file system): a power cut before the
  // files are back then reads as corrupt, never as a device that was never provisioned.
  bool restoreMarker(const RecordSnapshot* s);
  bool restoreRecord(RecordSnapshot* s);
  static void freeSnapshot(RecordSnapshot* s);

  // Each MQTT profile's broker tier from the record's broker_roles (#218): 0 local, 1 primary, 2 secondary,
  // BROKER_TIER_NONE for a profile with no role, and for every profile while there is no healthy record. Called at once,
  // then whenever the record in memory changes (boot load, a committed record, unenrolment, a factory reset).
  static constexpr uint8_t BROKER_TIER_NONE = 3;
  static constexpr uint8_t BROKER_TIERS = 16;
  using RolesListener = void (*)(const uint8_t* tiers, uint8_t n, void* user);
  void setRolesListener(RolesListener f, void* user) { _roles_cb = f; _roles_user = user; notifyRoles(); }

private:
  char _signing_issuer[17] = {0};
  int _signing_member = -1;
  bool _verified = false;
  struct DepWork;
  void load();
  void loadInner();
  void syncCaller();
  void notifyRoles();
  bool viaCable() const;
  bool persistMarks();
  bool readCurrent(DepWork* w);
  enum class Commit : uint8_t { DONE, NOT_WRITTEN, UNREAD };
  Commit commit(DepWork* w);
  bool retryMarks();
  Status marksNotSaved(OpContext& c);
  Status recordNotSaved(OpContext& c, Commit cm);
  bool saveMarksFor(const Dep::AuthoritySet& set);
  const uint8_t* unlockSecret() const;
  const char* unlockGate();
  bool lockedOut();
  void auditUnlock(uint8_t event);

  Env _env;
  Cli::Context _ctx;                        // the caller of the request being handled
  Dep::DepState* _dep = nullptr;            // the loaded record; null with no record (a standalone device) or a corrupt one
  Dep::LoadState _dep_ls = Dep::LS_ABSENT;  // LS_ABSENT: no Deployment; LS_CORRUPT: something exists, nothing usable
  RolesListener _roles_cb = nullptr;
  void* _roles_user = nullptr;
  Answering _answering = {};
  bool _signed = false;                     // the request being dispatched passed AUTHORITY.md section 7
  uint32_t _last_update_ms = 0;             // rate limit of deployment.authority_update (flash wear)
  bool _have_update = false;
  LinkUnlock* _link = nullptr;              // the cable link of the request being handled (null: none)
  bool _cont_key_present = false;          // the wrapping key's file holds a key (read once at boot, then kept equal)
  void continuityDestroy();                 // the key first, then the package: the key alone already ends it
  bool continuityRead(uint8_t* pkg, size_t cap, size_t* n, uint32_t* gen);
  void writeContinuity(JsonWriter& w);
  mesh::LocalIdentity* _dlg[DELEGATES_MAX] = {};   // the live identities, by slot (null: empty)
  int8_t _dlg_ch[DELEGATES_MAX] = {-1, -1, -1, -1};   // the local channel slot of each, -1 for none; stored in the slot byte
  bool _dlg_key_present = false;
  void delegatesDestroy();                  // the key first, then the blob and the identities in memory
  void delegatesLoad();
  bool delegatesSave();                     // seals the table as it is in memory
  uint32_t _secret_epoch = 1;               // moves whenever the secret changes or goes; older challenges and unlocks die
  uint8_t _fails = 0;                       // wrong answers since the last success or lockout, for the whole device
  bool _locked = false;
  uint32_t _locked_ms = 0;
};

}  // namespace Iface
