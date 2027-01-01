# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The plan of a pull request (ci/sim_plan.py) and the roles each test boots (sim/boots.py, Issue #171): a role or a rule
# left out is a test the pull request skips
mutate boots_ignores_imported_helpers sim/boots.py '                    todo.append(target)' '                    pass' sim/tests/test_boots.py::test_a_helper_of_another_test_file
mutate boots_ignores_fixtures sim/boots.py '                names.add(x.arg)   # a fixture is used by naming it as an argument' '                pass' sim/tests/test_boots.py::test_a_kind_named_by_a_helper_a_fixture_or_a_constant
mutate boots_ignores_the_body_of_a_parametrized_test sim/boots.py 'return frozenset(body | (own or listed))' 'return frozenset(own or listed or body)' sim/tests/test_boots.py::test_a_parameter_boots_its_own_kind_and_the_bodys
mutate boots_unreadable_test_boots_nothing sim/boots.py '            return frozenset(ROLES)' '            return frozenset()' sim/tests/test_boots.py::test_a_test_that_cannot_be_read_boots_every_role
mutate boots_guard_off sim/tests/conftest.py '        _boots().check(_rel(request.node), kind)   # the plan would run this test for this role' '        pass' sim/tests/test_boots.py::test_the_nodes_fixture_checks_every_boot
mutate boots_plan_ignores_roles sim/boots.py 'return file in entries or any("role=" + r in entries for r in boots.roles(test_id))' 'return file in entries' sim/tests/test_boots.py::test_a_plan_selects_its_files_and_its_roles
mutate plan_role_change_skips_its_tests ci/sim_plan.py '                got |= {"role=" + r for r in names} | set(sim_areas.ROLE_SHARED_TESTS)' '                got |= set(sim_areas.ROLE_SHARED_TESTS)' sim/tests/test_sim_areas.py::test_a_role_change_runs_the_tests_that_boot_the_role
mutate plan_schema_skips_built_names ci/sim_plan.py 'if base in text or BUILT_SCHEMA_NAME.search(text)}' 'if base in text}' sim/tests/test_sim_plan.py::test_a_contract_schema_runs_the_tests_that_load_it
mutate plan_mutants_skip_their_tests ci/sim_plan.py '{t for t in topics.get(c, ()) if t in tests}' 'set()' sim/tests/test_sim_plan.py::test_a_mutant_topic_runs_the_tests_its_mutants_name
mutate plan_one_shard_for_every_list ci/sim_plan.py 'math.ceil(estimate(entries, times) / limit)' '1' sim/tests/test_sim_plan.py::test_a_list_gets_the_shards_its_time_needs_up_to_a_full_runs
mutate areas_role_owns_a_shared_source ci/sim_areas.py '("examples/simple_sensor/",)' '("examples/simple_sensor/", "src/helpers/IdentityStore.cpp")' sim/tests/test_sim_areas.py::test_every_file_has_one_answer
mutate areas_built_source_said_not_built ci/sim_areas.py '"src/helpers/NrfFlashWords.cpp", "src/helpers/RTC_RX8130CE.cpp",' '"src/helpers/NrfFlashWords.cpp", "src/helpers/RTC_RX8130CE.cpp", "src/helpers/RxDelay.h",' sim/tests/test_sim_areas.py::test_every_file_has_one_answer
# what a plan's build compiles (Issue #257): a program left out is a test that cannot run
T337P=sim/tests/test_sim_programs.py
mutate programs_keeps_only_one_of_a_tests_kinds sim/boots.py '                got |= kinds_of_test' '                got |= set(sorted(kinds_of_test)[:1])' $T337P::test_a_one_file_selection_builds_only_its_programs
mutate programs_skips_an_unmapped_test sim/boots.py '                if kinds_of_test is None:
                    return None' '                if kinds_of_test is None:
                    continue' $T337P::test_an_unmapped_test_builds_all
mutate programs_misses_bin_walked sim/boots.py '    return named > literal' '    return False' $T337P::test_a_program_started_from_harness_bin_counts
mutate programs_of_a_doubtful_line_are_none ci/sim_plan.py '        if len(words) < 3 or words[0] != "files":
            return "all"' '        if len(words) < 3 or words[0] != "files":
            return "none"' $T337P::test_the_plans_line_decides_what_is_built
mutate programs_guard_off sim/boots.py '        assert read is None or kind in read, (' '        assert True, (' $T337P::test_a_boot_of_a_kind_the_reading_missed_fails
mutate programs_fixture_asks_for_every_program sim/tests/conftest.py 'if (built or "all") == "all" or "sim_" + kind in built.split()}' 'if True}' $T337P::test_a_planned_run_asks_only_for_the_programs_it_built
mutate programs_guard_holds_a_boot_to_its_id sim/boots.py '        read = self.started(test_id.partition("[")[0])' '        read = self.started(test_id)' $T337P::test_an_id_that_names_another_kind_does_not_hide_the_one_booted
mutate programs_guard_on_a_full_build sim/boots.py '        if os.environ.get("SIM_PROGRAMS") in (None, "", "all"):' '        if False:' $T337P::test_a_boot_of_a_kind_the_reading_missed_fails
mutate programs_miss_the_modules_parametrize sim/boots.py '                    marks = fn.decorator_list + self.defs[module].get("pytestmark", [])' '                    marks = fn.decorator_list' $T337P::test_every_collected_tests_file_builds_what_the_test_boots
