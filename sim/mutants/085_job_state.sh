# --- Issue #85: job_state names a deferred answer's job state in every operation (OPERATIONS.md 3.1)
mutate job_state_missing_on_config_apply src/helpers/iface/IfaceConfig.cpp '      w.key("job_state"); w.str("awaiting-confirm");
' '' unit:test_iface_config
mutate job_state_missing_on_a_failed_apply src/helpers/iface/IfaceConfig.cpp '      w.key("job_state"); w.str("failed");   // the key every deferred answer has (OPERATIONS.md 3.1)
' '' unit:test_iface_config
mutate job_state_missing_on_an_offer src/helpers/updates/UpdService.cpp '  w.key("job_state"); w.str(jobStateName(s));
' '' sim/tests/test_result_schemas.py::test_the_update_operations_answer_in_their_schemas
mutate state_dropped_from_an_offer src/helpers/updates/UpdService.cpp '  w.key("job_state"); w.str(jobStateName(s));
  w.key("state"); w.str(jobStateName(s));' '  w.key("job_state"); w.str(jobStateName(s));' sim/tests/test_result_schemas.py::test_the_update_operations_answer_in_their_schemas
