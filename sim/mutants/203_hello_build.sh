# hello's commit, image hash and board address (Issue #203): what is reported, and where it is not
T=sim/tests/test_hello_build.py
mutate hello_mac_over_the_broker_console src/helpers/iface/ConsoleIface.cpp 'writeHelloBuild(w, m->updates(), !m->onBroker());' 'writeHelloBuild(w, m->updates(), true);' "$T::test_a_repeaters_broker_gets_the_build_but_not_the_boards_address"
mutate hello_mac_over_every_link examples/companion_radio/MeconIface.cpp 'writeHelloBuild(w, m->updates(), m->curLinkIsCable());' 'writeHelloBuild(w, m->updates(), true);' "$T::test_a_broker_gets_the_build_but_not_the_boards_address"
mutate hello_build_over_lora_console src/helpers/iface/ConsoleIface.cpp 'if (!lora && next < 0) {   // the build' 'if (next < 0) {   // the build' "$T::test_hello_over_lora_leaves_all_three_out"
mutate hello_build_over_lora_companion examples/companion_radio/MeconIface.cpp 'if (!lora && next < 0) {   // the build' 'if (next < 0) {   // the build' "$T::test_hello_over_lora_leaves_all_three_out"
mutate hello_application_hash_attests src/helpers/updates/UpdSlot.cpp 'if (slotIsDfuBoard()) return false;   // as the nRF52: what' '// as the nRF52: what' "$T::test_a_board_whose_bootloader_installs_reports_its_application_but_attests_no_hash"
mutate hello_no_hash_on_a_dfu_board src/helpers/updates/UpdService.cpp '  else _app_known = applicationHash(_app_sha);' '' "$T::test_a_board_whose_bootloader_installs_reports_its_application_but_attests_no_hash"
mutate hello_commit_in_gits_own_length bin/mecon_version.py 'return s[:12] if' 'return s[:7] if' sim/tests/test_mecon_version.py::test_build_script_defines_the_describe_string_for_tag_dev_dirty_and_no_git
mutate hello_build_takes_the_lists_room_console src/helpers/iface/ConsoleIface.cpp '    if (helloBuildNeedsPage(' '    if (false && helloBuildNeedsPage(' "$T::test_the_build_never_takes_a_page_past_the_result_limit"
mutate hello_build_takes_the_lists_room_companion examples/companion_radio/MeconIface.cpp '    if (helloBuildNeedsPage(' '    if (false && helloBuildNeedsPage(' "$T::test_the_build_never_takes_a_page_past_the_result_limit"
