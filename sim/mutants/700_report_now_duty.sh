# report.now and the duty window (docs/contract/OPERATIONS.md, report.now): airtime is checked before the report is built; with
# no room the request is held on the device for at most NOW_HOLD_MS, unnumbered, then sent or dropped and counted.
SU=unit:test_standing
RN=sim/tests/test_lora_management.py
mutate now_ignores_airtime src/helpers/iface/StandingOps.cpp '  if (!_h.airtime_ok(_h.user)) {
    const uint32_t wait' '  if (false) {
    const uint32_t wait' $SU
mutate now_held_takes_a_seq src/helpers/iface/StandingOps.cpp '    _held = HeldNow();
    _held.active = true;' '    { uint32_t q; _h.send(_h.user, fields, has_to ? to : nullptr, slot, &q, nullptr, nullptr); }
    _held = HeldNow();
    _held.active = true;' $SU
mutate now_refused_takes_a_seq src/helpers/iface/StandingOps.cpp '    if (wait > NOW_HOLD_MS) { c.error = "duty"; return ST_BUSY; }' '    if (wait > NOW_HOLD_MS) { uint32_t q; _h.send(_h.user, fields, has_to ? to : nullptr, slot, &q, nullptr, nullptr); c.error = "duty"; return ST_BUSY; }' $SU
mutate now_never_expires src/helpers/iface/StandingOps.cpp '  if ((int32_t)(now - (_held.from_ms + NOW_HOLD_MS)) >= 0) {' '  if (false) {' $SU
mutate now_expiry_not_counted src/helpers/iface/StandingOps.cpp '    _held = HeldNow();
    _now_expired++;
    return false;' '    _held = HeldNow();
    return false;' $SU
mutate now_expiry_unsigned src/helpers/iface/StandingOps.cpp '  if ((int32_t)(now - (_held.from_ms + NOW_HOLD_MS)) >= 0) {' '  if ((uint32_t)(now - _held.from_ms) >= NOW_HOLD_MS) {' $SU
mutate now_held_without_bound src/helpers/iface/StandingOps.cpp '    if (wait > NOW_HOLD_MS) { c.error = "duty"; return ST_BUSY; }' '' $SU
mutate now_two_held src/helpers/iface/StandingOps.cpp '  if (_held.active) { c.error = "held"; return ST_BUSY; }' '' $SU
mutate now_held_not_sent src/helpers/iface/StandingOps.cpp '  if (tickHeld(now)) return;' '' $SU
mutate now_wait_unknown_console src/helpers/iface/ConsoleIface.cpp '  return s->_host.dispatcher->getDutyWaitMs(' '  return 0 * s->_host.dispatcher->getDutyWaitMs(' $RN::test_a_report_now_after_a_boot_is_held_for_airtime_unnumbered_and_sent_when_room_comes
mutate now_wait_unknown_companion examples/companion_radio/MeconIface.cpp '  return static_cast<MeconIface*>(user)->_mesh->getDutyWaitMs(' '  return 0 * static_cast<MeconIface*>(user)->_mesh->getDutyWaitMs(' $RN::test_a_report_now_after_a_boot_is_held_for_airtime_unnumbered_and_sent_when_room_comes
mutate now_wait_ignores_the_window src/Dispatcher.cpp '  if (duty.sum() + need_ms <= limit) return 0;' '  return 0;' $RN::test_a_report_now_after_a_boot_is_held_for_airtime_unnumbered_and_sent_when_room_comes
mutate now_expired_not_on_the_radio_stream src/helpers/iface/Streams.cpp '  if (counts.now_known) { w.key("report_now_expired"); w.unum(counts.report_now_expired); }' '' $RN::test_a_report_now_with_room_goes_at_once_with_its_seq
mutate now_destination_unchecked src/helpers/iface/StandingOps.cpp '  if (_h.can_send && !_h.can_send(_h.user, has_to ? to : nullptr, slot)) { c.error = "not-sent"; return ST_BUSY; }' '' $SU
