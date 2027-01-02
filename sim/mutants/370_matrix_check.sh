# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The conformance matrix is held to the tests it names, and a run to what each role answered (ci/matrix_check.py, Issue #201)
T370=sim/tests/test_matrix_check.py
mutate matrix_missing_test_passes ci/matrix_check.py 'if test and test not in tests.get(f, ()):' 'if test and f not in tests:' $T370::test_what_the_page_alone_shows
mutate matrix_empty_cell_passes ci/matrix_check.py 'elif c != "n/a" and c != software_cell(r):' 'elif c and c != "n/a" and c != software_cell(r):' $T370::test_what_the_page_alone_shows
mutate matrix_skipped_test_passes ci/matrix_check.py 'any(t["outcome"] != "passed" for t in of_role)' 'any(t["outcome"] == "failed" for t in of_role)' $T370::test_what_only_a_run_shows
mutate matrix_any_role_will_do ci/matrix_check.py 'if ROLES[r.role] in map(role_of, t["kinds"])]' ']' $T370::test_what_only_a_run_shows
mutate matrix_failed_test_answers_for_an_operation ci/matrix_check.py 'if t["outcome"] == "passed":' 'if True:' $T370::test_what_only_a_run_shows
