# Result schemas of standing.*, report.now and job.ack (docs/contract/schema/), and the checker's own bounds
RS=sim/tests/test_result_schemas.py
mutate standing_removed_false src/helpers/iface/StandingOps.cpp '      w.key("removed"); w.boolean(true);' '      w.key("removed"); w.boolean(false);' "$RS::test_standing_and_report_now_answer_in_their_schemas[repeater]"
# a report.now soon after a boot is held, with no seq by design: the test that drops it must have room
mutate report_now_without_seq src/helpers/iface/StandingOps.cpp '  w.key("seq"); w.unum(seq);' '' "sim/tests/test_lora_management.py::test_a_report_now_with_room_answers_the_seq_the_report_carries[repeater]"
mutate job_ack_extra_key src/helpers/iface/JobService.cpp '  c.out->key("acked"); c.out->boolean(true);' '  c.out->key("acked"); c.out->boolean(true); c.out->key("x"); c.out->num(1);' "$RS::test_job_confirm_cancel_and_ack_answer_in_their_schemas"
mutate checker_ignores_maxlength tools/mecon_schema.py '    if isinstance(value, str) and "maxLength" in schema and len(value) > schema["maxLength"]:' '    if False:' "$RS::test_the_checker_enforces_every_keyword_the_schemas_use"
mutate checker_ignores_maximum tools/mecon_schema.py '    if _is(value, "number") and "maximum" in schema and value > schema["maximum"]:' '    if False:' "$RS::test_the_checker_enforces_every_keyword_the_schemas_use"
mutate checker_passes_unknown tools/mecon_schema.py '    errs = ["%s: the checker does not know %s" % (path, k) for k in schema if k not in KNOWN]' '    errs = []' "$RS::test_the_checker_enforces_every_keyword_the_schemas_use"
mutate server_schema_drifts src/helpers/iface/IfaceConfig.cpp '  {"advert.interval", K_INT, 0, 240, nullptr, KF_WRITABLE, 0, "get advert.interval", F_WHOLE,' '  {"advert.interval", K_INT, 0, 241, nullptr, KF_WRITABLE, 0, "get advert.interval", F_WHOLE,' "sim/tests/test_device_interface_server.py::test_the_recorded_server_schema_is_what_the_firmware_answers[repeater-plain_repeater]"
mutate status_deployment_renamed src/helpers/deployment/DepState.cpp '    w.key("blocked_members"); w.unum((uint32_t)s->blocked);' '    w.key("blocked"); w.unum((uint32_t)s->blocked);' "$RS::test_status_reports_the_deployment_in_its_schema_healthy_and_corrupt"
mutate deployment_reset_names_wrong src/helpers/iface/DeployAuth.cpp '  if (had_marks) w.str("marks");' '  if (had_marks) w.str("mark");' "$RS::test_the_deployment_operations_answer_in_their_schemas"
mutate update_offer_next_wrong src/helpers/updates/UpdService.cpp '  w.key("next"); w.unum(0);' '  w.key("next"); w.unum(1);' "$RS::test_the_update_operations_answer_in_their_schemas"
mutate unbind_removed_missing src/helpers/iface/MgmtChannel.cpp '    w.key("removed"); w.boolean(remove);' '' "$RS::test_the_management_channel_changes_answer_in_their_schemas"
mutate rotate_kept_missing src/helpers/iface/SharedOps.h '    w.key("kept"); w.beginArray();' '    w.key("left"); w.beginArray();' "$RS::test_identity_rotate_and_rotation_answer_in_their_schemas"
# The table the Companion and the servers share (src/helpers/iface/SharedOps.h, Issue #173)
SO=sim/tests/test_shared_ops.py
mutate transport_table_not_searched src/helpers/iface/IfaceDispatch.cpp '    if (strcmp(_more[i].name, name) == 0) return &_more[i];' '' "$SO"
mutate shared_op_answers_another src/helpers/iface/SharedOps.h '{"job.list", opJobList,' '{"job.list", opJobGet,' "$SO"
mutate offer_never_is_listed src/helpers/iface/SharedOps.h '(op.offer != OFFER_NEVER && m->offers(op.offer))' 'm->offers(op.offer) || op.offer == OFFER_NEVER' "$SO"
