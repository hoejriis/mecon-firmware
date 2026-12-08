# Security model

> This page explains the security model. The rules a device enforces are normative in the [contract](contract/README.md), above all [management authority](contract/AUTHORITY.md).

## Standalone postures

A device that belongs to no Deployment follows the Normal and Hardened postures ([security postures](STANDALONE_POSTURES.md), [command-line engine](CLI.md)). There, authority comes from the transport: the cable, a BLE link paired with the device's own PIN, or a remote login. Hardened keeps management on the cable. Every native management frame is refused on the TCP port and over a default-PIN BLE link. Once a device is enrolled, the Deployment rules below apply.

## Principles

- MeshCore RF cryptography remains MeshCore's responsibility.
- **Transport access, broker reachability and device authority are separate concepts.**
- A MECON **Deployment** is the administrative trust domain.
- Device authority is rooted in a Deployment Authority Key (DAK); Backend instance authority is explicitly granted under that Deployment authority contract.
- Observation, configuration, messaging, management/admin, resilience/backfill and OTA are distinct capabilities and may be authorized separately.
- Secrets are write-only through ordinary management APIs. The two narrow exceptions are the device private key under the custody rules and the BLE pairing passkey (see [Security and authority](contract/SECURITY_AND_AUTHORITY.md)).
- No management transport grants an unrestricted shell, arbitrary execution surface or raw secret-store access merely because it is authenticated.
- Security posture controls local exposure; it does not redefine who has Deployment authority.

The Deployment authority layer is the public [Management authority contract](contract/AUTHORITY.md) in this repository. Firmware and managers implement that contract rather than inventing transport-specific trust rules. *(Corrected 2026-10-25: this paragraph earlier named a Backend-side contract maintained by MeshContinuum. By design decision the generic contract is public here, and conformance with any Backend's own contract is checked in the conformance work.)*

## Normal and Hardened posture

> The standalone line (no Deployment, no enrolment) implements a smaller Normal and Hardened pair; see [Standalone security postures](STANDALONE_POSTURES.md) for exactly what is shipped. This section is the managed-fleet target.

### Normal

Normal preserves ordinary MeshCore interoperability and MECON convenience access. Stock USB/WebSerial and applicable BLE remain available according to the Normal connectivity mode. A Normal device may hold protected Deployment continuity material.

### Hardened

Hardened is a managed-infrastructure posture for devices where physical access/proximity must not imply trust.

Hardened requirements:

- BLE is not initialized at boot.
- Wi-Fi-capable targets expose infrastructure/outbound Wi-Fi/MQTT only, not stock-app or local Web management surfaces.
- Stock MeshCore USB/WebSerial administration is unavailable.
- Unauthenticated USB reveals only minimal non-sensitive identity/status and that an authenticated MECON Reader is required.
- Authenticated same-Deployment Reader USB, MQTT and secure RF management remain available where the target supports them.
- A Hardened Companion does not display received message content/identity and cannot send user messages from its local UI.
- No unauthenticated physical UI operation changes posture, management configuration or enrolled state.
- Connectivity failure never enables a weaker fallback such as BLE.
- Authenticated Deployment administration retains applicable telemetry, diagnostics and configuration capabilities; Hardened protects local/untrusted exposure rather than hiding operational state from the administrator.

Changing posture requires authenticated management and a controlled reboot.

**Target, not all shipped.** The list above is the model's requirement. What this firmware does is in [Standalone security postures](STANDALONE_POSTURES.md) and [AUTHORITY](contract/AUTHORITY.md); where it differs, as checked against the code on 2026-11-08 and re-read against the code on main on 2026-12-08:
- **BLE** starts in Hardened when the PIN is not the default (`Posture::bleMayStart`). A default-PIN link is untrusted and gets no management.
- **USB.** Without a Deployment record, the cable keeps its rows in Hardened, a key export apart (`CliPolicy.h`). With a record, the unsigned cable identifies the device and offers the local unlock, and that is all.
- **Changing posture.** `posture.set` reboots about 1.5 s after a change. The CLI's `set posture` saves the change without a restart, and what starts in each posture (BLE, the TCP server) follows at the next boot.
- **Local UI.** In Hardened the display hides message text and names (`DisplayPrivacy.h`). No local UI on these builds composes or sends a user message in either posture, so there is nothing to block.

- **MQTT.** Hardened uses a static broker profile only with TLS and an anchor, a fingerprint or a CA (since v0.4.0), and refuses plain profiles. A discovery profile is TLS by definition. Hardened also keeps the TCP companion server from starting.
- **Console lines through a signature.** `cli.run` runs one console line as the signed principal (since v0.4.0), decided by the same privilege table as every other caller, never over LoRa. It does not change who holds authority: the secret and destructive classes are refused through it ([managed operations](contract/OPERATIONS.md#a-console-line-signed)).

A full external flash erase/reflash by a person with physical possession is outside the enrolled firmware trust model.

## Damaged posture

The posture is persisted with the prefs and saved atomically (STANDALONE_POSTURES). A stored value that is not Normal is read as Hardened, so damage can only make the device stricter. There is no separate fail-secure state: a design decision of 2026-11-08 removed it from this model, since reading damage as Hardened already fails to the safe side. A device left in Hardened this way recovers as any Hardened device does: a signed `posture.set` or the local unlock when it is enrolled, or a factory reset over the cable.

## Deployment authority

A device persists the Deployment identity/trust material required by the frozen Deployment authority contract. Backend instance keys are trusted only when authorized by the Deployment authority chain; MQTT broker discovery, DNS/mDNS results, network location or successful TLS establishment do not themselves grant device authority.

Revocation/generation rules are monotonic as defined by the Deployment authority contract. State-changing commands require current authority plus stable job identity/replay protection.

Normal/Hardened posture is orthogonal to Deployment membership: **Normal → Hardened does not unenroll the device or remove its ability to recognize authorized Backend/Reader management.**

## Protected continuity storage boundary

Built for the continuity package (design decisions of 2026-11-08 and 2026-11-14): the operations, the sealing at rest and the destruction are in [AUTHORITY section 10a](contract/AUTHORITY.md). A MECON Companion holds the package by default; its export is protected by a passphrase the device never sees.

A Companion can also receive for up to four **delegated identities** (Since v0.3.10; [AUTHORITY section 10b](contract/AUTHORITY.md)). Their private keys arrive sealed to the node key (`mecon-dl-v1`) in a member's signed, sensitive request over any wire link, are held sealed at rest under a key the device never exports, are never readable on any link, and are destroyed by Hardened, a Deployment reset and a factory reset. The device only receives, decrypts and acknowledges as one; it never sends as one. An identity may name a local channel slot where its messages are shown as `sender: text`; no send on that slot is accepted.

Firmware provides a bounded protected storage boundary for Deployment continuity/recovery material.

At the posture layer the contents are **opaque**: package schema, package generation, sync-key generation and Join/Recovery orchestration belong to the Deployment continuity contract, not the posture implementation.

Security invariants:

- Normal may hold the protected continuity blob.
- Hardened has no usable continuity/recovery authority.
- Normal → Hardened cryptographically destroys local ability to use/decrypt the blob; physical flash-sector overwrite is not required if destruction of wrapping/decryption material makes stale bytes unusable.
- Hardened must not export continuity material over USB, MQTT, RF, status or diagnostics.
- Hardened → Normal leaves continuity material unprovisioned until an authorized provisioning/recovery flow supplies new material.

This continuity material is distinct from the Deployment membership/authority state required for a Hardened device to remain administrable.

## MQTT and broker trust

MECON uses one active MQTT session. A locally discovered broker may be preferred over cloud, but discovery is reachability only. The selected endpoint must satisfy the configured transport security requirements, while commands received through it must independently satisfy Deployment authority.

Remote state-changing jobs use stable identifiers and replay/idempotency protection across endpoint changes and direct transports.

## USB, Reader and RF management

Normal stock USB access remains available. Hardened stock USB does not.

A deployed MECON Reader may administer a Hardened device over USB only after proving current authority from the same Deployment. Do not create a separate per-device Reader ACL merely for USB; the Deployment authority model is the trust source.

Secure RF management is an authorized management transport, especially for repeaters without Wi-Fi. It follows the same logical management/configuration contract as MQTT/Reader rather than defining an independent security model.

## Secrets

Wi-Fi passwords, MQTT credentials/tokens, MeshCore private identity material, Deployment private authority material and continuity/recovery secrets are never returned in clear text by ordinary status/configuration reads or logs.

## OTA

Managed OTA installs only approved firmware represented by authenticated/integrity-checked release metadata compatible with hardware, role and variant.

Hardened posture permits OTA over authenticated management paths supported by the target; it does not require USB-only upgrades. In the model, Normal `Both` mode may temporarily stop BLE during OTA to recover heap. This firmware's connectivity modes are `ble` and `wifi`, never both at once (`ConnMode.h`), so it has no such step.

USB/full reflash remains the ultimate physical recovery path.

## Backend federation boundary

Backend federation and device authority are complementary but distinct. Backends may replicate Deployment state between trusted Backend instances, but federation membership alone does not grant device authority: an instance still requires authorization under the Deployment authority contract.

Firmware does not implement Backend-to-Backend state federation and does not need to understand federation HLCs, cursors, snapshots or replicated user/session semantics.

## Backend independence

No MeshContinuum-specific hostname, account or credential is compiled into generic public firmware.