# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The heavy jobs run on an approved head and the gate is red until they did (ci/heavy_gate.py, Issue #172)
T338=sim/tests/test_heavy_gate.py
mutate heavy_gate_green_without_the_heavy_jobs ci/heavy_gate.py '    if not heavy and code:' '    if False:' $T338::test_the_verdict
mutate heavy_gate_counts_an_older_heads_approval ci/heavy_gate.py 'r.get("commit_id") != head or ' '' $T338::test_what_approves_a_head
mutate heavy_gate_counts_a_dismissed_approval ci/heavy_gate.py 'r.get("dismissed") or ' '' $T338::test_what_approves_a_head
mutate heavy_gate_ignores_a_later_change_request ci/heavy_gate.py 'r["id"] > latest[who][0]' 'r["state"] == "APPROVED"' $T338::test_what_approves_a_head
mutate heavy_gate_ignores_a_failed_job ci/heavy_gate.py '    if bad:' '    if False:' $T338::test_a_failed_heavy_job_reds_the_gate_after_an_approval
mutate heavy_gate_idle_review_is_green ci/heavy_gate.py 'return gate == "success", "this' 'return True, "this' $T338::test_the_verdict
mutate heavy_gate_review_posts_no_verdict ci/heavy_gate.py '    if review and not idle:' '    if False:' $T338::test_the_heavy_jobs_run_once_on_the_approved_head
mutate heavy_gate_runs_again_on_a_second_approval ci/heavy_gate.py '(gate == "success" or allowed is False)' '(allowed is False)' $T338::test_who_starts_the_heavy_jobs
mutate heavy_gate_called_work_ignores_the_record ci/called_plan.py 'unit_state, heavy is not False)' 'unit_state)' sim/tests/test_called_plan.py::test_a_called_workflow_obeys_the_record_of_its_own_run
mutate heavy_gate_counts_an_outsiders_approval ci/heavy_gate.py 'not r.get("official") or ' '' $T338::test_what_approves_a_head
# One run does the heavy jobs of a head (Issue #227)
mutate heavy_gate_repeats_the_set ci/heavy_gate.py '    if done and allowed is not False:' '    if False:' $T338::test_a_second_run_of_a_head_starts_no_heavy_job
mutate heavy_gate_repeats_a_failed_set ci/heavy_gate.py '"success", "failure")   # states' '"success")   # states' $T338::test_a_second_run_of_a_head_starts_no_heavy_job
mutate heavy_gate_counts_a_cancelled_run ci/heavy_gate.py 'if run.get("status") not in STANDS:' 'if False:' $T338::test_an_earlier_run_that_left_them_undone_does_not_count
mutate heavy_gate_counts_a_run_without_unit_tests ci/heavy_gate.py 'return "failure" not in [' 'return True or [' $T338::test_an_earlier_run_whose_unit_tests_failed_does_not_count
mutate heavy_gate_counts_a_run_that_waited ci/heavy_gate.py 'run (\d+): %s" % RUN' 'run (\d+): .*"' $T338::test_a_head_that_waited_gets_its_jobs_from_the_approval
mutate heavy_gate_rerun_by_hand_does_nothing ci/heavy_gate.py 'if run_id is None or deciding and recorded(statuses, self.run_id) is not None:' 'if run_id is None:' $T338::test_a_failed_heavy_job_reds_the_gate_after_an_approval
mutate heavy_gate_idle_push_run_is_green ci/heavy_gate.py 'or (None,))[0]' 'and ("success",))[0]' $T338::test_a_second_run_of_a_head_starts_no_heavy_job
