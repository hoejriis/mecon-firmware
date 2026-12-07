# Discovery handling (Issue #683, docs/MQTT.md "Broker selection"): only a LAN address is a candidate, a session outlives
# its responder vanishing from a browse, and a refused candidate keeps its cool-down while it is away (bounded).
# MQ_CORE, MQ_CTRL and MQ_SIM are set in 060_mqtt.sh.
mutate mqtt_discovery_any_address $MQ_CORE '    if (!lanAddress(addr)) {' '    if (false) {' unit:test_mqtt_core
mutate mqtt_discovery_any_address_sim $MQ_CORE '    if (!lanAddress(addr)) {' '    if (false) {' $MQ_SIM::test_a_responder_off_the_lan_is_ignored_with_a_reason
mutate mqtt_discovery_172_whole_slash_8 $MQ_CORE '(addr >> 20) == 0xAC1' '(addr >> 24) == 0xAC' unit:test_mqtt_core
mutate mqtt_discovery_loopback_everywhere $MQ_CORE 'privateAddress(addr) || (_loopback_lan && (addr >> 24) == 127)' 'privateAddress(addr) || (addr >> 24) == 127' unit:test_mqtt_core
mutate mqtt_discovery_sim_loopback_not_passed $MQ_CTRL '  _core.setLoopbackLan(_net->loopbackLan());
' '' $MQ_SIM::test_discovery_accepts_a_matching_site_id_with_a_matching_certificate
mutate mqtt_vanished_responder_ends_the_session $MQ_CORE '      if (in_use) continue;' '      if (in_use) { _p[_cur].fail = MqttFail::Lost; _pending_disconnect = true; _state = MqttState::Idle; _cur = _cur_cand = NONE; continue; }' unit:test_mqtt_core
mutate mqtt_vanished_responder_ends_the_session_sim $MQ_CORE '      if (in_use) continue;' '      if (in_use) { _p[_cur].fail = MqttFail::Lost; _pending_disconnect = true; _state = MqttState::Idle; _cur = _cur_cand = NONE; continue; }' $MQ_SIM::test_a_discovery_session_outlives_its_responder_vanishing_from_a_browse
mutate mqtt_vanished_responder_still_a_candidate $MQ_CORE '      c.vis = false;   // missing from this browse: no longer a candidate for a new connect' '' unit:test_mqtt_core
mutate mqtt_refused_candidate_forgotten_when_away $MQ_CORE '      if (c.fails > 0 && !reached(now, c.cool_until + _t.cand_memory_ms)) continue;' '' unit:test_mqtt_core
mutate mqtt_refused_candidate_remembered_forever $MQ_CORE 'c.fails > 0 && !reached(now, c.cool_until + _t.cand_memory_ms)' 'c.fails > 0' unit:test_mqtt_core
mutate mqtt_remembered_refusal_keeps_its_slot $MQ_CORE '    if (!_c[k].seen_now) return k;' '' unit:test_mqtt_core
