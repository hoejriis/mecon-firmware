# Node discovery on an enrolled Companion (src/helpers/cli/CliPolicy.h, examples/companion_radio/MyMesh.cpp): only the request
# type, only the cable and a paired phone, only in Normal, only with an intact record, and at most one per 10 seconds
P=src/helpers/cli/CliPolicy.h
D=sim/tests/test_companion_discovery.py
mutate discovery_any_control_type $P 'inline bool isDiscoveryRequest(uint8_t ctl_type) { return (ctl_type & 0xF0) == CTL_NODE_DISCOVER_REQ; }' 'inline bool isDiscoveryRequest(uint8_t ctl_type) { (void)ctl_type; return true; }' $D::test_other_control_types_stay_refused_once_enrolled
mutate discovery_any_transport $P '  return p == P_CABLE || p == P_PAIRED;' '  (void)p; return true;' $D::test_a_default_pin_phone_is_refused
mutate discovery_open_in_hardened $P '  if (!isDiscoveryRequest(ctl_type) || c.posture != 0 || !record_intact) return false;' '  if (!isDiscoveryRequest(ctl_type) || !record_intact) return false;' $D::test_hardened_keeps_discovery_refused
mutate discovery_not_spaced examples/companion_radio/MyMesh.cpp '      if (!_discovery_spacing.take(millis())) {' '      if (false) {' $D::test_the_cable_discovers_and_requests_are_spaced_ten_seconds_apart
mutate discovery_spaced_without_record examples/companion_radio/MyMesh.cpp '    if (frame == Cli::FR_APP_WRITE && fctx.enrolled && cmd_frame[0] == CMD_SEND_CONTROL_DATA && len >= 2 &&' '    if (frame == Cli::FR_APP_WRITE && cmd_frame[0] == CMD_SEND_CONTROL_DATA && len >= 2 &&' $D::test_the_cable_discovers_and_requests_are_spaced_ten_seconds_apart
mutate discovery_first_request_spaced $P '    if (sent && (uint32_t)(now_ms - last_ms) < MIN_MS) return false;' '    if ((uint32_t)(now_ms - last_ms) < MIN_MS) return false;' unit:test_cli_engine
mutate discovery_unit_any_transport $P '  return p == P_CABLE || p == P_PAIRED;' '  return p != P_UNTRUSTED;' unit:test_cli_engine
mutate discovery_open_with_corrupt_record examples/companion_radio/MyMesh.cpp 'Cli::discoveryOpen(fctx, cmd_frame[1], _iface.authState().state() == Dep::LS_OK)) {' 'Cli::discoveryOpen(fctx, cmd_frame[1], true)) {' $D::test_a_corrupt_record_keeps_discovery_refused
mutate discovery_unit_corrupt_ignored $P '  if (!isDiscoveryRequest(ctl_type) || c.posture != 0 || !record_intact) return false;' '  if (!isDiscoveryRequest(ctl_type) || c.posture != 0) return false;' unit:test_cli_engine
