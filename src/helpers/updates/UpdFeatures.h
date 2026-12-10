#pragma once
// Which parts of the update code a build carries.
//
// UPD_LORA: a firmware update over LoRa, the target's side (docs/contract/LORA_UPDATES.md section 8): update.manifest.part,
// update.offer's source.lora, the paused job state's transfer, the bulk codec (LoraBulk, LoraTransfer) and the slot's resumed
// write. It is carried where the contract enables the path: an ESP32 build, which has two application slots, the simulator,
// and the Wio Tracker L1 Repeater and Room server, whose platformio.ini defines it with UPD_STAGE_QSPI (a stage board, UpdSlot.h).
// Any other build (the other nRF52 envs) carries none of it, and answers a LoRa offer `unsupported-source`. The native unit tests
// define it in platformio.ini. -D UPD_NO_LORA leaves it out of a build that would otherwise have it (the tests use that to
// prove the answer), and a build may define UPD_LORA itself.
#if !defined(UPD_LORA) && !defined(UPD_NO_LORA) && (defined(ESP_PLATFORM) || defined(SIM_FREE_HEAP))
#define UPD_LORA 1
#endif

// The capability `hello` lists on a build that takes a deflate transfer over LoRa (docs/contract/LORA_UPDATES.md section 6): a
// manager offers a manifest that names `image.encoding` "deflate" only to a target that lists it. It names no operation, so
// hello lists it on every link, LoRa included.
#ifdef UPD_LORA
#define UPD_LORA_DEFLATE_CAPABILITY "update.lora.deflate"
#endif

// The capability `hello` lists on a loader board (UpdSlot.h, slotIsLoaderBoard(): the Wio Tracker L1 Repeater and Room server
// built with UPD_LOADER, or a simulated board playing one): a stage image offered to it is applied by the nRF52 apply loader,
// not only staged (docs/contract/UPDATES.md section 3.1). Like UPD_LORA_DEFLATE_CAPABILITY it names no operation, so hello
// lists it on every link.
#define UPD_STAGE_APPLY_CAPABILITY "update.stage.apply"

// UPD_FLOOR_RECOVER: update.floor.recover (docs/contract/UPDATES.md section 4), the signed recovery of a floor store that
// cannot be read. Carried by the builds whose store can tear: the nRF52 builds with a floor page (MECON_FLOOR_PAGE), and the
// simulator, whose floor file stands in for it. Elsewhere the operation does not exist (unknown-op).
#if !defined(UPD_FLOOR_RECOVER) && (defined(SIM_FREE_HEAP) || (defined(NRF52_PLATFORM) && defined(MECON_FLOOR_PAGE)))
#define UPD_FLOOR_RECOVER 1
#endif
