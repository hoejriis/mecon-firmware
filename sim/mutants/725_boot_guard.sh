# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The boot guard (src/helpers/BootGuard.h): only boots that ended inside the file-system phase count, a good boot or a power-on
# reset clears the count, ExtraFS at 3, everything at 5 and every 5 after, the policy caps the action, and the record is sealed
mutate bg_power_on_keeps_the_count src/helpers/BootGuard.h '  if (power_on || !valid(r)) {' '  if (!valid(r)) {' unit:test_boot_guard
mutate bg_invalid_record_trusted src/helpers/BootGuard.h '  if (power_on || !valid(r)) {' '  if (power_on) {' unit:test_boot_guard
mutate bg_good_boot_keeps_the_count src/helpers/BootGuard.h '  } else {
    r.count = 0;
  }' '  }' unit:test_boot_guard
mutate bg_done_keeps_the_count src/helpers/BootGuard.h '  r.in_fs = 0;
  r.count = 0;
  seal(r);' '  r.in_fs = 0;
  seal(r);' unit:test_boot_guard
mutate bg_done_leaves_the_phase_open src/helpers/BootGuard.h '  r.in_fs = 0;
  r.count = 0;
  seal(r);' '  r.count = 0;
  seal(r);' unit:test_boot_guard
mutate bg_format_all_every_boot src/helpers/BootGuard.h ' && (r.count - ALL_AFTER) % ALL_AFTER == 0) {' ') {' unit:test_boot_guard
mutate bg_extra_repeats src/helpers/BootGuard.h '  } else if (policy != POLICY_REPORT_ONLY && has_extra && r.count == EXTRA_AFTER) {' '  } else if (policy != POLICY_REPORT_ONLY && has_extra && r.count >= EXTRA_AFTER) {' unit:test_boot_guard
mutate bg_extra_without_extrafs src/helpers/BootGuard.h '  } else if (policy != POLICY_REPORT_ONLY && has_extra && r.count == EXTRA_AFTER) {' '  } else if (policy != POLICY_REPORT_ONLY && r.count == EXTRA_AFTER) {' unit:test_boot_guard
mutate bg_report_only_formats src/helpers/BootGuard.h '  } else if (policy != POLICY_REPORT_ONLY && has_extra && r.count == EXTRA_AFTER) {' '  } else if (has_extra && r.count == EXTRA_AFTER) {' unit:test_boot_guard
mutate bg_extra_only_formats_all src/helpers/BootGuard.h '  if (policy == POLICY_ALL && r.count >= ALL_AFTER' '  if (policy != POLICY_REPORT_ONLY && r.count >= ALL_AFTER' unit:test_boot_guard
mutate bg_count_wraps src/helpers/BootGuard.h '    if (r.count < 255) r.count++;' '    r.count++;' unit:test_boot_guard
mutate bg_report_not_kept src/helpers/BootGuard.h '    r.last_action = a;
    r.last_count = r.count;' '    r.last_count = r.count;' unit:test_boot_guard
mutate bg_check_skips_the_count src/helpers/BootGuard.h '  return ~r.magic ^ ((uint32_t)r.in_fs | ((uint32_t)r.count << 8) |' '  return ~r.magic ^ ((uint32_t)r.in_fs |' unit:test_boot_guard
mutate bg_phase_not_entered src/helpers/BootGuard.h '  r.in_fs = 1;
  seal(r);
  return a;' '  seal(r);
  return a;' unit:test_boot_guard
