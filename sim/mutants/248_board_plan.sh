# The boards a pull request builds (ci/board_plan.py, Issue #248): a plan that builds too little passes without a build to show it.
mutate board_plan_role_left_out ci/board_plan.py '            roles |= set(ROLES[role])' '            pass' sim/tests/test_board_plan.py
mutate board_plan_shared_source_builds_the_role_only ci/board_plan.py '    envs |= set(SHARED_SET) if shared else roles' '    envs |= roles or set(SHARED_SET if shared else ())' sim/tests/test_board_plan.py
mutate board_plan_loader_not_reached ci/board_plan.py '            if c in LOADER_SHARED:' '            if False:' sim/tests/test_board_plan.py
mutate board_plan_budget_rows_ignored ci/board_plan.py '            envs |= set(budget_envs)' '            pass' sim/tests/test_board_plan.py
mutate board_plan_stack_env_dropped ci/board_plan.py '             "WioTrackerL1_companion_radio_usb", "WioTrackerL1_companion_radio_ble"]' '             "WioTrackerL1_companion_radio_ble"]' sim/tests/test_board_plan.py
mutate board_plan_ini_change_taken_for_native ci/board_plan.py '    return boards(base_text) == boards(head_text)' '    return True' sim/tests/test_board_plan.py
