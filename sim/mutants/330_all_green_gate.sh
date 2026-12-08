# The required merge check (ci/all_green_gate.py): every rule of the verdict and the settle wait before a pass.
AG=ci/all_green_gate.py
AG_T=sim/tests/test_all_green_gate.py
mutate all_green_failure_counts_ok $AG 'OK = {"success", "skipped", "neutral"}' 'OK = {"success", "skipped", "neutral", "failure"}' $AG_T::test_red_on_one_failure
mutate all_green_first_check_run_wins $AG 'if c["name"] not in latest or c["id"] > latest[c["name"]]["id"]:' 'if c["name"] not in latest:' $AG_T::test_a_rerun_that_succeeded_replaces_the_earlier_failure
mutate all_green_running_check_counts_done $AG 'if c["status"] != "completed":' 'if False:' $AG_T::test_waits_while_anything_runs
mutate all_green_failed_workflow_ignored $AG 'elif r["conclusion"] not in OK:' 'elif False:' $AG_T::test_a_workflow_that_failed_before_any_job_is_red
mutate all_green_counts_itself $AG 'if c["name"] in IGNORED_CHECKS:' 'if False:' $AG_T::test_the_gate_itself_never_counts
mutate all_green_running_beats_red $AG 'if red:' 'if False:' $AG_T::test_red_wins_over_still_running
mutate all_green_no_settle $AG 'return max(0.0, oldest + settle - now)' 'return 0' $AG_T::test_a_pass_waits_until_the_oldest_run_has_settled
mutate all_green_edits_a_check_run $AG 'return api("POST", "/repos/%s/check-runs" % repo, body)' 'return api("PATCH", "/repos/%s/check-runs/%d" % (repo, 5), body)' $AG_T::test_every_verdict_is_a_new_check_run_never_an_edit
mutate all_green_conclusion_dropped $AG '        body["conclusion"] = conclusion' '        pass' $AG_T::test_every_verdict_is_a_new_check_run_never_an_edit
