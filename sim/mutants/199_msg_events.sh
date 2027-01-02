# --- The debug ring's message events (docs/contract/DEBUG.md section 5, src/helpers/MsgEvents.h)
MSG_SIM=sim/tests/test_msg_events.py
MSG_EV=src/helpers/MsgEvents.cpp
DM_TEST=$MSG_SIM::test_a_direct_message_leaves_its_trace_on_both_ends
FWD_TEST=$MSG_SIM::test_a_channel_message_through_a_repeater_shows_the_forward_there
KEY_TEST=$MSG_SIM::test_a_message_no_key_here_opens_is_a_drop_that_says_so
# the hooks, each at its place
mutate msg_tx_not_told src/Dispatcher.cpp "      MsgEvents::sent(outbound);" "" $DM_TEST
mutate msg_rx_not_told src/Dispatcher.cpp "  heard.done(rx_outcome, rssi);" "" $DM_TEST
mutate msg_rx_without_signal src/Dispatcher.cpp "        processRecvPacket(pkt, obs_rssi);" "        processRecvPacket(pkt);" $DM_TEST
mutate msg_dm_here_not_told src/Mesh.cpp "        if (found) MsgEvents::here();" "" $DM_TEST
mutate msg_channel_here_not_told src/Mesh.cpp "            MsgEvents::here();" "" $FWD_TEST
mutate msg_ack_out_not_told src/helpers/BaseChatMesh.cpp "      getRNG()->random(&ack_hash[5], 1);  // make 6th byte random
      MsgEvents::ackSent();" "      getRNG()->random(&ack_hash[5], 1);  // make 6th byte random" $DM_TEST
mutate msg_ack_awaited_not_noted src/helpers/BaseChatMesh.cpp "  MsgEvents::expect(pkt, expected_ack);" "" $DM_TEST
mutate msg_ack_in_a_path_not_told src/helpers/BaseChatMesh.cpp "    MsgEvents::acked(ack_crc);
    if" "    if" $DM_TEST
mutate msg_ack_by_itself_not_told src/helpers/BaseChatMesh.cpp "  MsgEvents::acked(ack_crc);
  if" "  if" $DM_TEST
# a forward is told from this node's own message
mutate msg_forward_not_marked src/Dispatcher.cpp "    MsgEvents::passing(pkt);" "" $FWD_TEST
# what no key opens is a drop, not a reception
mutate msg_unopened_called_received $MSG_EV "  put(s.why ? Debug::E_MSG_DROP : Debug::E_MSG_RX, g_here, s);" "  put(Debug::E_MSG_RX, g_here, s);" $KEY_TEST
# radio traffic must not push the ring's history out, nor strangers' traffic this node's own
mutate msg_no_rate $MSG_EV "  if (b.used >= burst) { b.skipped++; return false; }" "" unit:test_msg_events
mutate msg_one_allowance_for_all $MSG_EV "  Bucket& b = g.bucket[own];" "  Bucket& b = g.bucket[0];" unit:test_msg_events
mutate msg_skipped_not_said $MSG_EV "  if (b.skipped) r.code((int32_t)b.skipped);" "" unit:test_msg_events
mutate msg_repeats_use_every_place $MSG_EV "(ev == Debug::E_MSG_DROP || ev == Debug::E_MSG_HOLD) && !own ? a.burst / 2 : a.burst" "a.burst" unit:test_msg_events
# only message packets leave an entry
mutate msg_every_packet_told $MSG_EV "  if (t != PAYLOAD_TYPE_TXT_MSG) return P_NONE;" "" unit:test_msg_events
# an acknowledgement counts once
mutate msg_ack_counted_twice $MSG_EV "    w.ack = 0;   // the same acknowledgement can arrive more than once" "" unit:test_msg_events
# a neighbour that empties the packet pool must not spend this node's own allowance
mutate msg_full_pool_charged_to_own src/Dispatcher.cpp "        MsgEvents::full(false);" "        MsgEvents::full(true);" $MSG_SIM::test_a_flood_that_empties_the_pool_leaves_room_for_what_the_node_builds_itself
mutate msg_full_pool_on_build_not_told src/Dispatcher.cpp "    MsgEvents::full(true);" "" $MSG_SIM::test_a_flood_that_empties_the_pool_leaves_room_for_what_the_node_builds_itself
# --- a packet that waits for airtime (Issue #216)
HOLD_TEST=$MSG_SIM::test_a_login_and_a_message_held_for_airtime_say_so_once_and_then_go_out
mutate msg_hold_not_told src/Dispatcher.cpp "        MsgEvents::held(outbound, wait);" "" $HOLD_TEST
mutate msg_wait_behind_a_hold_not_told src/Dispatcher.cpp "    MsgEvents::queued(packet, delay_millis);" "" $HOLD_TEST
mutate msg_hold_told_at_every_retry $MSG_EV "  pkt->_marks |= HELD;" "" unit:test_msg_events
mutate msg_hold_of_others_told $MSG_EV "  if (!pathOf(pkt) && (pkt->_marks & PASSES)) return;" "" unit:test_msg_events
mutate msg_hold_outlives_the_send $MSG_EV "  if (!why) g.hold_ms = 0;" "" unit:test_msg_events
mutate msg_hold_outlives_its_wait $MSG_EV "  if (since >= g.hold_ms) g.hold_ms = 0;" "" unit:test_msg_events
mutate msg_held_forwards_use_every_place $MSG_EV "(ev == Debug::E_MSG_DROP || ev == Debug::E_MSG_HOLD)" "ev == Debug::E_MSG_DROP" unit:test_msg_events
mutate msg_marks_kept_by_a_reused_packet src/Dispatcher.cpp "    pkt->_marks = 0;
  }" "  }" $MSG_SIM::test_a_packet_reused_after_a_forward_is_the_nodes_own_again
# a packet a bridge reads into a reused pool packet must not keep the marks of its last use
mutate msg_bridge_keeps_marks src/Packet.cpp "  _marks = 0;   // a pool packet read from a bridge must not keep the marks of what it held before" "" unit:test_msg_events
