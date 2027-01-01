# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# A head that only merged main reuses its earlier head's simulator and mutant results (ci/reuse_head.py, Issue #221)
T341=sim/tests/test_reuse_head.py
mutate reuse_head_takes_another_change ci/reuse_head.py '        if change(base_of(main, earlier), earlier) != ours:' '        if False:' $T341::test_a_line_slipped_into_the_merge_itself_runs_everything
mutate reuse_head_ignores_what_both_sides_reach ci/reuse_head.py '[f for f in ours if f in theirs]' '[]' $T341::test_a_test_file_both_sides_touch_runs_again
mutate reuse_head_reads_a_failed_head_as_passed ci/reuse_head.py '        if state == "success":' '        if state:' $T341::test_an_earlier_head_that_did_not_pass_runs_everything
mutate reuse_head_ignores_a_full_plan_of_main ci/reuse_head.py '    if theirs == "full":
        return None' '    if theirs == "full":
        return []' $T341::test_a_shared_source_on_main_runs_everything
mutate reuse_head_takes_another_runs_record ci/reuse_head.py '            (s.get("description") or "").startswith("run %s: " % (run_id or "-"))]' '            True]' $T341::test_only_the_record_of_this_run_counts
mutate reuse_head_ignores_the_full_ci_label ci/reuse_head.py '    if env.get("LABELLED") == "true":' '    if False:' $T341::test_a_run_that_wants_everything_or_nothing_reuses_nothing
mutate reuse_head_trusts_a_change_to_its_own_rule ci/reuse_head.py '    if own:' '    if False:' $T341::test_a_change_to_what_decides_reuses_nothing
mutate reuse_head_keeps_a_mutant_whose_test_moved ci/reuse_head.py 't in planned or' '' $T341::test_a_mutant_runs_again_when_main_changed_its_file_or_its_tests
mutate reuse_head_keeps_a_mutant_whose_file_moved ci/reuse_head.py 'if mutate_select.touched(moved, path) or' 'if' $T341::test_a_mutant_runs_again_when_main_changed_its_file_or_its_tests
mutate reuse_head_trusts_a_change_of_main_to_its_rule ci/reuse_head.py 'if set(moved) & set(MACHINERY) else' 'if False else' $T341::test_a_change_on_main_to_what_decides_reuses_nothing
mutate reuse_head_error_reads_as_reused ci/reuse_head.py '"sim": None, "mutants": names}[what]' '"sim": [], "mutants": []}[what]' $T341::test_an_error_reuses_nothing
mutate reuse_head_ignores_a_role_main_changed ci/reuse_head.py '    run = boots.both(ours, theirs, known) if known else [f' '    run = [f' $T341::test_a_test_of_a_role_the_other_side_plans_runs_again
mutate reuse_head_keeps_a_mutant_of_a_role_main_changed ci/reuse_head.py 'has_role(theirs) and any(' 'False and any(' $T341::test_a_mutant_runs_again_when_main_changed_a_role_its_test_boots
mutate reuse_head_runs_more_than_the_plan ci/reuse_head.py 'return None if sim_plan.estimate(run, times, known) > sim_plan.estimate(ours, times, known) else run' 'return run' $T341::test_the_rerun_is_never_longer_than_the_pull_requests_own_plan
mutate reuse_head_sim_does_not_read_the_roles ci/reuse_head.py 'if known is None and (has_role(ours) or has_role(theirs)):' 'if False:' $T341::test_the_sim_command_reads_the_roles_itself
mutate reuse_head_mutants_does_not_read_the_roles ci/reuse_head.py 'if known is None and has_role(theirs):' 'if False:' $T341::test_the_mutants_command_reads_the_roles_itself
