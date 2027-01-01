# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# rf.request on the Repeater (#800): a signed caller only, point to point, never to itself; the reply opened and put on rf.
CI=src/helpers/iface/ConsoleIface.cpp
CH=src/helpers/iface/ConsoleIface.h
RM=examples/simple_repeater/MyMesh.cpp
RT=sim/tests/test_rf_relay.py
mutate rf_relay_unsigned_caller $CI '  if (!signed_caller) { c.error = "signature-required"; return ST_REFUSED; }' '' $RT::test_a_standalone_repeater_does_not_relay
mutate rf_relay_slot_taken $CI '  if (jsonFind(d, c.req->args, "slot") >= 0) { c.error = "unsupported"; return ST_INVALID; }   // point to point only' '' $RT::test_a_channel_and_the_relay_itself_are_refused
mutate rf_relay_to_itself $CI '  if (memcmp(to, _host.node_key, 32) == 0) { c.error = "self"; return ST_INVALID; }' '' $RT::test_a_channel_and_the_relay_itself_are_refused
mutate rf_relay_not_listed src/helpers/iface/SharedOps.h '{"rf.request", opRfRequest, PRIV_WRITE, false, OFFER_IF_RF}' '{"rf.request", opRfRequest, PRIV_WRITE, false, OFFER_NEVER}' "$RT::test_only_the_repeater_offers_the_relay[repeater]"
mutate rf_relay_listed_on_every_server $CI 'case OFFER_IF_RF: return rfBuilt();' 'case OFFER_IF_RF: return true;' "$RT::test_only_the_repeater_offers_the_relay[room_server]"
mutate rf_relay_no_rf_stream $CH '           (_rf_send ? (1u << SID_RF) : 0);' '           0;' $RT::test_a_repeater_relays_a_signed_request_and_brings_the_signed_reply_back
mutate rf_relay_peer_not_searched $RM '  if (_rf_peer && mesh::Identity(_rf_peer_key).isHashMatch(hash)) matching_peer_indexes[n++] = RF_PEER;' '' $RT::test_a_repeater_relays_a_signed_request_and_brings_the_signed_reply_back
mutate rf_relay_reply_dropped $RM '  if (_rf_reply) _rf_reply(_rf_reply_user, key, data, len);' '' $RT::test_a_repeater_whose_network_is_down_is_rebooted_through_a_relay
# Admission by airtime (#822): the whole message against the duty window before anything is queued, on both roles.
CM=examples/companion_radio/MeconIface.cpp
mutate rf_relay_repeater_no_duty_admission $CI '    const RfAdmit a = rfAdmit(_duty_wait(_duty_user, rfRequestPacketBytes(), rfFrameCount(strlen(msg))), &wait_s);' '    const RfAdmit a = RF_FITS; (void)wait_s;' $RT::test_a_relay_with_a_full_duty_window_answers_busy_and_sends_nothing_then_carries_the_same_request
mutate rf_relay_companion_no_duty_admission $CM '    const RfAdmit a = rfAdmit(dutyWaitFor(rfRequestPacketBytes(), rfFrameCount(strlen(msg))), &wait_s);' '    const RfAdmit a = RF_FITS; (void)wait_s;' sim/tests/test_lora_management.py::test_a_companion_relay_with_a_full_duty_window_answers_busy_and_queues_nothing_then_carries_the_request
mutate rf_relay_duty_wait_not_answered $CI '      c.wait_s = wait_s;' '' $RT::test_a_relay_with_a_full_duty_window_answers_busy_and_sends_nothing_then_carries_the_same_request
