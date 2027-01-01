# The main run after a red one, and the board builds of a size-budget change (Issue #211): a job that failed on main runs
# again on the next push, and a changed budget row is measured by the pull request that changes it.
MI=ci/main_inherit.py
MI_T=sim/tests/test_main_inherit.py
CP_T=sim/tests/test_called_plan.py
BP=ci/board_plan.py
BP_T=sim/tests/test_board_plan.py
mutate main_after_red_inherits $MI '    if parent_state != "success":' '    if False:' $MI_T::test_the_push_after_a_red_main_runs_the_full_set
mutate main_after_pending_inherits $MI '    if parent_state != "success":' '    if parent_state == "failure":' $MI_T::test_the_push_after_a_main_run_not_finished_or_not_found_runs_the_full_set
mutate main_after_red_reads_the_pr_gate $MI 'parent, token), MAIN_GATE_CONTEXT)' 'parent, token), GATE_CONTEXT)' $MI_T::test_the_push_after_a_main_run_not_finished_or_not_found_runs_the_full_set
mutate main_after_red_reads_its_own_commit $MI '"HEAD^1")' '"HEAD")' $MI_T::test_the_push_after_a_red_main_runs_the_full_set
mutate main_after_red_plans_no_work ci/called_plan.py 'inherited = result == "subset"' 'inherited = True' $CP_T::test_main_runs_the_simulator_and_the_boards_on_the_push_after_a_red_main
mutate budget_row_not_built $BP 'envs |= set(budget_envs)' 'pass' $BP_T::test_a_budget_row_change_builds_the_pr_set_and_that_env
mutate budget_check_not_built $BP '"ci/main_inherit.py", "ci/size_check.py",
                "ci/size_record.py"' '"ci/main_inherit.py",
                "ci/size_record.py"' $BP_T::test_shared_inputs_build_everything
mutate mutant_leaves_bytecode sim/mutate.sh 'env PYTHONDONTWRITEBYTECODE=1 python3' 'python3' sim/tests/test_mutate_stash.py::test_a_python_mutant_leaves_no_bytecode_for_the_next_one
mutate main_after_red_scopes $MI 'merge_sha == sha, parent)' 'merge_sha == sha)' $MI_T::test_the_scope_mode_is_full_after_a_main_commit_without_a_passed_gate
