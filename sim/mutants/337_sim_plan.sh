# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The plan of a pull request (ci/sim_plan.py) and the roles each test boots (sim/boots.py, Issue #171): a role or a rule
# left out is a test the pull request skips
mutate boots_ignores_imported_helpers sim/boots.py '                    todo.append(target)' '                    pass' sim/tests/test_boots.py::test_a_helper_of_another_test_file
mutate boots_ignores_fixtures sim/boots.py '                names.add(x.arg)   # a fixture is used by naming it as an argument' '                pass' sim/tests/test_boots.py::test_a_kind_named_by_a_helper_a_fixture_or_a_constant
mutate boots_ignores_the_body_of_a_parametrized_test sim/boots.py 'for k in body | (own or listed))' 'for k in (own or listed or body))' sim/tests/test_boots.py::test_a_parameter_boots_its_own_kind_and_the_bodys
mutate boots_unreadable_test_boots_nothing sim/boots.py '            return frozenset(ROLES)' '            return frozenset()' sim/tests/test_boots.py::test_a_test_that_cannot_be_read_boots_every_role
mutate boots_guard_off sim/tests/conftest.py '        _boots().check(_rel(request.node), kind)   # the plan would run this test for this role' '        pass' sim/tests/test_boots.py::test_the_nodes_fixture_checks_every_boot
mutate boots_plan_ignores_roles sim/boots.py 'return file in entries or any("role=" + r in entries for r in boots.roles(test_id))' 'return file in entries' sim/tests/test_boots.py::test_a_plan_selects_its_files_and_its_roles
mutate plan_role_change_skips_its_tests ci/sim_plan.py '                got |= {"role=" + r for r in names} | set(sim_areas.ROLE_SHARED_TESTS)' '                got |= set(sim_areas.ROLE_SHARED_TESTS)' sim/tests/test_sim_areas.py::test_a_role_change_runs_the_tests_that_boot_the_role
mutate plan_schema_skips_built_names ci/sim_plan.py 'if base in text or BUILT_SCHEMA_NAME.search(text)}' 'if base in text}' sim/tests/test_sim_plan.py::test_a_contract_schema_runs_the_tests_that_load_it
mutate plan_mutants_skip_their_tests ci/sim_plan.py '{t for t in topics.get(c, ()) if t in tests}' 'set()' sim/tests/test_sim_plan.py::test_a_mutant_topic_runs_the_tests_its_mutants_name
mutate plan_one_shard_for_every_list ci/sim_plan.py 'math.ceil(estimate(entries, times) / limit)' '1' sim/tests/test_sim_plan.py::test_a_list_gets_the_shards_its_time_needs_up_to_a_full_runs
mutate areas_role_owns_a_shared_source ci/sim_areas.py '("examples/simple_sensor/",)' '("examples/simple_sensor/", "src/helpers/IdentityStore.cpp")' sim/tests/test_sim_areas.py::test_every_file_has_one_answer
mutate areas_built_source_said_not_built ci/sim_areas.py '"src/helpers/NrfFlashWords.cpp", "src/helpers/RTC_RX8130CE.cpp",' '"src/helpers/NrfFlashWords.cpp", "src/helpers/RTC_RX8130CE.cpp", "src/helpers/RxDelay.h",' sim/tests/test_sim_areas.py::test_every_file_has_one_answer
