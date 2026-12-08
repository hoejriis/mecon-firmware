# The battery guard's protective sleep on the nRF52 boards (Issue #423): src/helpers/BatterySleepNrf52.h (the comparator's
# threshold, the retained RAM section, the wake cause), the comparator and USB wakes in BatterySleep.h's boot guard, a
# refused sleep's reason, and external power from what the board senses
TOPIC=426_battery_sleep_nrf52
U=unit:test_battery_sleep
# a threshold just under the recovery voltage taken: the comparator would wake the device on a cell that has not recovered
mutate threshold_below_recovery src/helpers/BatterySleepNrf52.h '    if (mv >= want_mv) {' '    if (mv + 413 >= want_mv) {' $U
# an equal threshold refused: one step higher than needed
mutate threshold_equal_refused src/helpers/BatterySleepNrf52.h '    if (mv >= want_mv) {' '    if (mv > want_mv) {' $U
# a VDD reading out of range trusted: the threshold computed from a bad reading
mutate vdd_range_ignored src/helpers/BatterySleepNrf52.h '  if (vdd_mv < VDD_MIN_MV || vdd_mv > VDD_MAX_MV || !divider_x1000 || !want_mv) return r;' '  if (!divider_x1000 || !want_mv) return r;' $U
# the comparator's REFSEL encoding off by one sixteenth (the eighths and the odd sixteenths swapped)
mutate refsel_encoding src/helpers/BatterySleepNrf52.h 'inline uint8_t refselOf(uint8_t k) { return (k & 1) ? (uint8_t)(8 + (k - 1) / 2) : (uint8_t)(k / 2 - 1); }' 'inline uint8_t refselOf(uint8_t k) { return (k & 1) ? (uint8_t)(k / 2) : (uint8_t)(8 + k / 2); }' $U
# block 8's sections taken as 4 KB like the others: the wrong RAM section retained, the block lost in SYSTEMOFF
mutate ram_section_block8 src/helpers/BatterySleepNrf52.h '  return {8, (uint8_t)((o - 0x10000u) / 0x8000u)};' '  return {8, (uint8_t)((o - 0x10000u) / 0x1000u)};' $U
# a comparator wake taken for a reset: the device boots fully on a rebound instead of rechecking
mutate comparator_wake_as_reset src/helpers/BatterySleepNrf52.h '  if (resetreas & RR_LPCOMP) return BatterySleep::W_COMPARATOR;' '  if (resetreas & RR_LPCOMP) return BatterySleep::W_OTHER;' $U
# a USB wake not told apart: reported as a reset
mutate usb_wake_as_reset src/helpers/BatterySleepNrf52.h '  if (resetreas & RR_VBUS) return BatterySleep::W_EXTERNAL;' '  if (resetreas & RR_VBUS) return BatterySleep::W_OTHER;' $U
# a comparator wake treated as anything but a recheck in the boot guard
mutate comparator_wake_not_rechecked src/helpers/BatterySleep.h '    if (w != W_TIMER && w != W_COMPARATOR) {' '    if (w != W_TIMER) {' $U
# a rebound on the comparator not raising the next threshold: a cell that rebounds wakes the device in a loop
mutate comparator_rebound_no_bump src/helpers/BatterySleep.h '        if (w == W_COMPARATOR) {   // the comparator saw the cell above its threshold, the bursts did not: one rebound' '        if (false) {               // the comparator saw the cell above its threshold, the bursts did not: one rebound' $U
# a USB wake falling through to the reset path
mutate usb_wake_not_external src/helpers/BatterySleep.h '    if (w == W_EXTERNAL) { // power plugged in: the device runs from it, and the loop sees it' '    if (false) {           // power plugged in: the device runs from it, and the loop sees it' $U
# a refused sleep reported as timer-failed whatever stopped it: a comparator disagreement hidden
mutate refusal_reason_lost src/helpers/BatterySleep.h '    _why = why;
    _fail_why = why;' '    _why = "timer-failed";
    _fail_why = "timer-failed";' $U
# the T1000-E's external-power pin ignored: it would sleep on its charger and wait for a VBUS edge that never comes
mutate external_pin_ignored src/helpers/BatterySleep.h '  return (senses_usb && usb) || (senses_pin && pin);' '  return senses_usb && usb;' $U
# a reading the board does not sense trusted
mutate external_unsensed_trusted src/helpers/BatterySleep.h '  return (senses_usb && usb) || (senses_pin && pin);' '  return usb || pin;' $U
# the bench arm ignored by the controller: `battery test arm 1` would arm nothing
mutate bench_arm_ignored src/helpers/BatterySleep.h '    if (_bench_arm) c.enabled = 1;   // a bench build' '    if (false) c.enabled = 1;        // a bench build' $U
# the bench arm open to a paired BLE link: its cable-only flag dropped from the CLI table
# The cable gate for the bench lines on a Companion is the principal check before testLine (the Repeater takes them from
# its serial console only). The registry's F_CABLE_ONLY is a second layer: with it removed the paired link is still
# refused here, and signed or broker callers are refused by the destructive class (test_cli_run.py).
mutate bench_lines_not_cable_only examples/companion_radio/MyMesh.cpp '  if (Cli::principalOf(_cli_ctx) == Cli::P_CABLE && BatterySleep::testLine(command, reply, 150)) return true;' '  if (BatterySleep::testLine(command, reply, 150)) return true;' sim/tests/test_battery_sleep.py::test_the_bench_arm_is_refused_over_a_paired_link
# Not run here: the comparator-disagree refusal itself (armComparator in BatterySleepNrf52.cpp reads LPCOMP's RESULT
# register) runs only on nRF52 hardware, and only on a real disagreement between the comparator and the ADC: a bench
# offset puts the threshold above the real cell, so it cannot be staged there. What it feeds (the reason a refused sleep
# reports) is covered by refusal_reason_lost.
