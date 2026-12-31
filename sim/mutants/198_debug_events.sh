# --- The debug ring's BLE, provisioning, configuration, broker and update events (docs/contract/DEBUG.md section 5)
DEBUG_EV=sim/tests/test_debug_events.py
BLE_EV=src/helpers/BleEvents.cpp
MQTT_CTL=src/helpers/mqtt/MqttController.cpp
# a neighbour that keeps failing to pair must not push the ring's history out
mutate debug_ble_no_rate $BLE_EV "    if (!s.tokens) { s.skipped++; continue; }" "" $DEBUG_EV::test_a_neighbour_that_keeps_failing_to_pair_does_not_push_the_boot_out_of_the_ring
# what was left out is said
mutate debug_ble_skipped_not_said $BLE_EV "    if (s.skipped) { r.unum(\"skipped\", s.skipped); s.skipped = 0; }" "" unit:test_debug_ring
# a full queue drops the new note and never overwrites one the loop may be reading
mutate debug_ble_queue_overruns $BLE_EV ">= SLOTS) {" ">= 200) {" unit:test_debug_ring
# NimBLE's base tells a wrong PIN from a controller error with the same low byte
mutate debug_ble_nimble_base_ignored $BLE_EV "    case 0x400: case 0x500: return smWhy((uint8_t)status);" "    case 0x400: return smWhy((uint8_t)status);" unit:test_debug_ring
# a provisioning nobody vouches for must not reach the ring
mutate debug_provision_unvouched src/helpers/iface/DeployAuth.cpp "  if (!attempt) return st;" "" $DEBUG_EV::test_a_provisioning_nobody_vouches_for_is_no_attempt
# the key of a configuration write, never its value
mutate debug_config_value_shown src/helpers/iface/IfaceConfig.cpp '    Debug::Rec(Debug::E_CONFIG_WRITE).str("key", key).boolean("ok", ok);' '    cliValue(d, t + 1, *k, val, sizeof(val), &why); Debug::Rec(Debug::E_CONFIG_WRITE).str("key", val).boolean("ok", ok);' $DEBUG_EV::test_a_configuration_write_names_its_keys_and_never_a_value
# a refused login carries the broker's return code
mutate debug_mqtt_refusal_without_code $MQTT_CTL "connectFailed(now, MqttFail::Auth, j.code); return;" "connectFailed(now, MqttFail::Auth); return;" $DEBUG_EV::test_a_refused_login_then_a_session_and_its_loss
# a failed handshake carries the TLS library's code
mutate debug_tls_failure_without_code $MQTT_CTL "    if (r == MqttOpen::Tls) j.code = _net->tlsError();" "" $DEBUG_EV::test_the_tls_result_says_how_the_broker_was_verified
# an unauthenticated broker is never called verified
mutate debug_tls_unanchored_verified $MQTT_CTL '(j.has_anchor ? "verified" : "no-anchor")' '"verified"' $DEBUG_EV::test_an_unanchored_broker_is_not_called_verified
# the end of a session is told whoever ended it
mutate debug_mqtt_drop_only_on_failure $MQTT_CTL "  if (!_said_up || _core.state() == MqttState::Connected) return;" "  if (!_said_up || _core.state() == MqttState::Connected || !_drop_code) return;" $DEBUG_EV::test_a_session_the_device_ends_itself_says_left
# a failed lookup carries the resolver's code
mutate debug_dns_failure_without_code $MQTT_CTL "j.code = _net->dnsError(); " "" $DEBUG_EV::test_the_lookup_of_a_brokers_name_is_listed_between_the_connect_and_the_session
# an address is not looked up, and no lookup is told
mutate debug_dns_told_of_an_address $MQTT_CTL "  if (j.resolve) {   // the lookup" "  {   // the lookup" $DEBUG_EV::test_an_address_needs_no_lookup
# a lookup is told though its attempt was given up
mutate debug_dns_only_of_a_wanted_attempt $MQTT_CTL "  if (j.resolve) {   // the lookup" "  if (j.resolve && !_job_cancel) {   // the lookup" $DEBUG_EV::test_a_lookup_whose_attempt_was_given_up_is_still_listed
# a browse a minute with nothing new must not push the boot out of the ring
mutate debug_browse_every_one $MQTT_CTL "  if (s.valid && b.found == s.found" "  if (false && b.found == s.found" $DEBUG_EV::test_a_browse_is_listed_when_it_finds_something_else_than_the_last_one
# a browse that found something else is told
mutate debug_browse_only_the_first $MQTT_CTL "  if (s.valid && b.found == s.found && b.cand == s.cand && b.site == s.site && b.addr == s.addr && b.plain == s.plain) return;" "  if (s.valid) return;" $DEBUG_EV::test_a_browse_is_listed_when_it_finds_something_else_than_the_last_one
# an image that boots and is the installed one: applied; a rollback: failed
mutate debug_update_rollback_not_told src/helpers/updates/UpdService.cpp '  tellFailed(j, b == BACK_UNKNOWN ? "revert-unknown" : reason ? reason : "reverted");' "" $DEBUG_EV::test_an_image_the_bootloader_rolled_back_is_a_failed_update
mutate debug_update_failure_not_told src/helpers/updates/UpdService.cpp '  if (why) tellFailed(j, why + sizeof(KEY) - 1);' '' $DEBUG_EV::test_an_update_that_fails_says_why
# the ring is the stream's queue: an entry waits for room on the link rather than being lost there
mutate debug_stream_does_not_wait_for_room examples/companion_radio/MeconIface.cpp "    else if ((uint32_t)(now - _debug_room_at) < DEBUG_WAIT_MS) return;" "" sim/tests/test_debug_stream.py::test_an_enrolled_device_answers_only_a_signed_request_even_on_the_cable
