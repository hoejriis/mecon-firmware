#pragma once
// A bench check of the QSPI stage on the board itself (Issue #692): `stage test <bytes>` over the USB cable writes a known
// stream into the stage through the slot calls, in 115-byte pieces as LoRa frames come, takes it up again from slotKept()
// halfway as a reboot would (the page read back and programmed again), hashes the stage read back from flash against the
// stream, finishes, and erases what it wrote. It prints only sizes, times and whether the hashes agree.
//
// Built only with MECON_STAGE_BENCH, which no release or CI build defines: a bench build, like `battery test`.
#if defined(UPD_STAGE_QSPI) && defined(MECON_STAGE_BENCH)
#include <Arduino.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "UpdSlot.h"
#include "helpers/deployment/DepHmac.h"

namespace Upd {

inline uint8_t benchByte(uint32_t i) {   // the stream: a byte per offset, from a mix of the offset
  uint32_t x = i * 2654435761u;
  x ^= x >> 15;
  return (uint8_t)(x ^ (x >> 7));
}

// False when the line is not `stage test ...`.
inline bool stageBenchLine(const char* cmd, char* reply, size_t cap) {
  static const char Q[] = "stage test ";
  if (strncmp(cmd, Q, sizeof(Q) - 1) != 0) return false;
  const uint32_t size = (uint32_t)strtoul(cmd + sizeof(Q) - 1, nullptr, 10);
  if (size < 2 || size > slotCapacity()) {
    snprintf(reply, cap, "Err - stage test <2 to %lu bytes>", (unsigned long)slotCapacity());
    return true;
  }
  uint8_t piece[115];
  Dep::Sha256Ctx want;
  Dep::sha256Init(&want);
  const uint32_t t0 = millis();
  if (!slotOpen(size)) { snprintf(reply, cap, "Err - open"); return true; }
  uint32_t at = 0, resumed_at = 0;
  bool resumed = false;
  while (at < size) {
    const uint32_t n = size - at < sizeof(piece) ? size - at : (uint32_t)sizeof(piece);
    for (uint32_t k = 0; k < n; k++) piece[k] = benchByte(at + k);
    if (!slotWrite(at, piece, n)) { slotAbandon(); snprintf(reply, cap, "Err - write at %lu", (unsigned long)at); return true; }
    at += n;
    if (!resumed && at >= size / 2) {   // a reboot: what the stage keeps, then the stream again from the frame holding it
      resumed = true;
      resumed_at = slotKept() / sizeof(piece) * sizeof(piece);
      if (!slotResume(size, resumed_at)) { slotAbandon(); snprintf(reply, cap, "Err - resume at %lu", (unsigned long)resumed_at); return true; }
      at = resumed_at;
    }
  }
  const uint32_t t_write = millis() - t0;
  for (uint32_t i = 0; i < size; i += sizeof(piece)) {   // the stream's hash, made again
    const uint32_t n = size - i < sizeof(piece) ? size - i : (uint32_t)sizeof(piece);
    for (uint32_t k = 0; k < n; k++) piece[k] = benchByte(i + k);
    Dep::sha256Update(&want, piece, n);
  }
  uint8_t w[32], g[32], buf[256];
  Dep::sha256Finish(&want, w);
  Dep::Sha256Ctx got;
  Dep::sha256Init(&got);
  for (uint32_t i = 0; i < size; i += sizeof(buf)) {
    const uint32_t n = size - i < sizeof(buf) ? size - i : (uint32_t)sizeof(buf);
    if (!slotRead(i, buf, n)) { slotAbandon(); snprintf(reply, cap, "Err - read at %lu", (unsigned long)i); return true; }
    Dep::sha256Update(&got, buf, n);
  }
  Dep::sha256Finish(&got, g);
  const bool same = memcmp(w, g, 32) == 0;
  const bool fin = slotFinish();
  const uint32_t t1 = millis();
  slotAbandon();
  while (slotEraseStep()) {}
  snprintf(reply, cap, "%s - stage test %lu B: resumed at %lu, hash %s, finish %s, write %lu ms, total %lu ms, erased",
           same && fin ? "OK" : "Err", (unsigned long)size, (unsigned long)resumed_at, same ? "same" : "DIFFERENT",
           fin ? "ok" : "FAILED", (unsigned long)t_write, (unsigned long)(t1 - t0));
  return true;
}

}  // namespace Upd
#endif
