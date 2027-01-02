# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# A flaky test is left out of CI, runs at night, and is counted back in (sim/quarantine.txt, Issue #177)
T177=sim/tests/test_quarantine.py
C177=sim/tests/conftest.py
mutate quarantine_typo_is_skipped sim/quarantine.py '            if not m:
                raise ValueError(' '            if not m:
                continue
                raise ValueError(' $T177::test_a_list_is_read_and_its_mistakes_are_refused
mutate quarantine_shares_an_issue sim/quarantine.py 'if test in out or issue in out.values():' 'if test in out:' $T177::test_a_list_is_read_and_its_mistakes_are_refused
mutate quarantine_failed_night_keeps_the_count sim/quarantine.py '        elif " did not run tonight" not in text:' '        elif False:' $T177::test_the_nights_in_a_row_are_counted_from_the_nightlys_own_comments
mutate quarantine_one_case_is_enough sim/quarantine.py '    if "failed" in results:' '    if "failed" in results and "passed" not in results:' $T177::test_a_night_is_passed_only_when_every_case_that_ran_passed
mutate quarantine_leaves_out_by_default $C177 'addoption("--quarantine", default="run"' 'addoption("--quarantine", default="leave-out"' $T177::test_by_default_a_quarantined_test_runs_and_fails_as_any_other
mutate quarantine_hides_any_failure $C177 '    if issue and rep.failed and' '    if rep.failed and' $T177::test_the_night_still_fails_for_a_test_that_is_not_listed
mutate quarantine_says_nothing $C177 'terminalreporter.write_line("left out, in quarantine' 'str("left out, in quarantine' $T177::test_ci_leaves_them_out_and_says_so
mutate quarantine_nothing_run_passes $C177 'ExitCode.NO_TESTS_COLLECTED and session.config.sim_left_out:' 'ExitCode.NO_TESTS_COLLECTED:' $T177::test_a_plan_of_quarantined_tests_alone_passes_and_an_empty_one_does_not
mutate quarantine_moves_the_split $C177 '    _keep_shard(config, items)
    yield   # pytest'"'"'s own -k and -m
    _leave_out_quarantined(config, items)' '    _leave_out_quarantined(config, items)
    _keep_shard(config, items)
    yield' $T177::test_a_list_moves_no_other_test_between_shards
mutate quarantine_night_reads_no_failure ci/night_sim.py 'skipped.get("type") == "pytest.xfail"' 'False' $T177::test_the_night_runs_them_and_only_reports
mutate quarantine_by_hand_comments ci/night_sim.py '        if event == "schedule":
            path' '        if True:
            path' $T177::test_a_scheduled_night_comments_and_a_run_by_hand_only_prints
mutate quarantine_proves_a_row ci/matrix_check.py '    run = {tid: t for tid, t in run.items() if quarantine.function(tid) not in quarantined}' '' $T177::test_a_line_in_or_out_cannot_fail_the_next_full_run
mutate quarantine_line_runs_the_suite ci/sim_plan.py ' and c != QUARANTINE)' ')' $T177::test_a_line_in_or_out_plans_the_lists_own_check_only
W177=.github/workflows/sim-tests.yml
mutate quarantine_ci_runs_them $W177 "'report' || 'leave-out' }}" "'report' || 'run' }}" $T177::test_the_workflow_reports_at_night_and_leaves_out_in_ci
mutate quarantine_counts_a_quote sim/quarantine.py '        if not text.startswith(start):' '        if start not in text:' $T177::test_the_nights_in_a_row_are_counted_from_the_nightlys_own_comments
mutate quarantine_counts_a_rerun sim/quarantine.py '        if commit in text:' '        if False:' $T177::test_a_night_reported_twice_counts_once
mutate quarantine_lost_shard_passes sim/quarantine.py '    if missing:' '    if False:' $T177::test_the_night_runs_them_and_only_reports
mutate quarantine_no_run_is_a_hang ci/night_sim.py ' and any(r is not None for r in results.values())' '' $T177::test_the_night_runs_them_and_only_reports
mutate quarantine_requires_its_operation ci/matrix_check.py 'if op not in not_judged and role' 'if role' $T177::test_a_line_in_or_out_cannot_fail_the_next_full_run
mutate quarantine_ignores_helpers ci/matrix_check.py 'if not named_in(op) or named_in(op) & files}' 'if named_in(op) & files}' $T177::test_a_line_in_or_out_cannot_fail_the_next_full_run
mutate quarantine_judges_nothing ci/matrix_check.py 'if not named_in(op) or named_in(op) & files}' '}' $T177::test_a_line_in_or_out_cannot_fail_the_next_full_run
