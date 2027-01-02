# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# A simulator run takes the fewest jobs that stay within the time limits (ci/sim_pack.py, Issue #249)
T351=sim/tests/test_sim_pack.py
mutate sim_pack_stops_one_shard_early ci/sim_pack.py '    return n
' '    return max(1, n - 1)
' $T351::test_a_suite_that_grows_gets_another_shard
mutate sim_pack_leaves_a_tiny_job ci/sim_pack.py 'max(times.values()) + FLOOR_S)' 'max(times.values()))' $T351::test_what_is_left_beside_a_long_test_joins_it_when_it_is_too_little_for_a_job
mutate sim_pack_packs_to_the_limit ci/sim_pack.py 'TARGET_S = 36 * 60' 'TARGET_S = LIMIT_S' $T351::test_the_full_suite_stays_within_the_limits_on_a_busy_host
mutate sim_pack_small_run_waits_for_a_build ci/sim_pack.py '        own_build = sum(times.values()) <= OWN_BUILD_S' '        own_build = False' $T351::test_a_small_selection_is_one_job_that_builds_for_itself
mutate sim_pack_takes_any_plan ci/sim_pack.py '    if mode not in ("full", "none", "files", "args") or bool(files.strip()) != (mode == "files"):' '    if False:' $T351::test_an_unknown_plan_is_refused
mutate sim_pack_loses_the_nightly_lane ci/sim_pack.py '"nightly": nightly,' '"nightly": False,' $T351::test_a_full_run_shares_one_build_and_carries_its_lane
mutate sim_pack_no_end ci/sim_pack.py '    while n < enough and max(' '    while max(' $T351::test_the_count_ends_when_the_split_spreads_nothing
mutate sim_pack_bound_too_low ci/sim_pack.py 'math.ceil(sum(times.values()) / FLOOR_S))' 'math.ceil(sum(times.values()) / FLOOR_S) // 4 + 1)' $T351::test_the_bound_on_the_count_never_leaves_a_shard_over_the_target
mutate sim_pack_one_job_for_every_list ci/sim_pack.py '        own_build = sum(times.values()) <= OWN_BUILD_S' '        own_build = True' $T351::test_a_list_takes_the_jobs_its_own_tests_need
mutate sim_pack_list_packed_as_the_suite ci/sim_pack.py '        times = sim_plan.planned(files.split(), times)' '        pass' $T351::test_a_list_takes_the_jobs_its_own_tests_need
mutate sim_pack_list_not_said ci/sim_pack.py '**({"list": True} if mode == "files" else {})' '**{}' $T351::test_a_list_takes_the_jobs_its_own_tests_need
W351=.github/workflows/sim-tests.yml
mutate sim_pack_skips_the_build_job $W351 "    if: needs.plan.outputs.mode != 'none'
    # no work: on" "    if: needs.plan.outputs.build != 'none'
    # no work: on" $T351::test_no_job_the_shards_need_is_skipped_when_there_is_work
mutate sim_pack_no_test_run_passes $W351 'ran none"; exit 1 ;;' 'ran none" ;;' $T351::test_a_planned_run_that_ran_no_test_fails
