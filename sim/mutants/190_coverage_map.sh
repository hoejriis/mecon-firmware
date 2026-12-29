# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The measured coverage map (ci/sim_coverage_map.py, Issue #190): a source counted for a test that never ran it, or a test
# whose nodes ran nothing dropped from the lists, would make the selection that reads the map miss tests.
T190=sim/tests/test_sim_coverage_map.py
mutate cov_unexecuted_source_counted ci/sim_coverage_map.py 'line.get("count", 0) > 0' 'line.get("count", 0) >= 0' $T190::test_a_source_counts_only_when_a_line_of_it_ran
mutate cov_source_given_every_test ci/sim_coverage_map.py 'sources.setdefault(s, set()).add(test)' 'sources.setdefault(s, set()).update(per_test)' $T190::test_each_source_lists_the_test_files_that_ran_it_and_no_other
mutate cov_quiet_test_dropped ci/sim_coverage_map.py '"tests": sorted(per_test)' '"tests": sorted(t for t, s in per_test.items() if s)' $T190::test_a_test_file_whose_nodes_ran_nothing_is_listed_not_dropped
mutate cov_toolchain_file_kept ci/sim_coverage_map.py 'rel.startswith(".." + os.sep) or ' '' $T190::test_files_outside_the_repository_and_its_build_are_dropped
mutate cov_one_dir_for_all_tests sim/harness.py 'return os.path.join(os.path.abspath(root), name)' 'return os.path.abspath(root)' $T190::test_a_node_writes_its_counts_under_its_test_files_directory
# Fetching the map for a pull request (ci/sim_coverage_fetch.py, Issue #191): a stale map or an API error must give no map.
T191=sim/tests/test_sim_coverage_fetch.py
mutate covfetch_stale_map_used ci/sim_coverage_fetch.py 'if age > datetime.timedelta(days=MAX_AGE_DAYS):' 'if False:' $T191::test_a_stale_map_is_no_map
mutate covfetch_error_is_a_map ci/sim_coverage_fetch.py '        return None, "no map (%s)" % type(e).__name__' '        return {}, "no map"' $T191::test_no_branch_or_file_an_api_error_or_bad_json_is_no_map
mutate cov_unpaired_counts_read_as_nothing ci/sim_coverage_map.py '        if counts and not files:' '        if False:' $T190::test_counts_without_their_notes_are_skipped_but_none_paired_at_all_stops
