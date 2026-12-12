# A node's own timed adverts take at most a quarter of the duty limit (#825; src/helpers/AdvertBudget.h)
F=src/helpers/AdvertBudget.h
U=unit:test_advert_budget
T=sim/tests/test_advert_budget.py
mutate ab_never_stretched $F '  return configured_ms < min_ms ? min_ms : configured_ms;' '  return configured_ms;' "$U"
mutate ab_never_stretched_sim $F '  return configured_ms < min_ms ? min_ms : configured_ms;' '  return configured_ms;' "$T"
mutate ab_share_ignored $F '  const uint64_t budget = (uint64_t)limit_ms * share_pct / 100;' '  const uint64_t budget = (uint64_t)limit_ms;' "$U"
mutate ab_rounded_down $F '  const uint64_t min_ms = ((uint64_t)air_ms * 3600000ULL + budget - 1) / budget;' '  const uint64_t min_ms = ((uint64_t)air_ms * 3600000ULL) / budget;' "$U"
mutate ab_off_turned_on $F '  if (configured_ms == 0) return 0;' '' "$U"
mutate ab_repeater_unstretched examples/simple_repeater/MyMesh.cpp '  return mesh::advertIntervalMs(configured_ms, advert_air_ms, getDutyLimitMs());' '  return configured_ms;' "$T"
