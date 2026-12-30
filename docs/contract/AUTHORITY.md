# Management authority contract v1

Who may command a device, and how the device knows. This page is the public, generic contract: a device and any conforming manager can implement it from this page, the [device interface](DEVICE_INTERFACE.md), and the test vectors in this repository. It needs no particular Backend, broker, domain or product workflow. How a particular manager maps its own fleets, ownership and federation onto it is that manager's concern, not this page's.

> Version 1. The wire objects of this page are fixed: a change to one is a new version (a new domain string, or `mecon_auth` 2), never an edit of version 1. Public test vectors: `test/fixtures/deployment_authority_public_v1.json`.

## 1. Terms

- **Deployment**: one management domain. It is identified by a random 16-byte `deployment_id` and rooted in one Ed25519 key pair, the **Deployment authority key (DAK)**. Whoever holds the DAK's private key decides who the domain's managers are. A device belongs to at most one Deployment.
- **Manager**: a party that signs requests to devices, such as a Backend instance or a signing service. Each manager has a random 16-byte `instance_id` and its own Ed25519 key pair. A manager is a **member** of the Deployment while the current authority set lists it.
- **Authority set**: the DAK-signed list of current members and revoked managers. It has an `authority_epoch` (which DAK signed it) and an `authority_revision` that only increases.
- **Rotation statement**: the current DAK's signature on its successor.
- **Record**: what a device persists about its Deployment: the DAK, the current set, and per-member replay state (section 4).
- **Node key**: the device's native MeshCore Ed25519 identity. It proves who the device is. It never decides who may command the device.

A broker login, a TLS session, a paired BLE link, a USB cable, a LoRa route and knowing a channel key are **transports**. None of them is authority.

## 2. Encodings

- `deployment_id` and `instance_id`: 32 lowercase hex characters. Public keys: 64 hex characters (32 bytes). Signatures: standard base64 with padding, 88 characters (64 bytes). A device accepts hex in either case and nothing else; a wrong length is malformed.
- Every signature is Ed25519 over `DOMAIN || 0x00 || [SUFFIX || 0x00] || TEXT`. Nothing is canonicalised: the device verifies the bytes it has, then parses them, and a manager must send the same bytes it signed.
  - Where the signed text travels as a JSON string inside another object (an authority set, a request `body`), TEXT is that string's **decoded value**: its bytes after the enclosing JSON's escapes are undone. Any escaping that decodes to the same bytes verifies the same.

| Object | Domain | Suffix |
|---|---|---|
| authority set | `MECON-AUTHSET-v1` | none |
| rotation statement | `MECON-DAKROT-v1` | none |
| signed request | `MECON-DEVMSG-v1` | `iface` |
| signed event | `MECON-UPLINK-v1` | the stream name, e.g. `health` |
| signed result | `MECON-UPLINK-v1` | the literal `result` |
| node rotation statement | `MECON-NODEROT-v1` | none (section 11) |
| release manifest ([UPDATES](UPDATES.md)) | `MECON-RELEASE-v1` | none |
| device_id binding | `MECON-DEVID-v1` | none; raw bytes follow (section 3.5) |

- A key a device would trust is checked first: a member's key, a rotation's new DAK, and the DAK of a first provisioning. A key that is not a valid curve point, or whose point has small order, is refused (`bad_authority_set`, or `untrusted_authority_key` for a DAK). A signature against such a key proves nothing.

## 3. Objects

### 3.1 Authority set

```json
{"v":1,"deployment_id":"<id>","authority_epoch":1,"authority_revision":1,"issued_at":1790000000,
 "members":[{"instance_id":"<id>","public_key":"<hex>","admitted_revision":1}],
 "revoked":["<id>"]}
```

Carried as a string beside its signature (`authority_set`, `authority_set_sig`).

- **Members:** at most 8. No two members may share an `instance_id`, its first 6 bytes (a job's identity names its issuer by them, [OPERATIONS](OPERATIONS.md) section 3.1) or a public key.
- **`admitted_revision`:** the revision at which that member was (re)admitted. It is never greater than the set's `authority_revision`.
- **`revoked`:** at most 16 ids. A revoked id may not also be a member. Revoked ids that no longer matter (the manager can no longer be admitted under that id) may be dropped by a later revision.
- **`authority_epoch`:** 1 to 2³¹. A device refuses a larger epoch, which could never rotate.
- **Size:** a set text is at most 2,048 bytes. That is 8 members and 16 revoked ids with room to spare, and it keeps a provisioning inside the 4,096-byte message bound after escaping (section 6.1).

### 3.2 Rotation statement

```json
{"v":1,"deployment_id":"<id>","from_epoch":1,"to_epoch":2,"new_public_key":"<hex>","issued_at":1790001000}
```

Signed by the DAK of `from_epoch`, and `to_epoch` is `from_epoch + 1`. A device applies a chain of up to 8 in order, stopping at the first that fails (`untrusted_authority_key` for the whole message, or `wrong_deployment` when the rotation names another Deployment).

### 3.3 Signed request

A v1.0 device-interface request travels as the exact `body` string of a wrapper:

```json
{"mecon_auth":1,"issuer":"<instance_id>","sig":"<base64>","body":"<the request JSON text>"}
```

The body is the v1.0 request plus six bound fields:

| Field | Meaning |
|---|---|
| `issuer` | the same `instance_id` as the wrapper's `issuer`; a mismatch is `bad_signature` |
| `deployment_id` | the Deployment the request is for |
| `authority_revision` | the authority-set revision the manager signed under |
| `issued_at` | the manager's clock, informational |
| `target_public_key` | the device's node key; binds the request to one device |
| `job_id` | an unsigned 32-bit id, strictly increasing per manager (section 8). Required on every operation except the plain reads of section 7.1 |
| `channel_nonce` | required only on the sensitive operations of section 7.1: the nonce the device issued for the link the request arrives on |

One suffix (`iface`) for every operation, so the same signed bytes are valid over MQTT, USB, BLE and LoRa. The operation is inside the body, so a request for one operation can never be replayed as another. A wrapper is at most 4,096 bytes, the interface's message bound. A frame whose top-level object has `mecon_auth` is a wrapper. The v1.0 `auth` member stays reserved, and a request carrying it is still refused.

### 3.4 Signed events and results

While the device holds a record (healthy or corrupt), it signs every interface event and every result with its node key, so the origin survives a Reader bridge or a broker, which forward the bytes unchanged. A device with no record signs nothing. A result is signed when the device holds a record as the result is signed, or held one when its request began: the read-back of a first provisioning (section 6.1) is signed, since the record is committed before the answer is built, and so is the result of the `deployment.reset` that removes the record.

- The message is one JSON object. The device adds `"usig_boot": <epoch>, "usig_seq": <n>` as its last two members, then signs, then appends `"usig":"<base64>"` as the last member.
  - `usig_boot` is the boot epoch of the device interface (the `epoch` of `hello`).
  - `usig_seq` counts every signed message of one boot, across all streams and results, from 1. It is separate from each stream's `seq`. The pair `(usig_boot, usig_seq)` never repeats while the boot counter is intact.
- The signature is Ed25519 over `MECON-UPLINK-v1` 0x00 `<stream>` 0x00 `<text>`. `<stream>` is the event's stream name (`health`, `observations`, ...) or the literal `result`. `<text>` is the object **up to and including its closing brace, with `usig` not yet added**: that is, the bytes the manager has after removing the `,"usig":"..."` member textually. A manager strips exactly the trailing `,"usig":"<88 base64 characters>"}` (a fixed length, always last) and puts `}` back, then verifies against the node key it enrolled; it never searches for the first `"usig"`, which a nested member could imitate. `result` is reserved as a stream name. The stream is part of what is signed, so a result cannot pass as an event, nor an event of one stream as another's.
- A signed event is covered by the public vector `uplink_health` and a signed result by `uplink_result`.
- When the boot counter could not be saved at boot, `usig_boot` might repeat. The device then signs nothing and appends `"unsigned":"epoch_unsaved"` instead (and `"unsigned":"seq_exhausted"` in the 2³² messages after which `usig_seq` would wrap). A manager that requires signed messages drops those.
- A message too large to carry its signature is not sent as an event, and answered as a short signed `busy` (`too-large-to-sign`) for a result.
- The answer to `identity.rotate` (section 11) is signed with the key it retires, so that the manager that enrolled that key can verify it and learn the new one from inside it. Every later message is signed with the new key.
- **A result names what it answers.** Before signing, the device adds `"op":"<operation>"` and, for a signed request, `"job_id":<n>` ahead of the signature members. A bridge that withholds a signed request therefore cannot answer it with an earlier result of the same `id`: the manager checks `op` and `job_id` against what it sent, and a mismatch is not an answer. A result for a request that was not understood far enough to name an operation carries neither.
- **Freshness is the manager's rule.** Per node key, a manager rejects a message whose `usig_boot` is lower than any it has seen, and within one boot a `usig_seq` that is not higher than the highest seen. The device guarantees the counter; the manager enforces the order.
- **A session that cannot allocate says so unsigned.** A request over a broker that finds no memory to be read is answered `busy`, `no-memory`, with an empty `id` and `"unsigned":"no-memory"`. A manager treats it as "try again"; it says nothing about the request, and nothing ran.
- **Refusals are signed within a budget.** A device signs at most 8 refusals a second (a burst of 8), so unauthenticated input cannot keep the signer busy. A refusal beyond it goes out unsigned with `"unsigned":"rate"`, and a manager treats it as no information. Results that are not refusals, and events, are always signed.
- The native signing command of the Companion (`CMD_SIGN_*`) refuses data that starts with `MECON-`, so no native signature can be a protocol signature, enrolled or not.
- Signing cost: about 12 µs per signature of a 250-byte message on the simulated board's host (aarch64, gcc -O2, the firmware's own `lib/ed25519`, 20,000 signatures, measured 2026-10-28; see Review 3 in [AUTHORITY_REVIEW_2.md](AUTHORITY_REVIEW_2.md)). It has not been measured on a target MCU.

### 3.5 Signed device_id binding

A Backend records a device's `device_id` from `hello` or from `get device.id`, and both are self-reported. So the device also sends the node key's signature binding the two:

- Ed25519 with the node key over `MECON-DEVID-v1` 0x00 `<device_id>` `<node_key>` `[<nonce>]`. Unlike the other objects, these are raw bytes, not text: `device_id` is its 16 bytes and `node_key` its 32, with no separator between them or before the nonce.
- **Where it is sent.** Always, enrolled or not:
  - `get device.id` answers `> <device_id> <sig>` on every CLI path. For `get device.id <nonce>` it answers `> <device_id> <sig> <nonce>`, signed over the nonce form.
  - `hello` carries `device_id_sig`. With `args.nonce`, it also carries `nonce` (echoed) and `device_id_sig_nonce`.
  - A nonce is 1 to 32 characters of `[0-9A-Za-z._-]`. Anything else is refused, including a space with no nonce after it: `Error: bad nonce` on the CLI, `invalid` from `hello`.
- **What it proves.** Only that the holder of that node key asserts this `device_id`. It binds the key, so a signature replayed under another login fails against that login's key. The fixed form can be replayed for the same key, which is harmless, because `device_id` changes only with the key, at a factory reset. A Backend that wants proof that the key is held now sends a nonce. The nonce proves that the key is held, not who asked for it: a caller with read access can obtain a signature over any nonce, so a relay with such access can answer another Backend's challenge. It can only ever certify the device's true pair. The native signing command of the MECON roles refuses data that starts with `MECON-` (section 3.4), so a host cannot have a device sign one. That holds for this firmware only: the KISS modem firmware signs whatever its host sends, so a board reflashed with it, which needs physical access, signs any MECON object.
- **What it does not prove.** A device could sign another device's `device_id` with its own key. So the signature is necessary but not sufficient, and three rules complete it:
  1. **The Backend binds one `device_id` to one enrolled key and refuses a re-bind.** It never resolves a conflict first-come: two verified claims for one `device_id` are both refused and alerted. That includes a device already enrolled under the id: a verified claim under another key is refused, and the enrolled binding becomes contested until an admin resolves it, because the first holder may itself be the one that claimed a foreign id. Pre-emption then gives at most a visible denial of service, never a takeover.
  2. **The firmware discloses `device_id` to no caller it has not authenticated.** It goes only to:
     - callers the privilege table lets read: the cable, BLE paired with the device's own PIN, an MQTT session to a TLS-verified broker, a signed request, a logged-in remote admin, a contact granted remote CLI, and the logged-in Ethernet console. They get it in `hello`, status, results and `get device.id`, including the legacy MQTT CLI topic;
     - the same callers in the rotation statement (section 11). `identity.rotation` is table-gated, and `deployment.get`, which stays open, includes the statement only for them;
     - the provisioning read-back (section 6.1);
     - the broker, as part of the device's topic names (`mecon/<device_id>/...`). With a verified TLS profile only the broker sees them. On a plain-TCP profile anyone on the network path does too. Plain profiles exist only in Normal posture, and Hardened refuses them (MQTT.md).

     Untrusted callers are refused `hello`, `get device.id` and `identity.rotation`, and get no rotation statement in `deployment.get`. Those are the open TCP port, BLE on a default PIN, an MQTT session whose broker is not TLS-verified, the Ethernet console before a login, and guest logins. `device_id` is not in adverts, on the display or in logs. A topic name on a plain profile is the one path an unauthenticated observer can see, and rule 1 bounds what it gives: a visible denial of service, never a takeover.
  3. **Enrolment binds at the trusted moment.** The read-back of `deployment.provision` (section 6.1) carries `device_id` and `node_key`, and the Backend records them together.
- Public vectors: `device_id_binding` and `device_id_binding_nonce` (nonce `r-7.nonce_A`), and `device_id_binding_foreign`: a valid signature by another key over the same `device_id`, which a Backend that bound the id to the device's key must refuse.

## 4. The record on the device

- **Two copies.** The device keeps two copies, A and B. Each is framed as `"MDR1" | u32 generation | u16 length | payload | u32 CRC-32`.
- **Writes.** A write goes to the copy that does not hold the newest record, with generation + 1, so a power cut leaves the previous record intact.
- **Load.** On load, the intact copy with the highest generation wins. A copy whose stored set no longer verifies against its stored DAK counts as damaged.
- **Corrupt is never absent.** If something exists and nothing is intact, the record is **corrupt**. A corrupt record is never treated as absent, because absent means "no Deployment" and would reopen an unsigned first provisioning. Failing to allocate memory while loading is corrupt too.
- **Provisioned marker.** A one-byte marker is written at the first provisioning. If both copies are missing but the marker is present, the record is corrupt, not absent; without the marker, losing both files would reopen first use.
  - The marker lives **outside the file system that holds the record**, because a file system that fails to mount may be formatted by the platform: in NVS on ESP32, and in a reserved flash page on nRF52.
  - **nRF52:** one 4 KB page, 0xEC000, named per build. It lies in the 40 KB the bootloader preserves across a DFU (0xEA000-0xF4000) and in no file system of that build. Those builds are the Wio Tracker L1 Repeater, Room server and Companion, whose ExtraFS is on its QSPI chip. Their linker scripts end the image below the security floor's page (0xEB000), so a build that would reach either page fails to link. The T1000-E Companion keeps ExtraFS over that page, so on the T1000-E the marker is at 0xD3000 in every role, just below ExtraFS and above the end of the image, and a change of role keeps the marker and the security floor. That page is outside the 40 KB, and a serial DFU leaves it alone because the bootloader erases only the new image's length; the linker script keeps the image below it. An nRF52 build with no marker page refuses every first provisioning.
    - The page is a log of 16-byte slots, `{magic, state, ~state, CRC-32}`, read fail-closed. An erased page is absent. Valid slots followed only by erased ones give the last slot's state. Anything else is present: a torn write, or another firmware's data written over the page after a downgrade.
    - A write appends a slot. A full or unclean page is erased first, so there is one erase per 256 changes. Every write is read back. The slot's words are programmed one by one into erased flash (through the NVMC with the SoftDevice disabled, through its flash calls while BLE runs, under one lock with the file systems' own flash writes), never by erasing the page and programming it again, so a power cut in an append leaves a torn slot, which reads present, never an erased page, which would read absent. *(From the first release after this change; before it, every write went through the core's flash cache, which erases and reprograms the whole page.)*
    - A build whose image has grown into the page has no marker store at all.
  - Only two operations clear it: `deployment.reset` and the factory reset (section 11). Nothing else, a file system format included, clears it. A first provisioning that fails to commit takes back the marker it had just set.
- **Contents.** The payload holds:
  - the contract version, `deployment_id` and a 1 to 64 byte display name;
  - the DAK, `authority_epoch` and `authority_revision`, and the set text with its signature;
  - `provision_revision`;
  - the local unlock secret, if set (section 10);
  - optional broker-profile roles (transport metadata, never authority).
- **Replay marks are kept apart.** Each member's sequence mark (section 8) lives in a small separate record. It has two copies framed the same way, so a power cut leaves the previous marks. A signed request then rewrites tens of bytes, not the whole record with its set text. That matters on nRF52, where the file system is 28 KB and flash wears out.
- **A write that fails is a refusal.** When the device cannot persist a mark or a record, it answers `busy` and runs nothing.
- **After the record is written there is no `busy`.** A provisioning, an authority update or a new unlock secret can fail once its record has been written. It then answers `failed`, and never a status that guarantees nothing ran. *(Before this rule, it answered `busy`.)*
  - `marks` (not for an unlock secret, which changes no mark): the new record is in force, and stays so after a reboot, but its marks could not be saved. The device tries again before it accepts the next signed request, which is answered `busy` until the save works. Sending the same `deployment.provision` again also tries, and so does the same set without rotations in `deployment.authority_update`: `ok` with `duplicate: true` says the marks are saved. A reboot before that keeps the marks saved for the set before. After a first provisioning there are none, so every member is blocked until re-admitted (section 8).
  - `storage`: the record was written, but could not be read back. The device goes on with the record it had, and may load the new one at its next boot. Send the change again. `deployment.get` shows which record is in force.
- **Fallback flag.** When the device falls back to the older copy of the record because the newer one is damaged, it says so in `status.deployment` (`fallback: true`). When the marks are lost or the marks copy is damaged, `status.deployment` reports `marks_fallback: true` and `blocked_members`: every member's mark is then set to the highest value, so every request of that member is refused `replay` until the member is re-admitted at a higher `admitted_revision` (section 8); raising the sequence does not help.

## 5. Accepting an authority set

In this order, stopping at the first failure; nothing changes on a failure:

1. The signature verifies with the DAK of the set's `authority_epoch`, after any rotation delivered with it → else `bad_authority_signature`.
2. The text parses, and every field is in range (section 3.1) → else `bad_authority_set`.
3. `deployment_id` is the stored one → else `wrong_deployment`.
4. `authority_epoch` is the device's epoch after the rotations → else `untrusted_authority_key`. Steps 3 and 4 use these codes, not `bad_authority_set`.
5. `authority_revision` against the stored revision:
   - lower → `stale_revision`;
   - equal → `duplicate`: acknowledged, nothing written. The text must be byte-identical to the stored set, or it is `bad_authority_set`.
6. Membership against the stored record:
   - a member the device does not hold must have `admitted_revision` greater than the stored revision;
   - a member it holds may not have its `admitted_revision` lowered.

   Either breach → `bad_authority_set`. A removed and re-added manager therefore always carries the revision of its re-admission.
7. Commit (section 4). A member still present at the same `admitted_revision` keeps its mark. A re-admitted member's mark is reset to 0, so its sequence restarts while check 6 refuses everything it signed before. A removed member's mark is dropped, and a new member starts at 0.

Section 5 applies to every delivery of a set: `deployment.provision` and `deployment.authority_update` alike, the byte-identical rule for an equal revision included. A set at the device's revision whose bytes differ is evidence that the DAK signed two different sets for one revision. It is refused and counted in `auth_rejections`, never acknowledged.

A device that has not received a rotation still trusts the previous DAK. A DAK that is compromised is therefore recovered by rotating it on every device; a device the rotation cannot reach needs physical re-provisioning.

## 6. Provisioning and updates

### 6.1 `deployment.provision`

Arguments, as one `deployment` object:
- `contract_version` (1), `deployment_id`, `deployment_name`;
- `node_public_key` (must be this device's: else `wrong_device`);
- `provision_revision`;
- `dak` and `authority_epoch`;
- `authority_set` and `authority_set_sig`;
- `unlock_secret` (optional; section 10);
- `broker_roles` (optional: `[{"profile":n,"role":"primary"|"secondary"|"local"}]`, each naming an existing MQTT profile, else `bad_broker_roles`). The record keeps them, and the read-back and `deployment.get` report them as stored. **They order broker selection:** the device tries a `local` profile first, then `primary`, then `secondary`, then any profile with no role, and the profiles' own priorities decide only within one of those groups ([MQTT](../MQTT.md)). A role is signed with the provisioning, so no priority edit on the device lifts a profile above it, in any posture. A new record takes effect for the next connection choice; a running session moves to a better-placed broker by the usual return rule.

Product profiles (section 14) may add fields; a device ignores fields it does not know.

A provisioning carries no rotations. A device whose DAK has rotated gets `deployment.authority_update` first, so a provisioning always fits the 4,096-byte message with its set text escaped, even inside a signed wrapper.

- **First provisioning** (no record, no marker) is trust on first use: it pins the DAK. It is accepted unsigned from the USB cable only. Never over BLE (a device cannot tell its own random PIN from one a user or a build chose), the TCP port, a broker of any kind (a broker would gain first-use trust over every reset or unenrolled device it can reach) or LoRa. *(Narrowed 2026-10-28 by the second security review; this section earlier also allowed BLE with the device's own random PIN.)*
- A platform with no store for the provisioned marker (section 4) refuses every first provisioning, unsigned with `unsupported`. A signed one cannot exist without a record: with no authority set, it is `unauthenticated`.
- **A device that holds a record** accepts `deployment.provision` only when signed by a current member. An unsigned re-send of a byte-identical `deployment` object returns the stored read-back; anything else unsigned is `unauthenticated`.
- **Order and commit.** Checks run in the order above, then section 5 on the set. One commit, and the answer is read back from storage. That read-back, and the one an unsigned duplicate gets, carries `device_id` and `node_key` (section 3.5). An equal `provision_revision` with identical content is `duplicate`; a lower one is `stale_revision`.

### 6.2 `deployment.authority_update`

A newer authority set, with any rotations before it, for a device that holds a record. It is DAK-signed itself, so it needs no manager signature and no `job_id`, and any caller that can reach the interface may deliver it. The device rate-limits it to protect flash. Section 5 applies.

### 6.3 `deployment.get`

An open read: the stored set and its signature, `deployment_id`, the epoch and revisions, the fallback flag, each member's current sequence mark, and the `broker_roles` the provisioning set (an empty list when it set none). A manager that lost track of its sequence (a restore from backup) reads its mark and continues above it. It reveals nothing secret.

The members, their marks and any rotation statement always come. The set's text and signature come only if the whole result fits its limit. Otherwise `authority_set_len` gives the length of the text. A manager that needs the text and gets the length holds its own copy from when it issued the set.

## 7. Checking a signed request

In this order; a failure refuses the request (`status:"refused"`, `error` the code) and nothing runs:

| # | Check | Code on failure |
|---|---|---|
| 0 | the wrapper is at most 4,096 bytes | `payload_too_large` |
| 1 | a wrapper, `mecon_auth` = 1 | `unauthenticated` (not wrapped where a signature is required), `unsupported_auth_version` |
| 2 | `issuer` is a current member | `issuer_revoked` if revoked, else `unknown_issuer` |
| 3 | `sig` verifies over the body bytes with the member's key | `bad_signature` |
| 4 | `deployment_id` is the record's | `wrong_deployment` |
| 4b | `target_public_key` is this device's node key | `wrong_device` |
| 5 | `authority_revision` ≤ the device's stored revision | `authority_revision_ahead`: the manager knows a newer set than the device; it delivers it with `deployment.authority_update` |
| 6 | `authority_revision` ≥ the member's `admitted_revision` | `stale_authority`: signed before this member's (re)admission |
| 6b | `issuer` in the body equals the wrapper's | `bad_signature` |
| — | an operation that is not a plain read (7.1) carries `job_id` | `unauthenticated` |
| — | a sensitive operation (7.1) carries the `channel_nonce` of this link | `bad_channel_nonce` |
| 7 | the sequence (section 8) | `replay`; `duplicate` for the id at the mark |

- The body is parsed only after check 3, so nothing unsigned is ever parsed past the wrapper. When a transport fragments a message (LoRa), check 3 runs on the reassembled body. Reassembly is bounded per message id, and parts of different messages are never combined.
- A device whose record is corrupt answers every request except the recovery ones (section 11) with `deployment_record_corrupt`.
- A request refused before execution consumes no `job_id` and moves no watermark.
- Every refusal increments `auth_rejections` in `status.deployment`. A Reader's single unsigned readiness probe on attach is answered and is not counted.

### 7.1 Plain, state-changing and sensitive operations

- **Plain reads** are an allowlist: `hello`, `status.get`, `config.schema`, `config.get` of keys that are not secret, `deployment.get`, `identity.get`, `identity.rotation`, `clock.get`, `job.get`, `job.list`, `region.list`, and `sub.start`/`sub.stop` of the streams that are not private. A signed plain read carries no `job_id`. Replaying it elsewhere returns only what that operation returns to anyone allowed to read.
- **Every other operation**, including any the device does not recognise as a plain read, carries a `job_id` and is subject to section 8. A captured request can then run at most once.
- **Sensitive operations** are those whose reply is itself secret or private:
  - `identity.key.export`, `ble.pin.get`, `deployment.set_unlock`, `deployment.continuity.put`, `identity.rotate` and `identity.delegate.put`;
  - `debug.list` and `diag.wifi.scan` ([Debugging](DEBUG.md)): their replies are the debug ring's entries and the networks a device hears;
  - `sub.start` of a private stream: `screen`, `location`, `logs`, `inventory` (which carries the contact and channel entries on the Companion), `rf` (the managed devices' replies to the Companion's `rf.request`) and `debug` (the debug ring). It needs the nonce alone: no `job_id`; a `job_id` sent is ignored unless it is 0 or 4294967295, which is refused. The nonce already stops a replay before and after a reboot, so renewing a stream writes no mark to flash. `sub.stop` of a private stream carries a `job_id` and no nonce.

  On top of the `job_id` where one is required, each must carry the `channel_nonce` the device issued for the link it arrives on. A device issues a fresh nonce per link, readable with `hello` on that link and replaced when the link drops, and a nonce is used once. A request captured on one link and replayed over another link (the attacker's own USB, BLE or broker session) fails before the reply exists.

## 8. Replay

- **One strictly increasing sequence per member.** The device keeps one mark per member: the highest `job_id` it accepted. A request with a `job_id` above the mark runs. One equal to the mark is a duplicate: it never runs again, and it gets the stored result, or `duplicate` with no result when the result was not kept (status `failed`, error `duplicate`; a repeated provisioning or authority update answers `ok` with `duplicate: true`). One below the mark is refused as `replay`. Ids 0 and 4294967295 are never valid, and are refused as malformed (answered `unauthenticated`). Every operation that carries a `job_id` shares the one sequence, whatever it does.
- **Why strict, and not a window.** With a window, a request that an intermediary (a broker, a bridge) held back could still run after newer ones, out of order. A held `config.apply` released after its successor would put back an old setting, and a held reboot or reset could fire late. With one strict sequence, the moment a newer request runs, every older one the intermediary still holds is dead.
- **Retry with the same bytes.** A manager that gets no answer resends the **same signed request**, never the same work under a new id. The answer is the stored result, or `duplicate` (it ran, or a power cut lost it after the mark was saved) and the manager reads the state. Signing a new id is how a manager deliberately abandons the older request.
- **One request at a time per member.** A manager sends its next state-changing request when the previous one has an answer. Managers of one Deployment do not drive one device concurrently. Their sequences are independent, so the device cannot order one manager's held request against another's.
- **A request answered `busy` keeps its id unused.** `busy` ran nothing (for example `job-open:<job>` while another job awaits confirmation), so it neither raises the mark nor becomes the id's stored result: the same signed bytes run when sent again once the bound has cleared. *(Since v0.3.6. Before it, the id was used up and every resend read back the same `busy`; sign the work again under a new id.)* A reboot in between moves the mark to its reservation, above the id: the resend is then refused as `replay`, and the work is signed again under a new id.
- **A refusal as `replay` carries the mark** (`result.mark`, the same figure `deployment.get` shows), so a manager continues above it without another request. A new id refused as `replay` never ran: sign that work again under a new id. A retry of the same bytes refused as `replay` may have run earlier: read the state.
- **At most once.** A mark at or above the request's `job_id` is persisted **before** the request runs. The other order would let a redelivered request run twice after a power cut.
- **The mark on flash is reserved ahead.** Saving it costs about 5 flash erases on one page on an nRF52, so the device saves `job_id + 256` and runs the next ids up to that with no write. After a reboot the mark is that reserved value, so nothing already accepted can run again. A manager's next id is then usually refused as `replay`: it continues above `result.mark`, skipping up to 256 ids. A retry of the same bytes after a reboot is also `replay`, not `duplicate`, and means the same: it did not run again, so read the state.
- **No adoption.** A run of verified ids below the mark can only be old signed requests, so a device never adopts a "restarted" sequence. A manager that lost its sequence reads its mark (`deployment.get`, or a `replay` refusal) and continues above it. If it cannot, it is re-admitted with a higher `admitted_revision`, which resets its mark while check 6 refuses everything it signed before.

## 9. Caller kinds

This contract adds one principal to the [CLI privilege table](../CLI.md): **signed**, a request that passed section 7 on any transport. The table below is how unsigned callers change once a device holds a record, and it is the documented transition from the standalone postures ([Standalone postures](../STANDALONE_POSTURES.md)), not a silent change of what a posture means. Standalone devices (no record) keep today's table unchanged.

| Caller | No record (standalone) | Record, Normal | Record, Hardened | Record corrupt |
|---|---|---|---|---|
| signed | not applicable: nothing to verify against (`unauthenticated`) | per class: read, write, reboot, posture (with a controlled reboot), and the reset scopes section 11 allows | the same | `deployment_record_corrupt` |
| USB cable, unsigned | today's table | reads, native messaging, the node-discovery request ([CLI](../CLI.md#node-discovery)), and the recovery operations of section 11; **no configuration writes** | identification, and the local-unlock handshake | identification; `deployment.reset` |
| BLE paired (own PIN), unsigned | today's table | native messaging, reads and the node-discovery request ([CLI](../CLI.md#node-discovery)); no configuration writes, **no factory reset** | reads, a reboot and native messaging; no configuration writes, private streams, posture change or factory reset. BLE does not start with the default PIN | reads |
| MQTT, TLS verified, unsigned | today's table | reads (`status.get`, `config.schema`, `deployment.get`); state changes refused `unauthenticated` | the same | reads; else `deployment_record_corrupt` |
| local unlock (section 10) | not applicable | as signed, for reads and to unlock the posture | the management surface | `deployment.reset` only |
| LoRa remote admin (native) | today's table | reads only | reads only | reads |
| Ethernet console, logged in | today's table | reads only | off | reads |

Its point is that a transport never becomes authority: once a device belongs to a Deployment, changing it needs a member's signature or someone physically present.

- "Reads" here means operations of the read class that change nothing. `job.ack` is of the read class but releases an owed result, so an unsigned caller is refused it (`unauthenticated`) once a record exists; otherwise any link could discard a result before its manager collects it. Signed, it carries a `job_id` (section 7.1).
- A firmware update (`update.offer`, and `job.confirm` and `job.cancel` of an update job) is the `update` class ([UPDATES](UPDATES.md) section 5): a signed request on any transport, or the unsigned cable while the device holds no record. Once it holds one, the unsigned cable is refused like any other unsigned change, a local unlock included. No other caller has it, BLE with the device's own PIN included.
- `update.floor.recover`, the recovery of a security floor that cannot be read, is in the `update` class but **signed only**: the cable has it on no device, and an unsigned request is `signature-required` on a standalone device and `unauthenticated` once enrolled ([UPDATES](UPDATES.md) sections 4 and 5; since v0.4.1). It carries a `job_id` and is subject to section 8.
- The unsigned cable on an enrolled device in Hardened gets `hello`, the open `deployment.get` and `deployment.authority_update`, the unlock handshake, and on a Companion the native frames `CMD_APP_START` and `CMD_DEVICE_QUERY`. Every other read, native reads and messaging included, is refused (`locked`, or the native not-permitted error) until it holds a local unlock. A reboot and the factory reset stay, for someone physically present.
- Entering Hardened while a record exists is refused unless the record holds a local unlock secret. A signed `posture.set` lowers the posture. On a device with a record that takes a signature: neither the cable nor a local unlock can lower it from Hardened.
- BLE loses the native factory reset once a record exists. Otherwise a BLE factory reset followed by a BLE first provisioning would let a paired phone take a device over without touching it.
- `cli.run` runs one console line as the **signed** principal, on every transport that carries signed requests but LoRa ([OPERATIONS](OPERATIONS.md), "A console line, signed"; since v0.4.0). It adds nothing to the row above: the line is decided by the CLI table's signed row with the device's posture and record, so it may read, write, change the posture (raising to Hardened only with a local unlock secret in the record) and reach the `private` and `update` classes, and nothing more. The `secret` class is refused through it (`secret-class`): keys leave only in their wrapped operations. The `destructive` class stays refused to a signature (`not-permitted`: no remote erase or power-off; `clock back` is the cable's), and a line that reboots at once is refused (`reboots`; `device.reboot` answers first). A line's cable-only flag (lowering the posture) is lifted for a signature, as for `posture.set`. An unsigned `cli.run` is refused: `signature-required` on a standalone device, `unauthenticated` once enrolled. It carries a `job_id` (section 7.1) and is subject to section 8 like any write.
- Every path that formats or rebuilds storage keeps the record, or is gated as `deployment.reset` is. That includes the Companion's rescue console `rebuild` (the Repeater and Room server have no rescue console), which reformats and saves back identity, settings, contacts and channels: it saves the record back too. A recovery path is never a silent unenrollment.

## 10. Local unlock

A device entering Hardened while it holds a record must first hold a **local unlock secret**, so that a Reader can always unlock it over USB.
- The secret is set only by an authority: in the `deployment` object of a provisioning (`unlock_secret`, 32 random bytes), or by a signed request (`deployment.set_unlock`, a sensitive operation). It is never set unsigned, so the first person with a cable cannot set it. Either request is accepted only over the USB cable, so the secret never crosses a broker or a radio link.
- The device stores the secret itself, as a secret: an HMAC challenge needs the key, so a hash would not do. It lives in the record, is never readable over any surface, and is removed by `deployment.reset` and the factory reset.
- The unlock is an HMAC-SHA-256 challenge over USB only. The device sends a fresh random challenge, and a Reader holding the secret answers it:
  - `deployment.unlock_challenge` (no args) answers `{"challenge": <64 hex>, "expires_in_s": 60}`. A link holds one challenge; a new one replaces the old.
  - `deployment.unlock {"response": <64 hex>}`, where the response is HMAC-SHA-256 keyed with the 32-byte unlock secret over the 32 challenge bytes, answers `{"unlocked": true, "expires_in_s": 300}`. One attempt uses the challenge up, right or wrong.
  - Refusals: `usb_only` (not the unsigned cable), `no_unlock_secret`, `locked_out`, `bad-args`, `no_challenge` (none, or older than 60 s), `bad_response`. Five failed attempts lock unlocking for 60 s.
- An unlock lasts 5 minutes (`expires_in_s`). On native USB (Heltec V4, the nRF52 boards) it also ends when the USB host's connection drops, including when the host closes the port. A board behind a USB-UART bridge (Heltec V3) cannot see that, so only the 5 minutes apply there.

The unlock grants the reads and posture unlock shown in section 9. It never grants key export or configuration writes beyond what signed callers have.

## 10a. The continuity package

An enrolled device in Normal holds the Deployment's **continuity package**: the material a manager needs to bootstrap or recover the Deployment from this device ([Security and authority](SECURITY_AND_AUTHORITY.md), "Protected continuity material"). A MECON Companion holds one by default (a design decision). The device never reads the package. A manager encrypts it under a passphrase the user chooses before it arrives, and the passphrase never reaches the device.
- **Storing it.** `deployment.continuity.put {"package": <base64 of 1 to 768 bytes>, "generation": <1 to 2^32-1>}` is a sensitive operation: a member's signature, a job id and this link's channel nonce. It is answered `{"continuity": "stored", "generation": n}` and never echoes the package. A generation must rise above the one held (`stale_generation`), so a replaced package cannot be put back. Refusals: `not_enrolled`, `unauthenticated`, `deployment_record_corrupt`, `hardened`, `bad-args`.
- **At rest.** The device seals the package again under a 32-byte wrapping key it makes itself and never exports: an HMAC-SHA-256 keystream and an HMAC-SHA-256 tag, each under its own key derived from it, with a fresh nonce on every put. Package and key are two files, apart from the record. Destroying the key makes the package unreadable, whatever flash still holds.
- **Exporting it.** `deployment.continuity.export` (no args) answers `{"package", "generation"}`, the package as it was put. It goes to the unsigned USB cable, in Normal, and to nothing else: a signed request, BLE, a broker, TCP and LoRa get `usb_only`. Hardened gets `hardened`, and a device holding none gets `no_continuity`. A sealed file that fails its tag gets `continuity_corrupt`. It is never cached, and someone holding the cable still needs the passphrase to read what comes out.
- **Destroying it.** Entering Hardened destroys it within one pass of the device's loop, and so does booting in Hardened. Returning to Normal leaves none until a new put. `deployment.reset` and the factory reset destroy it too (section 11).
- `deployment.get` reports `continuity: {"present", "generation"}`, never the contents, on a role that can hold one.

## 10b. Delegated receive identities

*(Since v0.3.10. A Companion only, on builds with the inbox.)* An enrolled Companion in Normal can receive, decrypt and natively acknowledge direct text messages addressed to up to **four** further identities besides its own node key, for instance one a user shares with a car or a boat. The device never sends as a delegated identity: it holds no way to originate a message, request or advert in its name, and a command or a request sent to one is dropped. The limit of four is the build's, and is reported as `max` by `identity.delegate.list`.

- **Putting one.** `identity.delegate.put {"slot": 0..3, "pub": <64 hex>, "sealed": <base64 of 112 bytes>, "channel": 0..62 (optional)}` is a sensitive operation: a member's signature, a job id and this link's channel nonce, over any wire transport (USB, BLE, a broker, TCP), in Normal. `sealed` is the identity's private key sealed to this device's node key (mecon-dl-v1, below), so a broker, a log or a relay that carries the request never holds a usable key. Refusals: `not_enrolled`, `unauthenticated`, `deployment_record_corrupt`, `hardened`, `seal_invalid` (the seal does not open for this device, job, slot and public key), `bad_key` (not a valid private key), `key_mismatch` (the public key is not the sealed key's), `reserved_hash` (the key's first byte is `00` or `FF`, as for a node key), `same_as_node`, `duplicate` (the key is in another slot) and `bad-args`. A key may replace itself in its slot, and another key may replace the slot's. The answer is `{"delegate":"stored","slot","pub"}` (with `channel` when one was given), never cached and never carrying the key. It is not offered over LoRa, which has no nonce handshake.
- **Deleting one.** `identity.delegate.delete {"slot"}` is a signed request with a job id, in Normal; an empty slot answers `removed: false`. **Listing.** `identity.delegate.list` answers `{"max","identities":[{"slot","pub","channel"?}]}`: public keys only, and the local channel slot of an identity that has one.
- **Never readable.** No operation, link or posture returns a delegated private key, not even to the cable; nothing exports one. A manager that needs the key keeps its own copy.
- **At rest.** The table of keys is sealed under a 32-byte wrapping key the device makes itself and never exports, with the same construction as the continuity package (section 10a) under labels of its own (`mecon delegates enc v1`, `mecon delegates mac v1`; the file begins `MDG1`), and a fresh nonce on every save. The table and the key are two files, apart from the record and the continuity package. Destroying the key makes the table unreadable, whatever flash still holds.
- **Destroyed by** entering Hardened or booting in Hardened (within one pass of the loop), `deployment.reset`, and the factory reset (section 11), which also removes the two files. **Kept by** `identity.rotate`: a delegated identity is not the node key, so a rotation does not touch it. A Companion rescue `rebuild` removes them where it reformats (ESP32), as it removes the continuity package, and a manager puts them again. Returning to Normal leaves none until a new put.
- **Receiving.** A direct text message whose destination hash matches a delegated identity and that the node's own key did not open is tried against each delegated identity with that hash, in slot order, and against each stored contact whose hash matches the sender's: the device opens it only for a sender it already holds as a contact (a message carries a one-byte source hash, so the sender's key must be known), and only when the MAC verifies. The node's own identity is always tried first, so two identities that share a one-byte hash are tried in that order. The shared secret is made on receipt and never cached per contact.
  - Only a plain text message is accepted. A command, a CLI reply, a signed message, a request, a response or a path packet to a delegated identity is dropped, and nothing is answered as it.
  - **ACK.** The message is acknowledged natively: the ACK hash needs no recipient key, and the path return that carries it is made under the delegated key and names the delegated identity as its source, so the sender recognises the reply as coming from the identity it wrote to.
  - **Delivery.** The message goes where a message to the node's own identity goes: the stock app's native queue, under the sender's conversation, and the manager's `inbox.list` copy (OPERATIONS.md section 6.4), whose entry carries `identity`, the delegated public key. The native frame carries no recipient, so a stock app cannot show which identity was written to, and a reply from that conversation goes out from the node's own identity: the sender sees the answer come from another contact. That is the accepted cost of a stock app showing the message at all. A manager reads `identity` from the inbox.
  - **The optional local channel.** *(Since v0.3.10.)* A put that carries `channel` gives the identity a local channel slot, a number in the device's channel table (0..62; `bad-args` outside it). The slot is part of the identity's stored record, so it is sealed with the table and goes with the identity (delete, Hardened, reset, factory reset); a put replaces the whole record, so changing or clearing it is a new signed put with the key sealed under a new job, as a delivery change must be as strong as the key's own provisioning. While the slot holds a stored channel with a name, a message to that identity is delivered to the stock app as a **channel message on that slot**, its text `<sender name>: <text>` as a channel message reads, and the manager's `inbox.list` copy is unchanged (a direct message with `identity`). The stock app then shows each such identity as its own thread. The ACK and every receive rule above are the same.
    - **Never transmitted.** A slot some delegated identity holds is receive-only: the native text send and datagram send on it answer `ERR_CODE_NOT_PERMITTED`, `message.send` to it fails with `local-channel`, and the management channel's report and ping sends and the LoRa channel link refuse it. Nothing else in the firmware sends on a channel by slot. The binding is the identity's, not the channel's: the channel's secret should be one made for the purpose and shared with no one, since anyone holding it could still send on the air to a device that holds the same channel.
    - **Without a stored channel.** When the slot holds no channel (never put, or removed), the message takes the default path, the sender's conversation and the inbox, as if no channel were set; the binding stays and delivery returns when a channel is put on the slot again. A channel put on the slot afterwards, by anyone, becomes the identity's inbox and is send-protected for as long as the identity holds the slot; delete the identity, or put it again without `channel`, to release the slot.
  - **Duplicates.** One packet is processed once, whichever identity it names (the mesh's seen table is per packet); the inbox's one-message-once rule is per sender, time and text.
- `deployment.reset` reports `delegates` among what it removed when any were held.

**The seal, mecon-dl-v1.** It reuses the construction of the key wrap of `identity.key.export` (mecon-kx-v1, OPERATIONS.md) in the other direction, under a label of its own so a sealed delegated key and an exported key can never be mistaken for one another.
- **Ephemeral key:** the sealer makes an Ed25519 key pair `eph` for each seal and sends its public key.
- **Shared secret:** X25519 of `eph`'s scalar and the node's public key, both taken to Curve25519 as for mecon-kx-v1. The device computes it from its node private key and `eph`'s public key.
- **Key:** `K = HMAC-SHA256(shared, "mecon delegate-seal v1" ‖ job_id (4 bytes big-endian) ‖ slot (1 byte) ‖ eph public key (32) ‖ delegated public key (32))`. K binds the device (through the shared secret), the request's job, the slot and both keys, so a seal cannot be moved to another device, job, slot or public key.
- **Cipher and tag:** `ct = AES-128-CTR(K[0..15], counter from zero)` over the 64-byte private key in MeshCore's form (the clamped, expanded Ed25519 seed); `tag = HMAC-SHA256(K[16..31], ct)` cut to 16 bytes.
- **On the wire:** `sealed` is base64 of `eph public key ‖ ct ‖ tag` (112 bytes). The device checks the tag, in time that does not depend on it, before decrypting, then that the key is a valid private key whose public key is the one named and whose first byte is not `00` or `FF`.

`tools/mecon_dl.py` is a plain-Python reference, and `tools/mecon_dl_vectors.py` writes `test/fixtures/delegate_seal_v1.json`, a public vector (the node key of the mecon-kx-v1 vector, one delegated identity, an ephemeral key, the job and slot, the shared secret, K and the sealed bytes). The native tests reproduce the KDF and check the tag against it (`test/test_delegate_seal`), and the simulator's firmware opens it (`sim/tests/test_delegates.py`). Nothing here was run on a board or a phone: how the iOS and Android stock apps show these messages is not verified, and the time one key agreement takes on an nRF52 is not measured.

## 11. Enrollment changes, reset and recovery

| Operation | Removes | Keeps | Who |
|---|---|---|---|
| broker or Wi-Fi profile change | that profile | everything else | signed (commit-or-revert, [Operations](OPERATIONS.md) section 3.4) |
| `deployment.authority_update` | nothing; the set changes | everything | anyone who can reach the device (DAK-signed) |
| re-enrollment into the same Deployment | nothing | everything; the set and revision move forward | signed `deployment.provision` |
| `deployment.reset` (unenroll), healthy record | the record, watermarks, local unlock secret, continuity package, delegated identities, provisioned marker | node key, `device_id`, configuration, contacts, channels | signed, over USB only, in Normal |
| `deployment.reset`, corrupt record | the same | the same | USB cable in Normal; local unlock in Hardened |
| posture raise (Normal → Hardened) | the continuity package (section 10a) and the delegated identities (section 10b) | the record | signed (`posture.set`); the cable with no record, or with a local unlock held |
| posture lower (Hardened → Normal) | continuity material ([Security and authority](SECURITY_AND_AUTHORITY.md)) | the record | signed (`posture.set`); the cable only with no record |
| `identity.rotate` (new owner) | node key, and what was made with it. Companion: contacts, message queue. Repeater: the client ACL. Room server: the client ACL and its posts | configuration, record, posture, `device_id`, and a Companion's channels and delegated identities (section 10b) | signed and sensitive; refused without a readable record. Every role |
| Companion rescue `rebuild` | the continuity package where it reformats (ESP32); otherwise nothing: it saves everything else back, the record included. A manager puts the package again | everything | the cable |
| factory reset | everything, the record, the provisioned marker and `device_id` included | nothing | the cable only; never remote, never BLE once enrolled |

Rules:
- Each operation removes exactly what it names.
- A factory reset regenerates `device_id` from the cryptographic RNG. After erase the device is a new device, so a manager cannot re-attach old state to it.
- Removing the record's two copies deletes the older copy first, so a power cut in between never brings an older record back.
- Moving to a different Deployment is unenrollment followed by a first provisioning, which needs physical presence again.
- Rotation runs in this order: generate the new key, write the rotation statement, save the new key, swap, drop contacts and queue, clear the statement's pending mark, then one self-advert. The device reports the old and the new public key.
  - **The rotation statement** is what lets a manager that lost the result trust the new key. Before anything changes, the old key signs `MECON-NODEROT-v1` 0x00 `<text>`, where `<text>` is `{"v":1,"old":"<hex>","new":"<hex>","device_id":"<hex>","job_id":<n>}` (that member order, no spaces). It is stored atomically with its signature in a file of its own, marked drop-pending (the mark is not part of the signed text: the old key is gone by the time it is cleared).
  - `identity.rotation` (a plain read, in `hello`'s capabilities) returns `{"rotation":{"statement":"<the text, as a string>","sig":"<base64>"}}`, or an empty result when there is none; `deployment.get` carries the same `rotation` member. Both serve it only to a caller the privilege table lets read, because the statement names `device_id` (section 3.5). A statement stays until a later rotation replaces it.
  - **A manager that lost the result** (the link, the bridge or the broker dropped it, or the device lost power after the key save) cannot repeat the request: a request aimed at the old key is `wrong_device`. It reads `hello`, whose `node_key` is the new key but is signed by that same new key and so proves nothing, and `identity.rotation`. It trusts the new key only if the statement's `old` is the key it enrolled, the signature verifies against that old key over the domain and the text, `device_id` is the one it enrolled, and `new` equals the `hello` key. A `hello` forged by a party on the path fails the last check or has no statement the old key signed.
  - A power cut at each step: before the key save, the statement's `new` is not the node key at boot, the statement is deleted and the key is unchanged; after the key save and before the drop ends, the statement is still drop-pending, and the boot finishes the drop (contacts, their cached blobs, the queue) and clears the mark. A drop that cannot finish stays pending for the next boot. The old owner's contacts are therefore never left to the new key.
  - The new key comes from the platform's cryptographic RNG (section 12), redrawn if it is the current key or starts with a reserved id hash (`00`, `FF`); a source that delivers only zeros is a refusal (`rng`), never a fixed key. It is saved atomically (a failed save is `storage`, the old key stays), and only then swapped in.
  - Requests aimed at the old key are then `wrong_device`; the authority state (DAK, set, revision, members and their marks) is untouched, and the node key, old or new, grants nothing.
  - The self-advert is one zero-hop advert, like the app's default.
  - A device whose contacts cannot all be dropped after the swap answers `failed` (`contacts_not_dropped`); the key has changed, `hello` shows it, the statement stays drop-pending (the next boot retries), and the manager recovers the new key from `identity.rotation` as above.
  - Every role offers it, in the same steps and with the same statement. A Repeater or Room server drops its client ACL, whose shared secrets were made with the old key, so each client logs in again; a Room server also drops its posts, as the old owner's. Neither drops its neighbour table or radio settings. Its self-advert is one zero-hop advert too, and a failed drop is `contacts_not_dropped` on every role, retried at the next boot.
  - A revoked member's rotation is refused `issuer_revoked` like any other request of its.

## 12. Keys, randomness and secrets

- **Device keys and secrets** come from the platform's cryptographic RNG, fed by the hardware RNG: `esp_fill_random` on ESP32, and the nRF52's hardware RNG peripheral. This covers the node key, `device_id`, the BLE PIN, the local unlock challenge and the channel nonces. Never Arduino `random()`, which is a seeded libc PRNG on some cores.
  - The node key's seed mixes that source with the LoRa radio's noise (`RadioNoiseListener`). On the nRF52 with the CC310 the source is the CC310's TRNG. On ESP32, `esp_fill_random` has full entropy only while Wi-Fi or BLE runs, and a node key is made in `setup()` before either starts, so it is drawn inside `bootloader_random_enable()`, which feeds the RNG from the SAR ADC's noise.
  - Every other draw on an ESP32 may come when neither radio runs, as on a Repeater or Room server, and the ADC source cannot run beside the radio or another ADC user. So each boot takes a 32-byte seed from the ADC source at the start of `setup()`, and every later draw has a SHA-256 stream from that seed XORed in. The seed moves on after each draw. This covers `device_id`, the local unlock challenge, the channel nonces, a rotation's new key and an update's nonce.
- The update security floor rises only with the running image and is kept outside the record, in NVS or its own flash page ([UPDATES](UPDATES.md) section 4); a manifest's claim never moves it.
- **Wiping.** Key material is cleared with a wipe the compiler may not drop (a volatile loop), on every exit path of a rotation. A rotation's new key is drawn from a source that must pass a health test: not all zero, at least 16 distinct byte values, and not equal to the previous draw; otherwise the refusal is `rng`. After a rotation the old private key can remain in unerased flash blocks until they are reused (the file system replaces files atomically and does not erase in place), so a rotation protects against later use of the old key by the device, not against someone who images the flash of the same unit.
- **The DAK and manager keys** never exist on a device. Only public keys and signatures do.
- **The node private key** leaves a device only under the custody rule in [Security and authority](SECURITY_AND_AUTHORITY.md):
  - before provisioning, over a USB cable, and on a Companion by a phone paired with the device's own PIN in Normal;
  - after provisioning, by a signed request answered only to the requester's channel; with a corrupt record, over the cable unsigned.
  It never leaves in Hardened.
- **Never in any status, event, log, audit entry or screen telemetry stream:** Wi-Fi and broker passwords, the broker user, private keys, the local unlock secret, channel secrets. The screen stream is private because a frame can show message text and the pairing PIN. It reaches only the callers of the `private` class ([TELEMETRY](TELEMETRY.md)), a frame showing the pairing PIN is withheld, and it is never retained. Nothing else on a frame is redacted (pixels cannot be redacted reliably), so access control is its protection.

## 13. Error codes

`unauthenticated`, `unsupported_auth_version`, `unknown_issuer`, `issuer_revoked`, `bad_signature`, `wrong_deployment`, `wrong_device`, `authority_revision_ahead`, `stale_authority`, `replay`, `bad_channel_nonce`, `payload_too_large`, `deployment_record_corrupt`, `bad_authority_signature`, `bad_authority_set`, `stale_revision`, `untrusted_authority_key`, `unsupported_contract_version`, `bad_broker_roles`, `bad_deployment_name`, and `duplicate` (an acknowledgement, not a refusal). An unknown code is a refusal.

## 14. Product profiles

A product built on this contract may add fields to the `deployment` object and its own job classes. These must not weaken any check above, and the profile must say which fields it adds. MECON adds no profile fields today: autonomous outage forwarding, which an outage sync key would have served, is not planned, and this firmware does not import a legacy firmware's records, so there are no legacy job sequences to migrate *(corrected 2026-11-18: this said MECON's profile defines both)*. A generic device ignores profile fields it does not implement.

## 15. Review outcome

The first security review (2026-10-25) decided the questions this page had left open. The answers are folded into the sections above:

| Question | Decision | Section |
|---|---|---|
| Who may provision unsigned | the USB cable only; never BLE (whatever its PIN), a broker, the TCP port or LoRa *(corrected 2026-10-28: this row still said BLE with the device's own PIN after 6.1 was narrowed)* | 6.1 |
| Unsigned configuration writes over USB once enrolled | refused; recovery paths keep the record | 9, 11 |
| One suffix for every operation | kept; replay across transports is closed by `job_id` on everything but plain reads, and by the channel nonce on sensitive replies | 3.3, 7.1 |
| Remote erase | never | 11 |
| Boot counter save failure | sign nothing | 3.4 |
| `device_id` at factory reset | regenerated, from the cryptographic RNG | 11, 12 |
| The provisioned marker | kept, outside the formatted file system | 4 |
| Sequence adoption | never; one strict sequence per member, marks readable | 6.3, 8 |
| LoRa fragmentation | check 3 on the reassembled body; bounded per message id | 7 |

The review also changed: the size limits (2,048-byte set, 16 revoked ids, no rotations in a provisioning); marks kept apart from the record, and a failed write refused; the local unlock secret set only by an authority and stored as a secret; the byte-identical rule for every set delivery; the delete order; the error codes of section 5; the epoch bound; and binding `issuer` into the body.

## 16. Conformance

- Public test vectors: `test/fixtures/deployment_authority_public_v1.json`, generated by `tools/mecon_auth_vectors.py` from this page. Every key is derived from a public label, so these are test keys and valid nowhere. The vectors cover two authority sets, a rotation, a signed request, a signed event, a signed result, the node rotation statement and the signed device_id binding with and without a nonce, and a foreign claim (another key signing the same device_id) that only the Backend rule refuses. `--check` fails if the fixture drifts from the generator.
- Unit tests cover:
  - every check of sections 5 and 7, in order;
  - the record framing under damage of either copy and a power cut at each step;
  - the membership and re-admission rules;
  - the sequence at the mark, below it and across a reboot, and a failed mark write refusing the request.
- Simulated-board tests cover the record on every role and transport (`sim/tests/`, including `test_delegates.py`).
