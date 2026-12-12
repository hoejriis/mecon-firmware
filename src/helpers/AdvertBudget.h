#pragma once

#include <stdint.h>

/**
 * A node's own periodic adverts must leave room in the duty window for the traffic it carries and answers.
 *
 * At the default 2-minute local advert, an advert costs about 1.3 s of airtime on SF10/125, which is about 39 s an
 * hour: more than the whole 36 s of a 1% band. The window then never drains, and a multi-frame reply drips out one
 * frame at a time, past its receiver's reassembly window. On faster presets the same interval costs a small share.
 *
 * So the interval between a node's own adverts is stretched until their airtime takes at most
 * ADVERT_DUTY_SHARE_PCT of the duty limit. The configured interval is kept as set; only the schedule stretches, and
 * it goes back to the configured interval when the preset or limit makes room again. Dependency-free for native tests.
 */
#define ADVERT_DUTY_SHARE_PCT 25

namespace mesh {

// The shortest interval (ms) between a node's own adverts of `air_ms` each, so that one hour of them stays within
// `share_pct` of `limit_ms` (the duty limit as airtime per hour). 0 when nothing is known yet (no estimate, no limit).
inline uint32_t advertMinIntervalMs(uint32_t air_ms, uint32_t limit_ms, uint32_t share_pct = ADVERT_DUTY_SHARE_PCT) {
  if (air_ms == 0 || limit_ms == 0 || share_pct == 0) return 0;
  const uint64_t budget = (uint64_t)limit_ms * share_pct / 100;   // airtime per hour the adverts may take
  if (budget == 0) return 3600000UL;                               // no share at all: one an hour at most
  const uint64_t min_ms = ((uint64_t)air_ms * 3600000ULL + budget - 1) / budget;
  return min_ms > 0xFFFFFFFFULL ? 0xFFFFFFFFUL : (uint32_t)min_ms;
}

// The interval to schedule: the configured one, stretched to the minimum when it is shorter. 0 (off) stays off.
inline uint32_t advertIntervalMs(uint32_t configured_ms, uint32_t air_ms, uint32_t limit_ms,
                                 uint32_t share_pct = ADVERT_DUTY_SHARE_PCT) {
  if (configured_ms == 0) return 0;
  const uint32_t min_ms = advertMinIntervalMs(air_ms, limit_ms, share_pct);
  return configured_ms < min_ms ? min_ms : configured_ms;
}

}
