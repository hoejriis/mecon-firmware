# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The reboot-loop guard (src/helpers/RebootLoop.h, #805): a power-on or an invalid record starts at zero, the first three
# watchdog reboots wait the watchdog's own time, each later one twice as long up to 6 hours, and a healthy period ends the run.
RL=src/helpers/RebootLoop.h
mutate rl_power_on_keeps_the_count $RL '  if (power_on || !valid(r)) clear(r);' '  if (!valid(r)) clear(r);' unit:test_reboot_loop
mutate rl_invalid_record_trusted $RL '  if (power_on || !valid(r)) clear(r);' '  if (power_on) clear(r);' unit:test_reboot_loop
mutate rl_no_backoff $RL '  for (uint8_t k = FREE; k <= r.count && ms < WAIT_MAX_MS; k++) ms = ms > WAIT_MAX_MS / 2 ? WAIT_MAX_MS : ms * 2;' '' unit:test_reboot_loop
mutate rl_backoff_one_early $RL 'for (uint8_t k = FREE; k <= r.count' 'for (uint8_t k = FREE - 1; k <= r.count' unit:test_reboot_loop
mutate rl_free_reboots_doubled $RL '  if (!valid(r) || r.count < FREE || base_ms >= WAIT_MAX_MS) return base_ms;' '  if (!valid(r) || r.count <= FREE || base_ms >= WAIT_MAX_MS) return base_ms;' unit:test_reboot_loop
mutate rl_no_cap $RL 'ms = ms > WAIT_MAX_MS / 2 ? WAIT_MAX_MS : ms * 2;' 'ms = ms * 2;' unit:test_reboot_loop
mutate rl_reboot_not_counted $RL '  if (r.count < 255) r.count++;' '' unit:test_reboot_loop
mutate rl_healthy_ignored $RL '  r.count = 0;
  if (!valid(r)) r.last = R_NONE;' '  if (!valid(r)) r.last = R_NONE;' unit:test_reboot_loop
mutate rl_count_not_sealed $RL '  return ~r.magic ^ ((uint32_t)r.count |' '  return ~r.magic ^ ((uint32_t)0 |' unit:test_reboot_loop
