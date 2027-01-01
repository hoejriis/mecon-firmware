# The main run after a red one, and the board builds of a size-budget change (Issue #211): a job that failed on main runs
# again on the next push, and a changed budget row is measured by the pull request that changes it.
MI=ci/main_inherit.py
MI_T=sim/tests/test_main_inherit.py
CP_T=sim/tests/test_called_plan.py
BP=ci/board_plan.py
BP_T=sim/tests/test_board_plan.py
mutate main_after_red_inherits $MI 'red = parent_state != "success"' 'red = False' $MI_T::test_the_push_after_a_red_main_runs_the_full_set
mutate main_after_pending_inherits $MI 'red = parent_state != "success"' 'red = parent_state == "failure"' $MI_T::test_the_push_after_a_main_run_not_finished_or_not_found_runs_the_full_set
mutate main_after_red_reads_the_pr_gate $MI 'parent, token), MAIN_GATE_CONTEXT)' 'parent, token), GATE_CONTEXT)' $MI_T::test_the_push_after_a_main_run_not_finished_or_not_found_runs_the_full_set
mutate main_after_red_reads_its_own_commit $MI '"HEAD^1")' '"HEAD")' $MI_T::test_the_push_after_a_red_main_runs_the_full_set
mutate main_after_red_plans_no_work ci/called_plan.py 'inherited = result == "subset"' 'inherited = True' $CP_T::test_main_runs_the_simulator_and_the_boards_on_the_push_after_a_red_main
mutate budget_row_not_built $BP 'envs |= set(budget_envs)' 'pass' $BP_T::test_a_budget_row_change_builds_the_pr_set_and_that_env
mutate budget_check_not_built $BP '"ci/main_inherit.py", "ci/size_check.py",
                "ci/size_record.py"' '"ci/main_inherit.py",
                "ci/size_record.py"' $BP_T::test_shared_inputs_build_everything
mutate mutant_leaves_bytecode sim/mutate.sh 'env PYTHONDONTWRITEBYTECODE=1 python3' 'python3' sim/tests/test_mutate_stash.py::test_a_python_mutant_leaves_no_bytecode_for_the_next_one
mutate main_after_red_scopes $MI 'merge_sha == sha, parent, passed)' 'merge_sha == sha)' $MI_T::test_the_scope_mode_is_full_after_main_commits_none_of_which_passed
# After a main run that did not pass, the scoped run covers every commit since the last that did (Issue #264)
mutate main_walk_drops_the_walked_files $MI 'union |= set(names(commit + "^", commit))' 'pass' $MI_T::test_a_red_parent_is_scoped_over_its_files_and_this_commits
mutate main_walk_passes_the_bound $MI '"--max-count=%d" % (WALK_LIMIT + 1)' '"--max-count=%d" % (WALK_LIMIT + 2)' $MI_T::test_no_passed_commit_within_the_bound_is_full
mutate main_walk_takes_a_pending_commit $MI 'MAIN_GATE_CONTEXT) == "success":' 'MAIN_GATE_CONTEXT) != "failure":' $MI_T::test_every_commit_since_the_passed_one_is_in_the_union
mutate main_walk_keeps_the_new_budget_base $MI 'write_scope(files, head, passed or sha + "^")' 'write_scope(files, head, sha + "^")' $MI_T::test_a_budget_row_changed_by_a_red_commit_is_compared_with_the_passed_one
mutate main_walk_drops_what_main_brought $MI 'union |= set(names(walked_head, commit))' 'pass' $MI_T::test_what_main_brought_under_a_walked_pull_request_is_planned
mutate main_walk_takes_any_pull_request $MI 'if merge_sha != commit:' 'if False:' $MI_T::test_a_walked_commit_without_a_pull_request_is_full
