#pragma once
// The update slot and the boot selection (docs/contract/UPDATES.md sections 6 and 7): the platform part of an install.
//
//   ESP32 (ESP_PLATFORM)   esp_ota: the inactive OTA partition, written sequentially (each sector is erased as the write
//                          reaches it), activated with esp_ota_set_boot_partition. The bootloader's app rollback is the
//                          first stage of the rollback: an image boots pending-verify and is marked valid once its
//                          start-up checks pass (markValid); a reset before that returns to the previous slot.
//   nRF52 + UPD_STAGE_QSPI the stage in the Wio Tracker L1's QSPI flash (UpdQspi.h), written by the stage writer (UpdStage.h)
//                          and never activated: a stage board (slotIsStageBoard). The Repeater and Room server only.
//   + UPD_LOADER           the same stage, applied by the nRF52 apply loader below main: a loader board
//                          (UpdLoaderBoard.h), whose slots are the loader record's.
//   simulated boards       files beside the data directory: <dir>.ota0 and <dir>.ota1 hold the two slots' images and
//                          <dir>.otadata the running slot, the slot the next boot runs and the pending-verify flag. The
//                          start of a node is its bootloader: slotBoot() switches slots and rolls back as ESP32 does.
//   anything else          no slot: every call fails.
#include <stddef.h>
#include <stdint.h>

namespace Upd {

// At boot, before anything reads the running image: on the simulated board, the bootloader's slot switch and rollback.
void slotBoot();

uint32_t slotCapacity();   // bytes the inactive slot holds; 0 when there is none

// A sequential write of the inactive slot. open() starts one (abandoning any other); write() appends at `offset`, which
// must be the number of bytes written so far; read() reads back what was written.
bool slotOpen(uint32_t size);
bool slotWrite(uint32_t offset, const uint8_t* p, size_t n);
bool slotRead(uint32_t offset, uint8_t* p, size_t n);
// Reopens the inactive slot for a write that was cut (a LoRa transfer that paused and a device that rebooted, LORA_UPDATES.md
// section 7): `offset` bytes of an image of `size` bytes are already there and are kept, and write() goes on at `offset`.
// Nothing is erased up front; each sector is erased only when a write first reaches its start, and the sector holding
// `offset` (when it is not at the sector's start) never is, since its first bytes are the image's. False where the slot
// cannot take it: no slot, a size or offset past the slot, or (the simulated board) fewer than `offset` bytes there.
bool slotResume(uint32_t size, uint32_t offset);
// The first sector a resumed write erases: the first that starts at or after `offset`. A sector that holds the image's
// first `offset` bytes in part (an offset inside it) is never erased; a sector that starts exactly at `offset` holds none
// of them, and may hold anything (the slot's old image), so it is erased when the write reaches it.
inline uint32_t slotFirstErase(uint32_t offset, uint32_t sector) { return (offset + sector - 1) / sector * sector; }
// The write is complete: the platform checks the image's own format (esp_ota_end, or esp_image_verify for a resumed write).
// False: it is not a bootable image.
bool slotFinish();
// The bytes of the write in progress that a reboot keeps, which a resume may start at or below: on a stage (an nRF52 with
// UPD_STAGE_QSPI), the whole pages programmed so far, as the page collecting is in RAM; elsewhere every byte written.
uint32_t slotKept();
// Abandons a write and erases the first sector, so the slot holds no bootable image; eraseStep() erases the rest one
// sector per call and returns false once nothing is left. Erasing never runs in one go: it would hold the loop.
void slotAbandon();
bool slotEraseStep();

bool slotActivate();   // the next boot runs the written image, on trial (pending-verify)

// The slots by identity: the partition's flash address on ESP32, 1 or 2 on the simulated board, 0 where there is none.
// What runs and what boots next is read from the slots themselves, never inferred from an image's hash.
uint32_t slotRunning();            // the slot the running image came from
uint32_t slotBooting();            // the slot the next boot runs
uint32_t slotWritten();            // the slot an install writes: the one not running
bool slotSetBoot(uint32_t id);     // the next boot runs that slot's image, on trial: ESP-IDF writes every new boot
                                   // entry as NEW, so even an image that ran before must prove itself again

// SHA-256 of the running application image: exactly its bytes, as a manifest's image.sha256 names them. Computed once
// at boot (about 1.7 MB read); false where the platform cannot say.
bool runningHash(uint8_t out[32]);

// SHA-256 of the application in flash, for hello's image_sha256, where runningHash() cannot say: an nRF52 whose bootloader
// installs it (slotIsDfuBoard). It is the self-described image, trailer included: the package's firmware.bin. The manifest there
// names the whole package, so this is never compared with one and never attests an install. False elsewhere.
bool applicationHash(uint8_t out[32]);

// The running image's version, as preflight orders it and attestation reports it: the compiled version
// (mecon::versionFull()). The simulated board's image may declare another in "<dir>.version" (one line), read once a
// boot, because a build container without git tags compiles "unknown", which orders below every min_from.
const char* runningVersion();

// A target whose bootloader installs the image itself (UPDATES.md section 6, kind bootloader-dfu): the nRF52 with the
// Adafruit bootloader, or a simulated board started as one ("<dir>.dfu-board" exists). slotEnterDfu() resets into the
// bootloader's serial DFU (GPREGRET 0x4e); the simulated board exits with status 76 for the test to play the bootloader.
bool slotIsDfuBoard();
void slotEnterDfu();

// A target whose written slot is a stage (LORA_UPDATES.md section 8, the nRF52 apply loader): the image is written and
// verified against the manifest's digest there, and nothing activates it, since the step that applies it is not built.
// The job then ends `applied`, step `staged`. The nRF52 with UPD_STAGE_QSPI is one; the simulated board plays one when
// "<dir>.stage-board" exists, and then keeps a resume at a whole 4 KB page (slotKept), as the QSPI stage does.
bool slotIsStageBoard();

enum RunState : uint8_t { RS_VALID, RS_PENDING, RS_UNKNOWN };
RunState runningState();   // pending: booted from an install and not yet marked valid (the bootloader's rollback window)
bool markValid();          // ends the rollback window

// A loader board (UpdLoaderBoard.h): a stage board whose stage the nRF52 apply loader programs into main. The nRF52 with
// UPD_LOADER is one; the simulated board plays one when "<dir>.loader-board" exists. Its rollback window is the loader's
// trial, which lasts until the confirm, so markValid() there is the confirm and the start-up checks never call it. On
// any other target slotIsLoaderBoard() is false and slotSettle() does nothing.
bool slotIsLoaderBoard();
// Ends the loader record once the service has ended its own record (an apply confirmed, reverted, refused or halted).
void slotSettle();
// A loader board's security floor (UpdFloor.h): its floor page, raised only through the loader record (Ldr::raiseFloor),
// after a confirm or for an image installed by USB.
bool slotLoaderFloorRead(uint32_t* out);
bool slotLoaderFloorRaise(uint32_t v);

}  // namespace Upd
