# A stage board (docs/contract/LORA_UPDATES.md section 8): a verified image is kept in the stage and not activated; the job
# ends `applied`, step `staged`. Run by the simulator tests through the reference manager.
# a stage board activates the image as a two-slot board does
mutate stage_board_activates src/helpers/updates/UpdService.cpp '  if (slotIsStageBoard() && !slotIsLoaderBoard()) { stagedEnd(); return; }' '' sim/tests/test_update_stage_board.py::test_a_stage_board_verifies_the_image_and_ends_staged_without_activating_it
# the staged end is recorded as a failure
mutate stage_board_ends_failed src/helpers/updates/UpdService.cpp '  finish(*j, JOB_APPLIED, m);' '  finish(*j, JOB_FAILED, m);' sim/tests/test_update_stage_board.py::test_a_stage_board_verifies_the_image_and_ends_staged_without_activating_it
# the stage is erased once the job ends
mutate stage_board_erases_the_stage src/helpers/updates/UpdService.cpp '  finish(*j, JOB_APPLIED, m);
  endTransfer(false);' '  finish(*j, JOB_APPLIED, m);
  endTransfer(true);' sim/tests/test_update_stage_board.py::test_a_stage_board_verifies_the_image_and_ends_staged_without_activating_it
# the simulated board never reads its marker
mutate stage_board_marker_ignored src/helpers/updates/UpdSlot.cpp '  static const bool known = marker(".stage-board") || marker(".loader-board");' '  static const bool known = false;' sim/tests/test_update_stage_board.py::test_a_stage_board_verifies_the_image_and_ends_staged_without_activating_it
# the manager waits for a confirmation that never comes
mutate stage_board_manager_waits tools/lora_ota_manager.py '            if g and g.get("state") == "applied" and (g.get("result") or {}).get("step") == "staged":' '            if False:' sim/tests/test_update_stage_board.py::test_a_stage_board_verifies_the_image_and_ends_staged_without_activating_it
# a raw transfer keeps a resume point past the stage's last whole page
mutate stage_board_keeps_past_the_page src/helpers/updates/UpdService.cpp '    if (l.next > kept) l.next = kept;' '' sim/tests/test_update_stage_board.py::test_a_reboot_of_a_stage_board_mid_transfer_resumes_from_the_last_whole_page_and_ends_staged
# the simulated stage board keeps every byte, as a two-slot board does
mutate stage_board_sim_keeps_every_byte src/helpers/updates/UpdSlot.cpp 'uint32_t slotKept() { return slotIsStageBoard() ? g_written - g_written % 4096 : g_written; }' 'uint32_t slotKept() { return g_written; }' sim/tests/test_update_stage_board.py::test_a_reboot_of_a_stage_board_mid_transfer_resumes_from_the_last_whole_page_and_ends_staged
