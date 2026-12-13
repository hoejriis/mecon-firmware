# packet.transmit: a duty hold after queueing is reported to its job, and an expired job's packet leaves the queue (#831)
T=sim/tests/test_packet_transmit.py
mutate raw_hold_not_reported examples/simple_repeater/MyMesh.cpp '  if (_raw_held) _raw_held(_raw_held_user, packet, wait_ms);' '' "$T::test_a_packet_held_past_its_deadline_is_taken_out_at_once_and_never_goes_on_air"
mutate raw_hold_not_recorded src/helpers/iface/ConsoleIface.cpp '  _raw_p.held = true;' '' "$T::test_a_packet_held_past_its_deadline_is_taken_out_at_once_and_never_goes_on_air"
mutate raw_expired_packet_left_queued src/helpers/iface/ConsoleIface.cpp '    if ((late || held_past) && _raw.cancel && _raw.cancel(_raw.user, _raw_p.hash)) { rawFinish(JOB_FAILED, "expired"); return; }' '    if (late || held_past) { rawFinish(JOB_FAILED, "expired"); return; }' "$T::test_a_packet_held_past_its_deadline_is_taken_out_at_once_and_never_goes_on_air"
