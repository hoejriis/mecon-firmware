# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The gate turns a failed `sim` green only when every shard's newest attempt passed (ci/shard_rerun.py, Issue #177)
T339=sim/tests/test_shard_rerun.py
mutate shard_rerun_missing_shard_passes ci/shard_rerun.py 'all(newest.get(i) == "success" for i in range(total))' 'all(s == "success" for s in newest.values())' $T339::test_a_shard_that_did_not_pass_keeps_sim_failed
mutate shard_rerun_any_shard_is_enough ci/shard_rerun.py 'total > 0 and all(' 'total > 0 and any(' $T339::test_a_shard_that_did_not_pass_keeps_sim_failed
mutate shard_rerun_no_shard_passes ci/shard_rerun.py 'return total > 0 and all(' 'return all(' $T339::test_a_run_without_shards_keeps_sim_failed
mutate shard_rerun_reads_the_first_attempt ci/shard_rerun.py 'key=lambda t: -t["id"]' 'key=lambda t: t["id"]' $T339::test_a_later_failure_counts_over_an_earlier_pass
mutate shard_rerun_reads_another_run ci/shard_rerun.py 'if t.get("run_number") != run_number:' 'if False:' $T339::test_another_runs_shards_do_not_count
mutate shard_rerun_passes_a_cancelled_sim ci/shard_rerun.py '.get("result") != "failure"' '.get("result") == "success"' $T339::test_only_a_failed_sim_is_read_again
mutate shard_rerun_hides_a_failed_matrix ci/shard_rerun.py 'or matrix in ("success", NO_MATRIX))' 'or True)' $T339::test_a_matrix_job_that_did_not_pass_keeps_sim_failed
mutate shard_rerun_takes_an_older_matrix ci/shard_rerun.py ' == MATRIX and not newest:' ' == MATRIX:' $T339::test_a_matrix_job_from_before_the_rerun_shard_does_not_count
mutate shard_rerun_misses_the_forges_name ci/shard_rerun.py '(?: \(map\[([^\]]*)\]\))?' '' $T339::test_a_shard_rerun_alone_turns_sim_green
mutate shard_rerun_takes_any_run_for_a_list ci/shard_rerun.py ' if newest and of_list else' ' if newest else' $T339::test_a_list_on_several_shards_has_no_matrix_job_to_ask
mutate shard_rerun_asks_a_list_for_a_matrix ci/shard_rerun.py ' if newest and of_list else' ' if False else' $T339::test_a_list_on_several_shards_has_no_matrix_job_to_ask
