# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# --- the Deployment authority layer (docs/contract/AUTHORITY.md): undo each rule and its tests must go red
DA=sim/tests/test_deployment_authority.py
mutate deploy_failed_mark_write_still_runs src/helpers/iface/DeployAuth.cpp '    if (Dep::markAccepted(&wm, v.job_id) && !persistMarks()) {' '    if (Dep::markAccepted(&wm, v.job_id) && (persistMarks(), false)) {' $DA::test_a_mark_that_cannot_be_written_runs_nothing_and_is_not_consumed
mutate deploy_channel_nonce_not_compared src/helpers/deployment/DepWrapper.cpp 'strcmp(nonce, link_nonce) != 0)' 'false)' $DA::test_a_sensitive_operation_needs_this_links_nonce_once
mutate deploy_channel_nonce_reusable src/helpers/iface/DeployAuth.cpp '  if (v.cls == Dep::OPC_SENSITIVE || v.cls == Dep::OPC_NONCE) issueNonce(nonce_slot);   // used once' '' $DA::test_a_sensitive_operation_needs_this_links_nonce_once
mutate deploy_rf_stream_without_nonce src/helpers/deployment/DepWrapper.cpp '"inventory", "rf", "debug" };' '"inventory", "debug" };' sim/tests/test_private_streams.py::test_the_rf_stream_needs_the_links_nonce_like_every_private_stream
mutate deploy_mqtt_provisions_unsigned src/helpers/iface/DeployAuth.cpp '  if (!has && !_signed && !present) { c.error = "unauthenticated"; return ST_REFUSED; }' '' $DA::test_mqtt_never_provisions_unsigned_and_never_writes_unsigned_after
mutate deploy_duplicate_runs_again src/helpers/iface/DeployAuth.cpp '    if (rv == Dep::RV_DUPLICATE) {' '    if (false) {' $DA::test_a_resend_at_the_mark_is_answered_and_not_run_again
mutate deploy_replay_runs src/helpers/iface/DeployAuth.cpp '    if (rv == Dep::RV_TOO_OLD) {' '    if (false) {' $DA::test_an_older_job_id_is_a_replay_and_a_newer_one_runs
mutate deploy_unsigned_write_after_enrolment src/helpers/iface/DeployAuth.cpp '  if (_dep_ls != Dep::LS_ABSENT && !_signed && !plain_read &&' '  if (false && !_signed && !plain_read &&' $DA::test_unsigned_writes_are_refused_once_enrolled_but_reads_work
mutate deploy_signed_principal_may_erase src/helpers/cli/CliPolicy.h '    /* signed         N */ { CLI_ROW(ALLOW,           ALLOW,           NOT_PERMITTED,   ALLOW,           NOT_PERMITTED,   ALLOW, ALLOW, ALLOW),' '    /* signed         N */ { CLI_ROW(ALLOW,           ALLOW,           NOT_PERMITTED,   ALLOW,           ALLOW,           ALLOW, ALLOW, ALLOW),' unit:test_cli_engine
mutate deploy_signed_context_follows_the_signature_not_the_transport src/helpers/cli/CliPolicy.h '  if (c.remote != wire_remote) return P_UNTRUSTED;   // a local-looking remote caller, or the reverse: fail closed' '' unit:test_cli_engine
# --- the second slice (AUTHORITY.md sections 4, 9, 11): the provisioned marker, deployment.reset, the recovery paths
mutate deploy_marker_ignored_at_load src/helpers/iface/DeployAuth.cpp '    // No copy of the record, but the provisioned marker says there was one: corrupt, never absent (section 4).
    _dep_ls = Dep::withMarker(Dep::LS_ABSENT, Dep::markerRead());' '    _dep_ls = Dep::LS_ABSENT;' $DA::test_the_provisioned_marker_makes_lost_files_corrupt_not_absent
mutate deploy_marker_not_written_at_first_provisioning src/helpers/iface/DeployAuth.cpp '    if (!has && !Dep::markerSet()) { c.error = "storage"; st = ST_BUSY; goto done; }' '' $DA::test_the_provisioned_marker_makes_lost_files_corrupt_not_absent
mutate deploy_unsupported_marker_still_provisions src/helpers/iface/DeployAuth.cpp '  if (!has && Dep::markerRead() == Dep::MK_UNSUPPORTED) { c.error = "unsupported"; return ST_REFUSED; }' '' $DA::test_a_platform_with_no_marker_store_never_provisions_unsigned
mutate deploy_reset_unsigned_on_a_healthy_record src/helpers/iface/DeployAuth.cpp '    if (!_signed) { if (_dep) _dep->auth_rejections++; c.error = "unauthenticated"; return ST_REFUSED; }' '' $DA::test_an_unsigned_reset_of_a_healthy_record_is_refused_even_over_the_cable
mutate deploy_reset_over_a_broker src/helpers/iface/DeployAuth.cpp '    if (!usb) { _dep->auth_rejections++; c.error = "usb_only"; return ST_REFUSED; }' '' $DA::test_reset_and_unsigned_cli_writes_are_refused_over_mqtt
mutate deploy_reset_leaves_the_marker src/helpers/iface/DeployAuth.cpp 'st->removeBoth(marks_slot, Dep::SF_MARKS) && Dep::markerClear();' 'st->removeBoth(marks_slot, Dep::SF_MARKS);' $DA::test_a_signed_reset_over_usb_unenrols_and_keeps_the_rest
mutate deploy_reset_in_hardened src/helpers/iface/DeployAuth.cpp '  if (Posture::isHardened(cx.posture) && !(corrupt && Cli::unlockManagement(cx))) {' '  if (false) {' $DA::test_reset_needs_normal_posture_and_a_corrupt_record_in_hardened_needs_the_local_unlock
mutate deploy_ble_factory_reset_when_enrolled examples/companion_radio/MyMesh.cpp '    fctx.enrolled = _iface.enrolled();' '' $DA::test_a_ble_factory_reset_is_refused_once_enrolled_and_audited
mutate deploy_rebuild_without_reading_the_record examples/companion_radio/MyMesh.cpp '      MeconIface::RecordSnapshot* snap = _iface.snapshotRecord();
      if (!snap) {' '      MeconIface::RecordSnapshot* snap = _iface.snapshotRecord();
      if (false) {' $DA::test_a_rescue_rebuild_that_cannot_read_the_record_refuses_and_changes_nothing
mutate deploy_cli_gate_not_told_the_device_is_enrolled examples/companion_radio/MyMesh.cpp '    ctx.enrolled = _iface.enrolled();   // the one place that gates a command line: every adapter and the rescue console' '    ctx.enrolled = false;' $DA::test_an_unsigned_cli_write_over_the_usb_frame_is_refused_once_enrolled_but_a_read_works
mutate deploy_enrolled_rule_dropped_from_the_table src/helpers/cli/CliPolicy.h '  if (r == R_ALLOW && c.enrolled && p != P_SIGNED && cls != C_READ && !(cls == C_REBOOT && !c.remote && p != P_NETCON_ADMIN) &&' '  if (false && c.enrolled && p != P_SIGNED && cls != C_READ && !(cls == C_REBOOT && !c.remote && p != P_NETCON_ADMIN) &&' unit:test_cli_engine
mutate deploy_enrolled_rule_takes_the_cables_destructive_class src/helpers/cli/CliPolicy.h '      !(p == P_CABLE && cls == C_DESTRUCTIVE) && !unlock_posture)' '      false)' unit:test_cli_engine
mutate deploy_marker_alone_reads_as_absent src/helpers/deployment/DepMarker.h 'return (ls == LS_ABSENT && m == MK_PRESENT) ? LS_CORRUPT : ls;' 'return ls;' unit:test_dep_state
mutate deploy_remote_reboot_unsigned_when_enrolled src/helpers/cli/CliPolicy.h ' && !(cls == C_REBOOT && !c.remote && p != P_NETCON_ADMIN) &&' ' && !(cls == C_REBOOT) &&' unit:test_cli_engine
mutate enrolled_ethernet_console_reboots src/helpers/cli/CliPolicy.h ' && !c.remote && p != P_NETCON_ADMIN) &&' ' && !c.remote) &&' unit:test_cli_engine
mutate deploy_frames_not_told_enrolled examples/companion_radio/MyMesh.cpp '    fctx.enrolled = _iface.enrolled();' '    (void)0;' sim/tests/test_deployment_authority.py::test_a_signed_config_apply_runs_and_a_resend_runs_nothing

# ---- the authority layer on the Repeater and Room server console
DS=sim/tests/test_deployment_authority_server.py
mutate server_enrolled_flag_not_published src/helpers/iface/DeployAuth.cpp '  Cli::serverCaller().enrolled = _dep_ls != Dep::LS_ABSENT;' '  Cli::serverCaller().enrolled = false;' $DS::test_unsigned_writes_are_refused_once_enrolled_over_the_console
mutate server_contexts_ignore_the_enrolled_flag src/helpers/cli/CliCaller.h '  c.enrolled = s.enrolled;' '  c.enrolled = false;' unit:test_cli_engine
mutate server_remote_admin_not_told_enrolled src/helpers/cli/CliCaller.h '  c.enrolled = s.enrolled;' '  c.enrolled = s.enrolled && !c.remote;' $DS::test_lora_remote_admin_keeps_reads_only_once_enrolled
mutate server_signed_line_not_the_signed_principal src/helpers/iface/DeployAuth.cpp '  if (_env.publish_caller) Cli::serverCaller().signed_line = true;' '' $DS::test_a_signed_config_apply_runs_once_and_its_duplicate_and_replay_run_nothing
mutate server_signed_promotion_for_any_caller src/helpers/cli/CliCaller.h '  if (s.signed_line && console) c.auth = A_SIGNED;' '  if (s.signed_line) c.auth = A_SIGNED;' unit:test_cli_engine
mutate server_console_ignores_signed_wrappers src/helpers/iface/ConsoleIface.cpp '        if (DeployAuth::isWrapper(_line, _len))' '        if (false)' $DS::test_a_signed_config_apply_runs_once_and_its_duplicate_and_replay_run_nothing
mutate server_console_unsigned_write_allowed_once_enrolled src/helpers/iface/ConsoleIface.cpp '    case DeployAuth::PRE_DENY: return false;' '    case DeployAuth::PRE_DENY: return true;' $DS::test_unsigned_writes_are_refused_once_enrolled_over_the_console
mutate server_console_has_no_deployment_reset src/helpers/iface/ConsoleIface.cpp '  {"deployment.reset", opDeployReset, PRIV_WRITE, true},' '  {"deployment.resetx", opDeployReset, PRIV_WRITE, true},' $DS::test_a_signed_reset_over_the_console_unenrols_and_keeps_the_rest
mutate server_hello_hides_the_channel_nonce src/helpers/iface/ConsoleIface.cpp '  if (nonce && nonce[0]) { w.key("channel_nonce"); w.str(nonce); }' '' $DS::test_first_provisioning_over_the_console_and_the_read_back
mutate server_status_omits_the_deployment src/helpers/iface/ConsoleIface.cpp '  m->auth().writeStatus(w, hardened);' '' $DS::test_first_provisioning_over_the_console_and_the_read_back
mutate server_console_issues_no_nonce src/helpers/iface/ConsoleIface.cpp '        if (!_nonce[0]) DeployAuth::issueNonce(_nonce);   // issued when the link'"'"'s first request arrives' '' $DS::test_a_sensitive_operation_needs_the_consoles_nonce_once
mutate server_console_is_not_the_cable src/helpers/iface/ConsoleIface.cpp '        const Cli::Context cable(Cli::T_USB, Cli::A_CABLE, _host.posture(_host.user));' '        const Cli::Context cable(Cli::T_TCP, Cli::A_NONE, _host.posture(_host.user));' $DS::test_first_provisioning_over_the_console_and_the_read_back
mutate server_repeater_erase_keeps_the_marker examples/simple_repeater/MyMesh.cpp '  if (ok) Cli::serverFormatted();' '' $DS::test_erase_works_from_the_cable_once_enrolled_and_clears_the_marker
mutate server_room_erase_keeps_the_marker examples/simple_room_server/MyMesh.cpp '  if (ok) Cli::serverFormatted();' '' $DS::test_erase_works_from_the_cable_once_enrolled_and_clears_the_marker
mutate server_record_store_not_given examples/simple_room_server/main.cpp '                                       &dep_store, ifaceClock, &the_mesh.self_id, &job_store, &snap_store,' '                                       nullptr, ifaceClock, &the_mesh.self_id, &job_store, &snap_store,' $DS::test_first_provisioning_over_the_console_and_the_read_back
mutate server_format_hook_not_registered src/helpers/iface/DeployAuth.cpp '    Cli::serverCaller().on_format_user = this;' '    Cli::serverCaller().on_format_user = nullptr;' $DS::test_erase_works_from_the_cable_once_enrolled_and_clears_the_marker

# Local unlock (AUTHORITY.md sections 9 and 10): the handshake on the cable, what it opens, and the secret's confinement
mutate unlock_wrong_response_accepted src/helpers/iface/DeployAuth.cpp '  if (parsed && fresh && match) {' '  if (parsed && fresh) {' $DA::test_a_challenge_answers_one_attempt_only
mutate unlock_wrong_response_accepted_server src/helpers/iface/DeployAuth.cpp '  if (parsed && fresh && match) {' '  if (parsed && fresh) {' $DS::test_in_hardened_the_console_unlock_resets_a_corrupt_record_and_opens_nothing_else
mutate unlock_lockout_dropped src/helpers/iface/DeployAuth.cpp '  if (++_fails >= MAX_FAILURES) { _locked = true; _locked_ms = millis(); }' '  ++_fails;' $DA::test_a_wrong_answer_is_refused_and_counted_and_the_sixth_attempt_meets_the_lockout
mutate unlock_challenge_reusable src/helpers/iface/DeployAuth.cpp '  memset(l.challenge, 0, sizeof(l.challenge)); l.have_challenge = false;' '' $DA::test_a_challenge_answers_one_attempt_only
mutate unlock_allowed_over_mqtt src/helpers/iface/DeployAuth.cpp '  if (!cable) return "usb_only";' '  if (false) return "usb_only";' $DA::test_the_handshake_is_refused_over_mqtt_and_to_a_signed_request
mutate unlock_hardened_reset_without_unlock src/helpers/iface/DeployAuth.cpp '  if (Posture::isHardened(cx.posture) && !(corrupt && Cli::unlockManagement(cx))) {' '  if (Posture::isHardened(cx.posture) && !corrupt) {' $DA::test_in_hardened_the_unlock_opens_reads_and_the_reset_of_a_corrupt_record_and_nothing_else
mutate unlock_secret_leaked_in_deployment_get src/helpers/iface/DeployAuth.cpp '  w.key("fallback"); w.boolean(s.other_damaged);' '  { char sx[2 * Dep::UNLOCK_LEN + 1]; hexTo(sx, rec.unlock_secret, Dep::UNLOCK_LEN); w.key("unlock"); w.str(sx); }
  w.key("fallback"); w.boolean(s.other_damaged);' $DA::test_the_secret_appears_in_no_reply_status_log_or_file_as_text
mutate unlock_survives_a_new_secret src/helpers/iface/DeployAuth.cpp '  if (!l || !l->unlocked || _dep_ls == Dep::LS_ABSENT || l->unlocked_epoch != _secret_epoch) return false;' '  if (!l || !l->unlocked || _dep_ls == Dep::LS_ABSENT) return false;' $DA::test_a_signed_set_unlock_replaces_the_secret_and_ends_every_older_unlock
mutate unlock_never_lapses src/helpers/iface/DeployAuth.cpp '  return (uint32_t)(millis() - l->unlocked_ms) < UNLOCK_MS;' '  return true;' $DA::test_an_unlock_lapses_after_five_minutes
mutate unlock_challenge_never_expires src/helpers/iface/DeployAuth.cpp '                     (uint32_t)(millis() - l.challenge_ms) < CHALLENGE_MS;' '                     true;' $DA::test_an_expired_challenge_is_refused
mutate unlock_survives_a_new_session examples/companion_radio/MeconDeploy.cpp '  if (l) l->unlock.clear();' '' $DA::test_a_challenge_and_the_right_answer_unlock_the_cable_in_normal_and_it_opens_only_the_posture
mutate unlock_cli_flag_not_stamped examples/companion_radio/MyMesh.cpp '      ctx.unlocked = ctx.transport == Cli::T_USB && ctx.auth == Cli::A_CABLE && _iface.unlockedFor(_cmd_src);   // section 10' '      (void)0;' $DA::test_a_challenge_and_the_right_answer_unlock_the_cable_in_normal_and_it_opens_only_the_posture
mutate unlock_server_cli_flag_not_published src/helpers/iface/ConsoleIface.cpp '    Cli::serverCaller().unlocked = consoleUnlocked;   // the console lines of the stock CLI see the unlock too' '' $DS::test_the_console_unlock_opens_the_posture_in_normal_and_nothing_else
mutate unlock_policy_opens_hardened_posture src/helpers/cli/CliPolicy.h '  const bool unlock_posture = unlockManagement(c) && cls == C_POSTURE && c.posture == 0 && !(flags & F_NO_UNLOCK);' '  const bool unlock_posture = unlockManagement(c) && cls == C_POSTURE;' unit:test_cli_engine
mutate unlock_policy_opens_writes src/helpers/cli/CliPolicy.h '  const bool unlock_posture = unlockManagement(c) && cls == C_POSTURE && c.posture == 0 && !(flags & F_NO_UNLOCK);' '  const bool unlock_posture = unlockManagement(c) && c.posture == 0;' unit:test_cli_engine
mutate unlock_policy_honoured_for_any_principal src/helpers/cli/CliPolicy.h 'inline bool unlockManagement(const Context& c) { return c.unlocked && principalOf(c) == P_CABLE; }' 'inline bool unlockManagement(const Context& c) { return c.unlocked; }' unit:test_cli_engine
mutate unlock_hmac_ignores_the_message src/helpers/deployment/DepHmac.cpp '  update(&c, msg, msg_len);' '' unit:test_dep_hmac
mutate unlock_compare_checks_one_byte src/helpers/deployment/DepHmac.cpp '  for (size_t i = 0; i < n; i++) diff |= (uint8_t)(a[i] ^ b[i]);' '  for (size_t i = 0; i < 1 && i < n; i++) diff |= (uint8_t)(a[i] ^ b[i]);' unit:test_dep_hmac
mutate unlock_set_unlock_not_sensitive src/helpers/deployment/DepWrapper.cpp ' || strcmp(op, "deployment.set_unlock") == 0 || strcmp(op, "deployment.continuity.put") == 0 ||
      strcmp(op, "identity.rotate") == 0)' ' || strcmp(op, "deployment.continuity.put") == 0 ||
      strcmp(op, "identity.rotate") == 0)' unit:test_dep_wrapper

mutate unlock_salvage_takes_the_older_frame src/helpers/deployment/DepState.cpp '      if (s->has_salvage && gen <= best) continue;' '' unit:test_dep_state

# --- second review (H1): the rescue console's file commands
mutate rescue_files_not_locked examples/companion_radio/MyMesh.cpp '    if (file_cmd && rescueFilesLocked()) {' '    if (false) {' sim/tests/test_deployment_authority.py::test_the_rescue_file_commands_are_refused_while_a_record_exists_healthy_or_corrupt
mutate rescue_files_open_in_hardened examples/companion_radio/MyMesh.cpp '  return _prefs.posture != Posture::NORMAL;
}' '  return false;
}' sim/tests/test_deployment_authority.py::test_the_rescue_file_commands_are_refused_in_hardened_with_no_record_and_work_in_normal_standalone

# --- second review (M1): an unsigned first provisioning is the cable's alone
mutate provision_unsigned_over_ble src/helpers/iface/DeployAuth.cpp '  const bool present = cx.transport == Cli::T_USB && cx.auth == Cli::A_CABLE;' '  const bool present = (cx.transport == Cli::T_USB && cx.auth == Cli::A_CABLE) || (cx.transport == Cli::T_BLE && cx.auth == Cli::A_PAIRED_PIN);' sim/tests/test_deployment_authority.py::test_an_unsigned_first_provisioning_over_ble_is_refused_whatever_the_pin_and_the_cable_still_works

# --- second review (M2): signed lowering, and Hardened only with a local unlock secret in the record
mutate posture_signed_may_not_lower src/helpers/cli/CliPolicy.h '(flags & F_CABLE_ONLY) && p != P_CABLE && p != P_SIGNED) r = R_NOT_PERMITTED;' '(flags & F_CABLE_ONLY) && p != P_CABLE) r = R_NOT_PERMITTED;' unit:test_cli_engine
mutate posture_hardened_without_secret_allowed src/helpers/cli/CliPolicy.h '  if (r == R_ALLOW && (flags & F_RAISES) && c.enrolled && !c.has_unlock_secret) r = R_NO_UNLOCK_SECRET;' '' unit:test_cli_engine
mutate posture_raise_not_flagged src/helpers/cli/CliRegistry.h 'r.flags = strcmp(arg, "hardened") != 0 ? F_CABLE_ONLY : F_RAISES;' 'r.flags = strcmp(arg, "hardened") != 0 ? F_CABLE_ONLY : 0;' unit:test_cli_engine
mutate posture_companion_secret_not_told examples/companion_radio/MyMesh.cpp 'the rescue console
    ctx.has_unlock_secret = _iface.hasUnlockSecret();' 'the rescue console' sim/tests/test_deployment_authority.py::test_an_unlocked_cable_may_enter_hardened_because_the_record_holds_the_secret_and_without_one_nobody_unsigned_may
mutate posture_server_secret_not_told src/helpers/cli/CliCaller.h '  c.has_unlock_secret = s.has_secret && s.has_secret(s.has_secret_user);' '  c.has_unlock_secret = false;' sim/tests/test_deployment_authority_server.py::test_an_unlocked_console_may_enter_hardened_because_the_record_holds_the_secret

# --- second review (L1): a damaged marks copy blocks every member
mutate marks_fallback_not_detected src/helpers/deployment/DepRecord.cpp '  if (out->state == LS_OK) out->other_damaged = c[1 - out->slot]->data && !intact[1 - out->slot];' '' unit:test_dep_state
mutate marks_fallback_trusted src/helpers/deployment/DepState.cpp 'reconcileMarks(distrust ? nullptr : &lm.marks, s->set, &s->marks);' 'reconcileMarks(s->marks_lost ? nullptr : &lm.marks, s->set, &s->marks);' sim/tests/test_deployment_authority.py::test_a_damaged_marks_copy_blocks_every_member_so_a_captured_request_cannot_run_again
mutate marks_fallback_not_reported src/helpers/iface/DeployAuth.cpp '  w.key("marks_fallback"); w.boolean(s.marks_fallback);' '  w.key("marks_fallback"); w.boolean(false);' sim/tests/test_deployment_authority.py::test_a_damaged_marks_copy_blocks_every_member_so_a_captured_request_cannot_run_again

# --- second review (L2): the stock-array rescue rebuild puts the marker back right after the format
mutate rescue_rebuild_marker_late examples/companion_radio/MyMesh.cpp '      if (!_iface.restoreMarker(snap)) Serial.println("  Error: the provisioned marker could not be written back; use deployment.reset");' '' sim/tests/test_deployment_authority.py::test_a_stock_array_rescue_rebuild_puts_the_marker_back_before_anything_else

# --- second review (L3): the unlock secret travels in the clear, so only over the cable
mutate unlock_secret_set_over_any_transport src/helpers/iface/DeployAuth.cpp '  if (!viaCable()) { c.error = "usb_only"; return ST_REFUSED; }' '' sim/tests/test_deployment_authority.py::test_the_unlock_secret_is_accepted_only_over_the_usb_cable_even_in_a_signed_request
mutate unlock_secret_provisioned_over_any_transport src/helpers/iface/DeployAuth.cpp '  if (k->p.has_unlock && !viaCable()) { c.error = "usb_only"; goto done; }' '' sim/tests/test_deployment_authority.py::test_the_unlock_secret_is_accepted_only_over_the_usb_cable_even_in_a_signed_request

# --- provenance (AUTHORITY.md 3.4) and identity.rotate (section 11)
PV=sim/tests/test_provenance.py
IR=sim/tests/test_identity_rotate.py
mutate prov_result_signature_dropped src/helpers/iface/Provenance.cpp '  if (!_auth || (!_auth->enrolled() && !_force)) return (int)len;   // a standalone device signs nothing' '  return (int)len;' $PV::test_companion_results_and_events_are_signed_once_a_record_exists
mutate prov_console_event_signature_dropped src/helpers/iface/ConsoleIface.cpp '    if (n > 0) n = _prov.sign(STREAMS[s].name, ev, (size_t)n, sizeof(ev));   // -1: not signable, so not sent' '' $PV::test_console_results_and_events_are_signed_once_a_record_exists
mutate prov_wrong_domain src/helpers/iface/Provenance.cpp 'const char DOMAIN[] = "MECON-UPLINK-v1";' 'const char DOMAIN[] = "MECON-UPLINK-v2";' $PV::test_companion_results_and_events_are_signed_once_a_record_exists
mutate prov_unsigned_epoch_still_signs src/helpers/iface/Provenance.cpp '  if (!_epoch_saved || _seq == 0xFFFFFFFFu) {' '  if (_seq == 0xFFFFFFFFu) {' $PV::test_an_unsaved_boot_epoch_signs_nothing
mutate rotate_without_signature src/helpers/iface/DeployAuth.cpp '  if (!_signed) { _dep->auth_rejections++; c.error = "unauthenticated"; return ST_REFUSED; }
  return ST_OK;' '  return ST_OK;' $IR::test_rotation_needs_a_signature_and_a_readable_record
mutate rotate_without_a_record src/helpers/iface/DeployAuth.cpp '  if (_dep_ls == Dep::LS_ABSENT) { c.error = "not_enrolled"; return ST_REFUSED; }
  if (_dep_ls != Dep::LS_OK || !_dep) { if (_dep) _dep->auth_rejections++; c.error = "deployment_record_corrupt"; return ST_REFUSED; }' '' $IR::test_rotation_needs_a_signature_and_a_readable_record
mutate rotate_keeps_contacts examples/companion_radio/MyMesh.cpp '    dropped = cs.clearAll();' '    dropped = true;' $IR::test_rotation_changes_the_key_and_keeps_everything_else
mutate rotate_drops_configuration examples/companion_radio/MyMesh.cpp '  if (_listener) _listener->onQueueSizeChanged(0);
  return dropped;' '  if (_listener) _listener->onQueueSizeChanged(0);
  strcpy(_prefs.node_name, "NONAME"); savePrefs();
  return dropped;' $IR::test_rotation_changes_the_key_and_keeps_everything_else
mutate rotate_not_swapped src/helpers/iface/IdentityRotation.cpp '  self_id = fresh;' '  (void)fresh;' $IR::test_rotation_changes_the_key_and_keeps_everything_else
mutate rotate_unenrols examples/companion_radio/MyMesh.cpp 'bool MyMesh::dropOldKeyState() {
  bool dropped = true;' 'bool MyMesh::dropOldKeyState() {
  _store->removeDeploymentCopies(-1, DataStore::DEP_RECORD);
  bool dropped = true;' $IR::test_rotation_changes_the_key_and_keeps_everything_else
mutate rotate_not_sensitive src/helpers/deployment/DepWrapper.cpp ' || strcmp(op, "deployment.set_unlock") == 0 || strcmp(op, "deployment.continuity.put") == 0 ||
      strcmp(op, "identity.rotate") == 0)' ' || strcmp(op, "deployment.set_unlock") == 0 || strcmp(op, "deployment.continuity.put") == 0)' $IR::test_rotation_needs_a_signature_and_a_readable_record
mutate revoked_issuer_reported_unknown src/helpers/deployment/DepWrapper.cpp 'e = set.isRevoked(issuer) ? WR_ISSUER_REVOKED : WR_UNKNOWN_ISSUER; goto done; }' 'e = WR_UNKNOWN_ISSUER; goto done; }' $IR::test_a_revoked_member_is_refused_and_cannot_rotate_the_key

# --- review 3 of PR 132 (AUTHORITY_REVIEW_2.md): one group of mutants per finding
mutate rot_statement_signed_by_new_key src/helpers/iface/IdentityRotation.cpp '    self_id.sign(sig, reinterpret_cast<const uint8_t*>(msg), (int)(sizeof(ROT_DOMAIN) + tl));' '    fresh.sign(sig, reinterpret_cast<const uint8_t*>(msg), (int)(sizeof(ROT_DOMAIN) + tl));' $IR::test_a_lost_rotate_result_is_recovered_from_the_stored_statement
mutate rot_statement_domain src/helpers/iface/IdentityRotation.cpp 'const char ROT_DOMAIN[] = "MECON-NODEROT-v1";' 'const char ROT_DOMAIN[] = "MECON-NODEROT-v2";' $IR::test_a_lost_rotate_result_is_recovered_from_the_stored_statement
mutate rotation_not_a_plain_read src/helpers/deployment/DepWrapper.cpp '"identity.get", "identity.rotation", "clock.get",' '"identity.get", "clock.get",' $IR::test_a_lost_rotate_result_is_recovered_from_the_stored_statement
mutate rot_stale_statement_kept src/helpers/iface/IdentityRotation.cpp '  if (!strstr(text, want)) { st.remove(st.user); return; }   // the key change never took effect' '  if (!strstr(text, want)) { return; }   // the key change never took effect' $IR::test_a_cut_after_the_statement_and_before_the_key_save_leaves_the_key
mutate rotate_result_signed_with_new_key examples/companion_radio/MeconDeploy.cpp '  m->_old_id = old;   // signs this result; dispatch() wipes it' '  Iface::wipe(old, sizeof(*old)); delete old;' $IR::test_rotation_changes_the_key_and_keeps_everything_else
mutate rot_pending_drop_not_finished src/helpers/iface/IdentityRotation.cpp '  if (!st.drop(st.user)) return;   // stays pending: tried again at the next boot' '  if (true) return;   // stays pending: tried again at the next boot' $IR::test_a_cut_after_the_key_save_and_before_the_contacts_drop_finishes_at_boot
mutate rot_pending_never_cleared src/helpers/iface/IdentityRotation.cpp '  const size_t m = rotFile(out, sizeof(out), text, sig, false);' '  const size_t m = rotFile(out, sizeof(out), text, sig, true);' $IR::test_a_cut_after_the_key_save_and_before_the_contacts_drop_finishes_at_boot
mutate rot_pending_not_cleared_after_drop src/helpers/iface/IdentityRotation.cpp '      const size_t m = rotFile(out, sizeof(out), text, sig_b64, false);' '      const size_t m = rotFile(out, sizeof(out), text, sig_b64, true);' $IR::test_a_lost_rotate_result_is_recovered_from_the_stored_statement
mutate native_signer_signs_mecon_bytes examples/companion_radio/MyMesh.cpp '    if (sign_data && sign_data_len >= 6 && memcmp(sign_data, "MECON-", 6) == 0) {' '    if (false) {' $IR::test_the_native_signer_never_signs_bytes_that_look_like_a_mecon_message
mutate prov_result_names_no_op src/helpers/iface/Provenance.cpp '  if (a && a->op[0]) {' '  if (false) {' $PV::test_a_result_names_what_it_answers
mutate prov_result_names_no_job src/helpers/iface/Provenance.cpp '    const int n = a->has_job ? snprintf(' '    const int n = false ? snprintf(' $PV::test_a_result_names_what_it_answers
mutate prov_refusal_budget_unlimited src/helpers/iface/Provenance.cpp '  if (_tokens < 1000) return false;' '  if (_tokens < 1000) return true;' $PV::test_refusals_are_signed_within_a_budget_and_everything_else_always
mutate prov_reset_result_unsigned src/helpers/iface/Provenance.cpp '  _force = was_enrolled;' '  _force = false;' $PV::test_the_result_of_the_reset_that_removes_the_record_is_still_signed

# the signed device_id binding (docs/contract/AUTHORITY.md section 3.5)
DB=sim/tests/test_device_id_binding.py
mutate devid_domain_wrong src/helpers/iface/DevIdSig.h 'const char DEVID_DOMAIN[] = "MECON-DEVID-v1";' 'const char DEVID_DOMAIN[] = "MECON-DEVID-v0";' unit:test_deployment_vectors
mutate devid_key_not_signed src/helpers/iface/DevIdSig.h '  memcpy(out + n, node_key, 32);' '  memset(out + n, 0, 32);' unit:test_deployment_vectors
mutate devid_nonce_not_signed src/helpers/iface/DevIdSig.h '  return n + nl;' '  return n;' unit:test_deployment_vectors
mutate devid_nonce_unchecked src/helpers/iface/DevIdSig.h '  if (nl && !devIdNonceValid(nonce, nl)) return 0;' '  if (false) return 0;' unit:test_deployment_vectors
mutate devid_nonce_one_too_long src/helpers/iface/DevIdSig.h 'len > DEVID_NONCE_MAX) return false;' 'len > DEVID_NONCE_MAX + 1) return false;' unit:test_deployment_vectors
mutate devid_hello_companion_unsigned examples/companion_radio/MeconIface.cpp '  const Status ds = writeDeviceIdSig(c, mesh->self_id, m->deviceIdHex());' '  const Status ds = ST_OK;' $DB::test_companion_hello_and_cli_sign_the_device_id
mutate devid_hello_console_unsigned src/helpers/iface/ConsoleIface.cpp '    const Status ds = writeDeviceIdSig(c, *m->host().identity, m->deviceIdHex());' '    const Status ds = ST_OK;' $DB::test_console_hello_and_cli_sign_the_device_id
mutate devid_hello_bad_nonce_accepted src/helpers/iface/DevIdHello.h '  if (t >= 0 && !jsonGetString(*c.doc, t, nonce, sizeof(nonce), CS_NAME, 1)) return ST_INVALID;' '  if (false) return ST_INVALID;' $DB::test_companion_hello_and_cli_sign_the_device_id
mutate devid_cli_server_any_suffix src/helpers/CommonCLI.cpp '(config[9] == 0 || config[9] == '"' '"')) {' 'true) {' $DB::test_console_hello_and_cli_sign_the_device_id
mutate devid_cli_companion_nonce_ignored examples/companion_radio/MyMesh.cpp '    const char* nonce = has_arg ? &command[14] : "";' '    const char* nonce = "";' $DB::test_companion_hello_and_cli_sign_the_device_id
mutate devid_readback_without_pair src/helpers/iface/DeployAuth.cpp '  if (bind_key) {' '  if (false) {' $DB::test_companion_provisioning_read_back_carries_the_pair
mutate devid_duplicate_readback_without_pair src/helpers/iface/DeployAuth.cpp '      writeFields(w, *_dep, k->cur.rec, k->cur.set_text, false, _env.node_key);' '      writeFields(w, *_dep, k->cur.rec, k->cur.set_text, false);' $DB::test_companion_provisioning_read_back_carries_the_pair

mutate devid_rotation_read_open examples/companion_radio/MeconIface.cpp '  if (strcmp(op.name, "deployment.get") == 0 || strcmp(op.name, "deployment.authority_update") == 0) return true;' '  if (strcmp(op.name, "deployment.get") == 0 || strcmp(op.name, "identity.rotation") == 0 || strcmp(op.name, "deployment.authority_update") == 0) return true;' $DB::test_after_a_rotation_hello_signs_with_the_new_key_and_untrusted_links_never_see_the_id
mutate devid_get_carries_rotation_to_anyone examples/companion_radio/MeconDeploy.cpp '  const bool rotated = may_read && self(c)->_mesh->readRotation' '  const bool rotated = self(c)->_mesh->readRotation' $DB::test_after_a_rotation_hello_signs_with_the_new_key_and_untrusted_links_never_see_the_id
mutate devid_cli_empty_nonce_fixed_form src/helpers/CommonCLI.cpp '    else if (has_arg && !*nonce) strcpy(reply, "Error: bad nonce");' '    else if (false) strcpy(reply, "Error: bad nonce");' $DB::test_console_hello_and_cli_sign_the_device_id
mutate cache_hit_under_another_op src/helpers/iface/IfaceCache.h '      if (strcmp(_e[i].op, op) != 0 || _e[i].caller != caller) return CONFLICT;' '      if (_e[i].caller != caller) return CONFLICT;' $DB::test_a_stored_write_result_cannot_be_fetched_under_another_operation
mutate request_depth_too_shallow_for_broker_roles src/helpers/iface/IfaceJson.h 'const int MAX_DEPTH = 5;' 'const int MAX_DEPTH = 4;' unit:test_iface sim/tests/test_deployment_authority.py::test_broker_roles_are_parsed_over_the_cable_and_signed
mutate dep_broker_roles_not_read_back src/helpers/iface/DeployAuth.cpp '  for (int i = 0; i < rec.n_roles; i++) {' '  for (int i = 0; i < 0; i++) {' sim/tests/test_deployment_authority.py::test_broker_roles_are_parsed_over_the_cable_and_signed
# The boot runtime record and the log events are signed like every other event (#234)
mutate prov_companion_boot_unsigned examples/companion_radio/MeconIface.cpp '      if (n > 0) n = _prov.sign(STREAMS[SID_RUNTIME].name, ev, (size_t)n, sizeof(ev));   // signed like every event (#234)' '' $PV::test_companion_boot_and_log_events_are_signed
mutate prov_companion_logs_unsigned examples/companion_radio/MeconIface.cpp '    if (n > 0) n = _prov.sign(STREAMS[SID_LOGS].name, ev, (size_t)n, sizeof(ev));   // signed like every event (#234)' '' $PV::test_companion_boot_and_log_events_are_signed
mutate prov_console_boot_unsigned src/helpers/iface/ConsoleIface.cpp '      if (n > 0) n = _prov.sign(STREAMS[SID_RUNTIME].name, ev, (size_t)n, sizeof(ev));   // signed like every event (#234)' '' $PV::test_console_boot_and_log_events_are_signed
mutate prov_console_logs_unsigned src/helpers/iface/ConsoleIface.cpp '      if (n > 0) n = _prov.sign(STREAMS[SID_LOGS].name, ev, (size_t)n, sizeof(ev));   // signed like every event (#234)' '' $PV::test_console_boot_and_log_events_are_signed
# A private sub.start uses its nonce alone (#293): no mark, so no flash write for a renewal
mutate private_sub_moves_the_mark src/helpers/iface/DeployAuth.cpp '  if (v.cls == Dep::OPC_JOB || v.cls == Dep::OPC_SENSITIVE) {' '  if (v.cls != Dep::OPC_PLAIN) {' sim/tests/test_private_streams.py::test_a_private_renewal_takes_no_job_and_moves_no_mark
mutate private_sub_needs_no_nonce src/helpers/deployment/DepWrapper.cpp '    if (out->cls == OPC_SENSITIVE || out->cls == OPC_NONCE) {' '    if (out->cls == OPC_SENSITIVE) {' unit:test_dep_wrapper
mutate private_sub_nonce_reusable src/helpers/iface/DeployAuth.cpp '  if (v.cls == Dep::OPC_SENSITIVE || v.cls == Dep::OPC_NONCE) issueNonce(nonce_slot);   // used once' '  if (v.cls == Dep::OPC_SENSITIVE) issueNonce(nonce_slot);' sim/tests/test_private_streams.py::test_a_private_renewal_takes_no_job_and_moves_no_mark
mutate private_stop_off_the_mark src/helpers/deployment/DepWrapper.cpp 'strcmp(op, "sub.start") == 0 ? OPC_NONCE : OPC_JOB' 'strcmp(op, "sub.start") == 0 ? OPC_NONCE : OPC_PLAIN' sim/tests/test_private_streams.py::test_a_private_stop_stays_on_the_mark
mutate replay_without_the_mark src/helpers/iface/DeployAuth.cpp '(AUTHORITY.md section 8).
      n = writeReplayRefusal(out, cap, id, wm.mark);' '(AUTHORITY.md section 8).
      n = writeResult(out, cap, id, ST_REFUSED, nullptr, "replay");' sim/tests/test_deployment_authority.py::test_an_older_job_id_is_a_replay_and_a_newer_one_runs
# --- identity.rotate on the server roles
mutate rotate_server_keeps_acl examples/simple_repeater/MyMesh.cpp '  bool dropped = acl.clear() && !AtomicFile::exists(_fs, "/s_contacts");   // the shared secrets were made with the old key' '  bool dropped = true;' $IR::test_a_server_rotation_changes_the_key_drops_the_acl_and_keeps_the_rest
mutate rotate_room_keeps_acl examples/simple_room_server/MyMesh.cpp '  bool dropped = acl.clear() && !AtomicFile::exists(_fs, "/s_contacts");   // the shared secrets were made with the old key' '  bool dropped = true;' $IR::test_a_server_rotation_changes_the_key_drops_the_acl_and_keeps_the_rest
mutate rotate_room_keeps_posts examples/simple_room_server/MyMesh.cpp '  memset(posts, 0, sizeof(posts));   // the old owner'"'"'s room
  next_post_idx = 0;
  return dropped;' '  return dropped;' $IR::test_a_rotated_room_keeps_no_posts_of_the_old_owner
mutate rotate_server_result_signed_with_new_key src/helpers/iface/ConsoleIface.cpp '  _old_id = old;   // signs this result; compute() wipes it' '  wipe(old, sizeof(*old)); delete old;' $IR::test_a_server_rotation_changes_the_key_drops_the_acl_and_keeps_the_rest
mutate rotate_server_no_gate src/helpers/iface/ConsoleIface.cpp '  Status st = _auth.rotateGate(c);
  if (st != ST_OK) return st;
  if (!_host.rotate' '  if (!_host.rotate' $IR::test_a_server_rotation_needs_a_signature_and_a_record
mutate rotate_server_no_recovery examples/simple_repeater/MyMesh.cpp '  _rotation.recoverAtBoot();   // a rotation cut by a power loss: delete a statement that never took effect, finish a pending drop' '' $IR::test_a_cut_before_a_server_drop_finishes_at_boot
# The mark on flash is reserved ahead (#293): one id in 256 writes, and a reboot lands on the reserved value
mutate reserved_mark_not_saved src/helpers/deployment/DepRecord.cpp '    w.u32(m.m[i].wm.mark > m.m[i].wm.reserved ? m.m[i].wm.mark : m.m[i].wm.reserved);' '    w.u32(m.m[i].wm.mark);' sim/tests/test_deployment_authority.py::test_the_mark_on_flash_is_reserved_ahead_and_a_reboot_lands_on_it
mutate reserved_mark_every_id_writes src/helpers/deployment/DepReplay.cpp '  if (job_id <= w->reserved) return false;' '' unit:test_dep_replay sim/tests/test_deployment_authority.py::test_the_mark_on_flash_is_reserved_ahead_and_a_reboot_lands_on_it
mutate reserved_mark_write_skipped src/helpers/iface/DeployAuth.cpp '    if (Dep::markAccepted(&wm, v.job_id) && !persistMarks()) {' '    if (Dep::markAccepted(&wm, v.job_id) && false) {' sim/tests/test_deployment_authority.py::test_the_mark_on_flash_is_reserved_ahead_and_a_reboot_lands_on_it
mutate reserved_mark_reaches_blocked src/helpers/deployment/DepReplay.cpp '  w->reserved = job_id < MARK_BLOCKED - MARK_RESERVE ? job_id + MARK_RESERVE : MARK_BLOCKED - 1;' '  w->reserved = job_id + MARK_RESERVE;' unit:test_dep_replay
mutate reserved_mark_new_id_gets_a_bare_duplicate src/helpers/iface/DeployAuth.cpp '      } else if (wm.mark == wm.reserved) {' '      } else if (false) {' sim/tests/test_deployment_authority.py::test_the_mark_on_flash_is_reserved_ahead_and_a_reboot_lands_on_it
mutate boot_copy_not_written src/helpers/iface/DeviceMeta.h '  AtomicFile::save(fs, COPY, [&rec](Stream& s) { return s.write(rec, sizeof(rec)) == sizeof(rec); }, !have_copy);' '' sim/tests/test_provenance.py::test_losing_one_copy_keeps_the_device_id_and_the_rising_boot
mutate boot_copy_not_read src/helpers/iface/DeviceMeta.h '  const bool have_copy = readDeviceMeta(fs, COPY, other);' '  const bool have_copy = false;' sim/tests/test_provenance.py::test_losing_one_copy_keeps_the_device_id_and_the_rising_boot
mutate entropy_seed_static src/helpers/EntropyPool.h '    mesh::Utils::sha256(_seed, POOL_SIZE, in, sizeof(in));' '' unit:test_entropy_pool
mutate entropy_no_counter src/helpers/EntropyPool.h '      memcpy(in + POOL_SIZE, &counter, sizeof(counter));' '      memset(in + POOL_SIZE, 0, sizeof(counter));' unit:test_entropy_pool
mutate entropy_next_seed_is_output src/helpers/EntropyPool.h '    in[POOL_SIZE + sizeof(uint32_t)] = 1;' '    in[POOL_SIZE + sizeof(uint32_t)] = 0;' unit:test_entropy_pool
mutate entropy_mix_replaces src/helpers/EntropyPool.h 'dest[off + k] ^= block[k];' 'dest[off + k] = block[k];' unit:test_entropy_pool
mutate entropy_unseeded_mixes src/helpers/EntropyPool.h '    if (!_seeded) return;' '' unit:test_entropy_pool
mutate entropy_partial_block_dropped src/helpers/EntropyPool.h 'const size_t n = sz - off < POOL_SIZE ? sz - off : POOL_SIZE;' 'const size_t n = sz - off < POOL_SIZE ? 0 : POOL_SIZE;' unit:test_entropy_pool

# --- the deferred items of the second authority review
mutate unlock_opens_connectivity src/helpers/cli/CliRegistry.h 'C_POSTURE,     F_NO_UNLOCK,  Posture::W_CONNMODE,' 'C_POSTURE,     0,            Posture::W_CONNMODE,' unit:test_cli_engine
mutate unlock_opens_mgmt_flag src/helpers/cli/CliRegistry.h '    r.flags = F_NO_UNLOCK;' '' unit:test_cli_engine
mutate unlock_flag_ignored src/helpers/cli/CliPolicy.h ' && c.posture == 0 && !(flags & F_NO_UNLOCK);' ' && c.posture == 0;' unit:test_cli_engine
mutate job_id_may_block src/helpers/deployment/DepWrapper.cpp ' || out->job_id >= MARK_BLOCKED)) goto done;' ')) goto done;' unit:test_dep_wrapper
mutate job_id_cap_one_low src/helpers/deployment/DepWrapper.cpp 'out->job_id >= MARK_BLOCKED)) goto done;' 'out->job_id >= MARK_BLOCKED - 1)) goto done;' unit:test_dep_wrapper
mutate load_skips_door_repeater examples/simple_repeater/MyMesh.cpp 'reply, 150, load_changed)) {' 'reply, 150, load_changed) && false) {' sim/tests/test_region_map.py::test_a_load_in_progress_leaves_the_front_door_working
mutate load_skips_door_room examples/simple_room_server/MyMesh.cpp 'reply, 150, load_changed)) {' 'reply, 150, load_changed) && false) {' sim/tests/test_region_map.py::test_a_load_in_progress_leaves_the_front_door_working
mutate session_oom_silent src/helpers/mqtt/MqttController.cpp '    pub(_iface_resp, (const uint8_t*)BUSY, (unsigned)(sizeof(BUSY) - 1), false);' '' sim/tests/test_provenance.py::test_a_session_with_no_memory_says_busy_and_recovers
mutate signed_body_too_small src/helpers/iface/DeployAuth.cpp 'const size_t body_cap = (len < Dep::MAX_WRAPPED ? len : Dep::MAX_WRAPPED) + 1;' 'const size_t body_cap = (len < Dep::MAX_WRAPPED ? len : Dep::MAX_WRAPPED) / 4;' sim/tests/test_provenance.py::test_a_signed_request_fits_its_body_buffer
mutate observation_unsigned_companion examples/companion_radio/MeconIface.cpp '  if (n > 0) n = m->_prov.sign("observations", ev, (size_t)n, RESULT_MAX);' '  ' sim/tests/test_provenance.py::test_an_observation_is_signed_as_its_own_stream
mutate observation_unsigned_console src/helpers/iface/ConsoleIface.cpp '  if (n > 0) n = s->_prov.sign("observations", ev, (size_t)n, CAP);' '  ' sim/tests/test_provenance.py::test_an_observation_is_signed_as_its_own_stream
# --- the device interface over LoRa
LM=sim/tests/test_lora_management.py
mutate lora_every_op_console src/helpers/iface/ConsoleIface.cpp '  if (_on_lora) d.setOpFilter(_lora_channel ? loraChannelOpAllowed : loraOpAllowed);' '' $LM::test_an_operation_this_link_does_not_carry_is_unknown_here
mutate lora_every_op_companion examples/companion_radio/MeconIface.cpp '  if (_on_lora) d.setOpFilter(_lora_channel ? loraChannelOpAllowed : loraOpAllowed);' '' $LM::test_an_operation_this_link_does_not_carry_is_unknown_here
mutate lora_hello_offers_all src/helpers/iface/ConsoleIface.cpp '    if (lora && !feature && !loraOpAllowed(cap)) return;   // an operation this link does not carry is not offered on it' '' $LM::test_hello_over_lora_offers_only_what_this_link_carries
mutate lora_refusal_counts_as_verified src/helpers/iface/ConsoleIface.cpp '      if (n > 0) _lora.queueReply(*p, res, (size_t)n, verified, now);' '      if (n > 0) _lora.queueReply(*p, res, (size_t)n, true, now);' $LM::test_unverified_answers_stay_within_their_budget
mutate lora_budget_off src/helpers/iface/LoraLink.h '    if (_tok < 15000) return false;' '' unit:test_lora_link
mutate lora_unverified_may_flood src/helpers/iface/LoraLink.h 'if (!verified && (p.channel || p.path_len == PATH_UNKNOWN || !takeBudget(now)))' 'if (!verified && (p.channel || !takeBudget(now)))' unit:test_lora_link
mutate lora_messages_mix src/helpers/iface/LoraLink.h '    if (p->rx && (p->xid != xid || p->count != cnt)) freeRx(*p);' '' unit:test_lora_link
mutate lora_padding_kept src/helpers/iface/LoraLink.h '    if (cnt != 0 && idx + 1 == cnt) {' '    if (false) {' unit:test_lora_link
# Issue #689: a repeated point-to-point reply carries a trailer, and the receiver ends a last frame at its NUL.
mutate lora_repeat_not_detected src/helpers/iface/LoraLink.h '    if (!p.channel && p.last_valid && p.last_xid == p.xid)' '    if (false)' unit:test_lora_link
mutate lora_full_frame_without_trailer src/helpers/iface/LoraLink.h '        if (p.tx_off + take < p.tx_len) f[fn++] = p.tx_rep;' '        if (p.tx_off + take < p.tx_len) {}' unit:test_lora_link
mutate lora_last_frame_not_cut_at_nul src/helpers/iface/LoraLink.h '      if (end) blen = (size_t)(static_cast<const uint8_t*>(end) - (f + LORA_HDR));' '' unit:test_lora_link
mutate lora_no_reassembly_deadline src/helpers/iface/LoraLink.h 'if (p.rx && !p.complete && (int32_t)(now - p.first_ms) >= (int32_t)reassemblyMs(p, p.channel)) partsMissing(p, now);' '' unit:test_lora_link
mutate lora_reply_never_expires src/helpers/iface/LoraLink.h 'if (p.tx && (int32_t)(now - p.tx_deadline) >= 0) { _c.dropped_deadline++; freeTx(p); }' '' unit:test_lora_link
mutate lora_path_not_reversed src/helpers/iface/LoraLink.h 'path + (size_t)(hops - 1 - i) * hash_size' 'path + (size_t)i * hash_size' unit:test_lora_link
mutate lora_channel_reads_go src/helpers/iface/ConsoleIface.cpp 'd.setOpFilter(_lora_channel ? loraChannelOpAllowed : loraOpAllowed);' 'd.setOpFilter(loraOpAllowed);' $LM::test_the_channel_refuses_what_its_members_could_read_and_says_nothing_unverified
mutate lora_channel_without_a_binding src/helpers/iface/ConsoleIface.cpp '_lora_key_ok = mgmtState(h, &rec) == MGMT_BOUND && _mgmt_slot.read(name, _lora_key);' '_lora_key_ok = _mgmt_slot.read(name, _lora_key);' $LM::test_a_device_takes_only_its_bound_channel
mutate lora_companion_any_slot examples/companion_radio/MeconIface.cpp '  if (_lora_bound_slot != slot) return false;' '' $LM::test_a_device_takes_only_its_bound_channel
# --- compact reports and standing instructions
mutate report_unsigned_bytes src/helpers/iface/Provenance.cpp '  signMessage(_id, sig, msg, (int)(sizeof(DOMAIN) + sizeof(STREAM) + n));' '  memset(sig, 0, sizeof(sig));' $LM::test_a_report_now_reaches_the_manager_signed_with_what_was_asked
mutate report_no_rate_limit src/helpers/iface/StandingOps.cpp 'if (_now_sent && (uint32_t)(now - _now_ms) < NOW_GAP_MS) { c.error = "rate-limited"; return ST_BUSY; }' '' $LM::test_a_report_now_reaches_the_manager_signed_with_what_was_asked
mutate report_location_on_a_channel src/helpers/iface/StandingOps.cpp 'if ((fields & RF_PRIVATE) && (slot >= 0 || !_h.may_read_private(_h.user))) { c.error = "private"; return ST_REFUSED; }' '' $LM::test_location_goes_point_to_point_and_never_on_a_channel
mutate standing_location_on_a_channel src/helpers/iface/StandingOps.cpp 'if ((n.fields & RF_PRIVATE) && (slot >= 0 || !_h.may_read_private(_h.user))) { c.error = "private"; return ST_REFUSED; }' '' $LM::test_location_goes_point_to_point_and_never_on_a_channel
mutate report_made_up_field src/helpers/iface/StandingOps.cpp 'if ((fields & _h.produced(_h.user)) != fields) { c.error = "unsupported-field"; return ST_FAILED; }' '' $LM::test_a_field_the_board_lacks_is_an_answer
mutate standing_under_the_minimum src/helpers/iface/StandingOps.h 'MIN_EVERY_S = 900;' 'MIN_EVERY_S = 800;' $LM::test_standing_bounds
mutate standing_no_capacity src/helpers/iface/StandingOps.cpp 'if (!place) { c.error = "full"; return ST_BUSY; }' 'if (!place) place = &_s[0];' $LM::test_standing_bounds
mutate standing_temporary_kept src/helpers/iface/StandingOps.cpp 'if (!s.used || !s.durable) continue;' 'if (!s.used) continue;' $LM::test_standing_bounds
mutate standing_lost_at_boot src/helpers/iface/StandingOps.cpp '  load(now);' '' $LM::test_a_standing_instruction_runs_keeps_across_a_reboot_and_can_be_removed
mutate standing_revoked_runs_on src/helpers/iface/StandingOps.cpp 'if (s.issuer[0] && !_h.issuer_valid(_h.user, s.issuer)) {' 'if (false) {' $LM::test_a_revoked_members_instruction_stops
mutate standing_never_fires src/helpers/iface/StandingOps.cpp 'if ((uint32_t)(now - s.from_ms) < s.wait_ms) continue;' 'continue;' $LM::test_a_standing_instruction_runs_keeps_across_a_reboot_and_can_be_removed
mutate standing_put_runs_at_once src/helpers/iface/StandingOps.cpp '    if (s.fresh) { s.fresh = false; s.from_ms = now; continue; }' '' unit:test_standing
mutate standing_runs_given_back_at_boot src/helpers/iface/StandingOps.cpp '      changed = true;   // the count is kept, so a reboot does not give a bounded instruction its runs back' '' unit:test_standing
mutate binding_read_every_request_console src/helpers/iface/ConsoleIface.cpp 'if (mgmtMayChangeBinding(msg, len)) _lora_key_dirty = true;' '_lora_key_dirty = true;' $LM::test_only_a_request_that_can_change_the_binding_reads_it_from_flash
mutate binding_read_every_request_companion examples/companion_radio/MeconIface.cpp 'if (mgmtMayChangeBinding(msg, len)) _lora_bound_dirty = true;' '_lora_bound_dirty = true;' $LM::test_only_a_request_that_can_change_the_binding_reads_it_from_flash
mutate binding_bind_not_read src/helpers/iface/MgmtChannel.cpp '{"mgmt.channel.bind", "mgmt.channel.rotate", "mgmt.channel.unbind", "channel.put", "channel.remove",' '{"mgmt.channel.rotate", "mgmt.channel.unbind", "channel.put", "channel.remove",' $LM::test_only_a_request_that_can_change_the_binding_reads_it_from_flash
mutate binding_put_not_read src/helpers/iface/MgmtChannel.cpp '{"mgmt.channel.bind", "mgmt.channel.rotate", "mgmt.channel.unbind", "channel.put", "channel.remove",' '{"mgmt.channel.bind", "mgmt.channel.rotate", "mgmt.channel.unbind", "channel.remove",' $LM::test_only_a_request_that_can_change_the_binding_reads_it_from_flash
mutate binding_read_on_a_timer_console src/helpers/iface/ConsoleIface.cpp 'if (_lora_key_read && !_lora_key_dirty) return;' 'static uint32_t last = 0; if (_lora_key_read && !_lora_key_dirty && millis() - last < 60000) return; last = millis();' $LM::test_the_binding_is_not_read_from_flash_on_a_timer
mutate binding_read_on_a_timer_companion examples/companion_radio/MeconIface.cpp 'if (!_lora_bound_read || _lora_bound_dirty) {' 'static uint32_t last = 0; if (!_lora_bound_read || _lora_bound_dirty || now - last >= 60000) { last = now;' $LM::test_the_binding_is_not_read_from_flash_on_a_timer
mutate binding_revert_not_read_console src/helpers/iface/ConsoleIface.cpp '    s->_lora_key_dirty = true;
' '' sim/tests/test_mgmt_channel_server.py::test_a_signed_change_must_confirm_and_reverts_unconfirmed
mutate binding_revert_not_read_companion examples/companion_radio/MeconDeploy.cpp '    m->_lora_bound_dirty = true;
' '' sim/tests/test_mgmt_channel.py::test_a_paired_phone_must_confirm_and_an_unconfirmed_bind_reverts_at_its_deadline
mutate binding_native_write_not_read examples/companion_radio/MeconIface.h 'void channelsChanged() { _lora_bound_dirty = true; }' 'void channelsChanged() { }' $LM::test_a_native_channel_write_makes_the_companion_read_the_binding
mutate standing_ignores_airtime src/helpers/iface/StandingOps.cpp 'if (!_h.airtime_ok(_h.user)) {   // not a try' 'if (false) {   // not a try' $LM::test_a_run_with_no_airtime_is_skipped_counted_and_sends_nothing
mutate standing_skip_not_counted src/helpers/iface/StandingOps.cpp '        s.skipped++;
' '' $LM::test_a_run_with_no_airtime_is_skipped_counted_and_sends_nothing
mutate standing_no_room_needed src/helpers/iface/ConsoleIface.cpp 'return s->_host.dispatcher->getRemainingTxBudget() >= s->_host.radio->getEstAirtimeFor((int)REPORT_MAX + 40);' 'return true;' $LM::test_a_run_with_no_airtime_is_skipped_counted_and_sends_nothing
mutate standing_no_room_needed_companion examples/companion_radio/MeconIface.cpp 'return static_cast<MeconIface*>(user)->_mesh->getRemainingTxBudget() >= radio_driver.getEstAirtimeFor((int)REPORT_MAX + 40);' 'return true;' $LM::test_a_run_with_no_airtime_is_skipped_counted_and_sends_nothing
mutate standing_remove_keeps src/helpers/iface/StandingOps.cpp '      s = Standing();
      if (!persist()) { s = old; c.error = "storage"; return ST_BUSY; }' '      if (!persist()) { s = old; c.error = "storage"; return ST_BUSY; }' $LM::test_a_standing_instruction_runs_keeps_across_a_reboot_and_can_be_removed
mutate lora_retry_new_number examples/companion_radio/MeconIface.cpp 'if (xt >= 0 && jsonGetInt(d, xt, 0, 255, &xv)) _rf_xid = (uint8_t)xv;
  else _rf_xid++;' '_rf_xid++;' $LM::test_a_retry_under_the_same_number_fills_a_gap_on_the_channel
mutate lora_retry_starts_over src/helpers/iface/LoraLink.h '    if (p->have & bit) return F_PARTIAL;' '    if (p->have & bit) { p->have = bit; return F_PARTIAL; }' $LM::test_a_retry_under_the_same_number_fills_a_gap_on_the_channel
mutate lora_channel_reply_not_reassembled examples/companion_radio/MeconIface.cpp 'f, n - 3, _rf_slot >= 0 ? LORA_CH_REPLY_PAYLOAD : LORA_REPLY_PAYLOAD, millis());' 'f, _rf_slot >= 0 && f[2] ? 0 : n - 3, _rf_slot >= 0 ? LORA_CH_REPLY_PAYLOAD : LORA_REPLY_PAYLOAD, millis());' $LM::test_a_retry_under_the_same_number_fills_a_gap_on_the_channel
mutate lora_binding_not_reread src/helpers/iface/ConsoleIface.cpp '  if (mgmtMayChangeBinding(msg, len)) _lora_key_dirty = true;' '' $LM::test_an_unbind_takes_effect_at_once
mutate unlock_window_stays_ten_minutes src/helpers/iface/DeployAuth.h 'UNLOCK_MS = 5 * 60 * 1000;' 'UNLOCK_MS = 10 * 60 * 1000;' $DA::test_an_unlock_lapses_after_five_minutes
mutate unlock_outlives_the_host_companion examples/companion_radio/MeconIface.cpp '    if (!cable_up) l.unlock.clear();' '' $DA::test_the_unlock_ends_when_the_usb_host_goes
mutate unlock_outlives_the_host_console src/helpers/iface/ConsoleIface.cpp '  if (!cableLineUp()) _unlock.clear();' '' sim/tests/test_deployment_authority_server.py::test_the_unlock_ends_when_the_usb_host_goes
# --- posture.set
mutate posture_set_no_reboot_companion examples/companion_radio/MeconIface.cpp 'if (st == ST_OK && m->postureNow() != before) m->rebootSoon();' '' sim/tests/test_posture_set.py::test_a_signed_request_raises_and_lowers_an_enrolled_device
mutate posture_set_no_reboot_console src/helpers/iface/ConsoleIface.cpp 'if (st == ST_OK && s->postureNow() != before) s->rebootSoon();' '' sim/tests/test_posture_set.py::test_a_signed_request_raises_and_lowers_an_enrolled_device
mutate posture_set_reboots_when_unchanged src/helpers/iface/ConsoleIface.cpp 's->postureNow() != before) s->rebootSoon();' 'true) s->rebootSoon();' sim/tests/test_posture_set.py::test_unsigned_is_refused_once_enrolled_and_a_replay_runs_nothing
mutate posture_set_ignores_the_answer src/helpers/iface/IfaceConfig.cpp 'if (!known || !cliOk(reply)) { c.error = known ? refusalReason(reply) : "not-permitted"; return ST_REFUSED; }' '' sim/tests/test_posture_set.py::test_raising_without_an_unlock_secret_is_refused_and_a_bad_value_is_invalid
mutate posture_set_flattens_the_reason src/helpers/iface/IfaceConfig.cpp 'c.error = known ? refusalReason(reply) : "not-permitted";' 'c.error = "not-permitted";' sim/tests/test_posture_set.py::test_raising_without_an_unlock_secret_is_refused_and_a_bad_value_is_invalid
mutate posture_set_wrong_value_goes src/helpers/iface/IfaceConfig.cpp 'if (!hardened && strcmp(want, "normal") != 0) return ST_INVALID;' '' sim/tests/test_posture_set.py::test_raising_without_an_unlock_secret_is_refused_and_a_bad_value_is_invalid
mutate lost_marks_need_two_re_admissions src/helpers/iface/DeployAuth.cpp 'Dep::reconcileMarks(&_dep->marks, set, &next);' 'Dep::reconcileMarks(_dep->marks_lost ? nullptr : &_dep->marks, set, &next);' sim/tests/test_deployment_authority.py::test_after_lost_marks_one_re_admission_clears_a_member_and_only_that_member
# the refusals of a rotation that cannot run, and the end of the signature sequence
mutate rotation_rng_any_draw_goes src/helpers/iface/IdentityRotation.cpp '    if (!nonzero || distinct < 16 || (tries > 0 && memcmp(seed, prev, sizeof(seed)) == 0)) {' '    if (false) {' $IR::test_a_random_source_that_fails_refuses_the_rotation
mutate rotation_rng_fifteen_values_pass src/helpers/iface/IdentityRotation.cpp 'distinct < 16' 'distinct < 15' $IR::test_a_random_source_that_fails_refuses_the_rotation
mutate rotation_statement_save_ignored src/helpers/iface/IdentityRotation.cpp 'if (!fl || !st.save(st.user, reinterpret_cast<uint8_t*>(file), fl)) {' 'if (!fl) {' $IR::test_a_rotation_that_cannot_save_leaves_the_device_as_it_was
mutate rotation_key_save_keeps_the_statement src/helpers/iface/IdentityRotation.cpp 'if (!st.save_key(st.user, fresh)) {
    st.remove(st.user);' 'if (!st.save_key(st.user, fresh)) {' $IR::test_a_rotation_that_cannot_save_leaves_the_device_as_it_was
mutate rotation_failed_drop_reports_ok src/helpers/iface/IdentityRotation.cpp 'return dropped ? 1 : 2;' 'return 1;' $IR::test_a_drop_that_fails_says_so_and_the_next_boot_finishes_it
mutate rotation_failed_drop_clears_pending src/helpers/iface/IdentityRotation.cpp '  if (dropped) {
    char text[256], sig_b64[89];' '  {
    char text[256], sig_b64[89];' $IR::test_a_drop_that_fails_says_so_and_the_next_boot_finishes_it
mutate rotation_console_hides_a_failed_drop src/helpers/iface/ConsoleIface.cpp 'if (r == 2) { c.error = "contacts_not_dropped"; return ST_FAILED; }' '' $IR::test_a_drop_that_fails_says_so_and_the_next_boot_finishes_it
mutate rotation_companion_hides_a_failed_drop examples/companion_radio/MeconDeploy.cpp 'if (r == 2) { c.error = "contacts_not_dropped"; return ST_FAILED; }' '' $IR::test_a_drop_that_fails_says_so_and_the_next_boot_finishes_it
mutate sign_sequence_wraps src/helpers/iface/Provenance.cpp 'if (!_epoch_saved || _seq == 0xFFFFFFFFu) {' 'if (!_epoch_saved) {' sim/tests/test_provenance.py::test_the_last_sequence_number_signs_and_the_next_message_says_exhausted
mutate sign_sequence_stops_one_early src/helpers/iface/Provenance.cpp 'if (!_epoch_saved || _seq == 0xFFFFFFFFu) {' 'if (!_epoch_saved || _seq == 0xFFFFFFFEu) {' sim/tests/test_provenance.py::test_the_last_sequence_number_signs_and_the_next_message_says_exhausted
mutate sign_limit_one_byte_short src/helpers/iface/Provenance.cpp 'if (text_len + SIG_MEMBER >= cap) return -1;' 'if (text_len + SIG_MEMBER + 1 >= cap) return -1;' sim/tests/test_provenance.py::test_a_result_that_just_fits_is_signed_and_one_byte_more_is_a_signed_busy
mutate sign_too_large_goes_unsigned src/helpers/iface/Provenance.cpp '  return sign("result", buf, (size_t)n, cap, signer, extra);' '  return n;' sim/tests/test_provenance.py::test_a_result_that_just_fits_is_signed_and_one_byte_more_is_a_signed_busy
mutate deployment_get_judges_the_set_alone src/helpers/iface/DeployAuth.cpp '    if (w.size() + 20 + esc + after + reserve <= DEP_GET_ROOM) {' '    if (esc <= 900) {' sim/tests/test_deployment_authority.py::test_deployment_get_answers_at_every_size_of_set
mutate deployment_get_forgets_the_rotation src/helpers/iface/DeployAuth.cpp 'w.size() + 20 + esc + after + reserve <= DEP_GET_ROOM' 'w.size() + 20 + esc + after <= DEP_GET_ROOM' sim/tests/test_identity_rotate.py::test_a_two_member_deployment_can_be_read_after_a_rotation
mutate lora_write_only_accepted src/helpers/iface/IfaceConfig.cpp '(k->flags & KF_WRITE_ONLY) && h->on_air && h->on_air(h->user)' 'false' $LM::test_a_password_is_refused_over_lora_on_both_paths_and_nothing_is_written
mutate lora_write_only_console_host_not_set src/helpers/iface/ConsoleIface.cpp '[](void* u) { return static_cast<ConsoleIface*>(u)->onLora(); }' 'nullptr' $LM::test_a_password_is_refused_over_lora_on_both_paths_and_nothing_is_written
mutate lora_write_only_companion_host_not_set examples/companion_radio/MeconIface.h '[](void* u) { return static_cast<MeconIface*>(u)->onLora(); }' 'nullptr' $LM::test_a_password_is_refused_over_lora_on_both_paths_and_nothing_is_written
mutate standing_long_period_signed src/helpers/iface/StandingOps.cpp '(uint32_t)(now - s.from_ms) < s.wait_ms' '(int32_t)(now - s.from_ms) < (int32_t)s.wait_ms' $LM::test_a_period_past_a_signed_difference_runs_once_a_period
mutate standing_companion_any_channel examples/companion_radio/MeconIface.cpp '  if (slot >= 0 && slot != m->_lora_bound_slot) return false;' '' $LM::test_a_companion_standing_report_on_another_channel_never_goes_on_the_air
mutate lora_no_region_ops src/helpers/iface/LoraLink.h '"standing.put", "standing.list", "standing.remove", "region.list", "region.put",' '"standing.put", "standing.list", "standing.remove",' "$LM::test_the_region_tree_is_managed_over_lora_with_confirm[repeater]"
mutate lora_hello_past_the_bound src/helpers/iface/ConsoleIface.cpp 'const size_t HELLO_LORA_BUDGET = 700;' 'const size_t HELLO_LORA_BUDGET = 1500;' $LM::test_hello_over_lora_offers_only_what_this_link_carries
mutate region_page_ignores_room src/helpers/iface/RegionOps.cpp '(n == 0 || w.size() + ENTRY_MAX + AFTER <= w.cap())' 'true' $LM::test_a_full_length_region_tree_pages_over_lora
mutate lora_schema_full_pages src/helpers/iface/IfaceConfig.cpp '(n == 0 || !air || w.size() + DEF_MAX + AFTER <= w.cap())' 'true' "$LM::test_the_settings_schema_and_the_deployment_read_arrive_over_lora[repeater]"
mutate lora_deployment_get_full src/helpers/iface/ConsoleIface.cpp '                                                 (self(c)->onLora() ? DeployAuth::LORA_RESERVE : 0));' '                                                 0);' "$LM::test_the_settings_schema_and_the_deployment_read_arrive_over_lora[repeater]"
# --- no answer after the record is written may say that nothing ran (#229)
mutate deploy_marks_failure_answers_busy src/helpers/iface/DeployAuth.cpp '  c.error = "marks";
  return ST_FAILED;' '  c.error = "marks";
  return ST_BUSY;' $DA::test_a_provisioning_whose_marks_cannot_be_saved_is_failed_not_busy $DA::test_an_update_whose_marks_cannot_be_saved_is_failed_not_busy
mutate deploy_duplicate_hides_unsaved_marks src/helpers/iface/DeployAuth.cpp 'return !_dep->marks_dirty || persistMarks();' 'return true;' $DA::test_a_provisioning_whose_marks_cannot_be_saved_is_failed_not_busy
mutate deploy_unread_record_answers_busy src/helpers/iface/DeployAuth.cpp '    return written ? Commit::UNREAD : Commit::NOT_WRITTEN;' '    return Commit::NOT_WRITTEN;' $DA::test_a_record_that_cannot_be_read_back_is_failed_and_may_load_at_the_next_boot $DA::test_an_unlock_secret_that_cannot_be_read_back_is_failed
mutate deploy_failed_record_write_answers_failed src/helpers/iface/DeployAuth.cpp '    return written ? Commit::UNREAD : Commit::NOT_WRITTEN;' '    return Commit::UNREAD;' $DA::test_a_record_that_cannot_be_written_is_busy_and_changes_nothing
