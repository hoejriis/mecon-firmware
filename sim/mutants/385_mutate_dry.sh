# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The dry check says why the tests that the mutants name do not collect (sim/dry_report.py, Issue #219)
T385=sim/tests/test_mutate_dry.py
mutate mutate_dry_hides_the_import_error sim/dry_report.py 'said += broken + [' 'said += [' $T385::test_an_import_error_is_shown_with_its_file_and_not_called_a_missing_id
mutate mutate_dry_hides_the_missing_id sim/dry_report.py 'said += missing + [' 'said += [' $T385::test_a_missing_test_id_is_named
mutate mutate_dry_hides_another_failure sim/dry_report.py 'lines[-LINES:] + [' '[' $T385::test_a_failure_of_another_kind_shows_the_end_of_pytests_output
