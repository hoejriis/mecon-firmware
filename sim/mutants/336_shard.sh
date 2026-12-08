# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The suite's shards, split by test on measured times: splitting it must not quietly drop a test, the split must not
# depend on collection order, and the shards must stay even
mutate shard_drops_a_test sim/shard.py '    for t in sorted(ids, key=lambda t: (-times.get(t, default), t)):' '    for t in sorted(ids, key=lambda t: (-times.get(t, default), t))[1:]:' sim/tests/test_shard.py::test_every_test_is_in_exactly_one_shard
mutate shard_one_takes_all sim/shard.py '        i = load.index(min(load))' '        i = 0' sim/tests/test_shard.py::test_no_shard_carries_much_more_than_its_share
mutate shard_order_dependent sim/shard.py '    for t in sorted(ids, key=lambda t: (-times.get(t, default), t)):' '    for t in ids:' sim/tests/test_shard.py::test_the_split_is_the_same_whatever_order_the_tests_were_collected_in
mutate shard_unmeasured_counts_zero sim/shard.py '    default = statistics.median(times.values()) if times else 1.0' '    default = 0.0' sim/tests/test_shard.py::test_an_unmeasured_test_counts_as_the_median
mutate shard_spec_unchecked sim/shard.py '    if count < 1 or not 0 <= index < count:' '    if False:' sim/tests/test_shard.py::test_a_shard_spec_is_checked
mutate shard_by_file sim/shard.py '        out[i].append(t)
        load[i] += times.get(t, default)' '        i = hash(t.split("::")[0]) % count
        out[i].append(t)
        load[i] += times.get(t, default)' sim/tests/test_shard.py::test_a_slow_file_is_spread_over_several_shards
