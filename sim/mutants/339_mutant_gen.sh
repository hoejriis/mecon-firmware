# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The generated mutants (sim/mutant_gen.py, Issue #174): a place not mutated, or a survivor counted as killed, hides a gap
T339=sim/tests/test_mutant_gen.py
mutate gen_board_code_is_mutated sim/mutant_gen.py '" " * len(line) if any(stack) and not word else line' 'line' $T339::test_code_that_only_a_board_builds_has_no_mutants
mutate gen_a_survivor_counts_as_killed sim/mutant_gen.py '        return "survived"
    failed' '        return "killed"
    failed' $T339::test_the_verdict_of_a_unit_run
mutate gen_a_build_error_counts_as_killed sim/mutant_gen.py 'else "invalid"' 'else "killed"' $T339::test_the_verdict_of_a_unit_run
mutate gen_runs_on_failing_clean_tests sim/mutant_gen.py '            return False
    with open(results' '    with open(results' $T339::test_a_run_gives_no_verdict_when_the_clean_tests_fail
mutate gen_leaves_the_mutant_in_the_tree sim/mutant_gen.py '                    f.write(clean)
            print' '                    f.write(m.apply(clean))
            print' $T339::test_a_run_tries_each_mutant_and_restores_the_file
mutate gen_night_never_reaches_a_mutant sim/mutant_gen.py 'rows[n % turns::turns]' 'rows[0::turns]' $T339::test_every_mutant_has_its_night
mutate gen_spot_misses_a_removed_line sim/mutant_gen.py '.update((line - 1, line))' '' $T339::test_a_change_runs_the_mutants_of_the_functions_it_touches
