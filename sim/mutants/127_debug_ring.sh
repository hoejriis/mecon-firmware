# --- The debug ring and who may read it (docs/contract/DEBUG.md): undo each rule and its tests must go red
DEBUG_OPS=src/helpers/iface/DebugOps.cpp
DEBUG_SIM=sim/tests/test_debug_stream.py
# section 1: on an enrolled device only a member's signature, the cable included
mutate debug_enrolled_unsigned_allowed $DEBUG_OPS "  if (enrolled) return Cli::reasonName(Cli::R_ENROLLED);" "" $DEBUG_SIM::test_an_enrolled_device_answers_only_a_signed_request_even_on_the_cable
# section 1: the link must carry the class by itself, whoever signed
mutate debug_link_not_checked $DEBUG_OPS "  if (!lv.allow) return Cli::reasonName(lv.reason);" "" $DEBUG_SIM::test_a_signed_request_over_a_default_pin_ble_link_is_refused
# section 1: with no Deployment, the cable only
mutate debug_unenrolled_any_fit_link $DEBUG_OPS "  if (!enrolled && Cli::principalOf(link) != Cli::P_CABLE) return Cli::reasonName(Cli::R_UNTRUSTED);" "" $DEBUG_SIM::test_a_device_in_no_deployment_answers_the_cable_only
# the stream table: a keyed stream is decided by the keyed rule, not the class alone
mutate debug_stream_not_keyed src/helpers/iface/Streams.cpp "  {\"debug\", 0, 0, 0, Cli::C_POSTURE, true}," "  {\"debug\", 0, 0, 0, Cli::C_POSTURE, false}," $DEBUG_SIM::test_an_enrolled_device_answers_only_a_signed_request_even_on_the_cable
# a signed sub.start of the debug stream needs the link's channel nonce, as logs does
mutate debug_stream_needs_no_nonce src/helpers/deployment/DepWrapper.cpp "\"inventory\", \"rf\", \"debug\" };" "\"inventory\", \"rf\" };" $DEBUG_SIM::test_an_enrolled_device_answers_only_a_signed_request_even_on_the_cable
# section 2: a drop carries the platform's raw reason
mutate debug_drop_without_code src/helpers/wifi/WifiController.cpp "r.code(_ev_reason).str" "r.str" $DEBUG_SIM::test_the_cable_gets_the_history_then_a_join_failure_with_its_raw_code
# section 3: the boot before is kept across a reset that leaves RAM alone, and only then
mutate debug_before_never_kept src/helpers/DebugRing.cpp "  if (keep_before && s.magic == MAGIC && s.written < 0x40000000u) {" "  if (false) {" unit:test_debug_ring
mutate debug_before_kept_after_power_on src/helpers/DebugRing.cpp "  if (keep_before && s.magic == MAGIC && s.written < 0x40000000u) {" "  if (s.magic == MAGIC && s.written < 0x40000000u) {" unit:test_debug_ring
mutate debug_half_written_slot_shown src/helpers/DebugRing.cpp "      if (valid(e) && e.seq == q) keep[n++] = e;" "      if (e.seq == q) keep[n++] = e;" unit:test_debug_ring
# AUTHORITY.md section 7.1: debug.list is sensitive, so a signed one needs the link's nonce
mutate debug_list_needs_no_nonce src/helpers/deployment/DepWrapper.cpp '  if (strcmp(op, "debug.list") == 0) return OPC_SENSITIVE;' '' $DEBUG_SIM::test_an_enrolled_device_answers_only_a_signed_request_even_on_the_cable
# section 3: only a reset known to leave RAM alone keeps the boot before (an allowlist, per platform)
mutate debug_before_kept_after_seq_mismatch src/helpers/DebugRing.cpp "      if (valid(e) && e.seq == q) keep[n++] = e;" "      if (valid(e)) keep[n++] = e;" unit:test_debug_ring
mutate debug_esp_reset_denylist src/helpers/DebugRing.h "inline bool espResetKeepsRam(int r) { return r == 3 || r == 4 || r == 5 || r == 6 || r == 7; }" "inline bool espResetKeepsRam(int r) { return r != 0 && r != 1 && r != 9; }" unit:test_debug_ring
mutate debug_nrf_reset_any_bit src/helpers/DebugRing.h "inline bool nrfResetKeepsRam(uint32_t resetreas) { return resetreas != 0 && (resetreas & ~NRF_KEEPS_RAM) == 0; }" "inline bool nrfResetKeepsRam(uint32_t resetreas) { return resetreas != 0; }" unit:test_debug_ring
mutate debug_code_cut src/helpers/DebugRing.cpp "  char ts[12], code[24];" "  char ts[12], code[14];" unit:test_debug_ring
# ESP-IDF 5's reset reasons have names (a cable reset is 11)
mutate debug_cable_reset_unnamed src/helpers/EspResetName.h "    case 11: return \"USB peripheral reset\";
" "" unit:test_debug_ring
