# A loader board's slots (src/helpers/updates/UpdLoaderBoard.h): slot 2 runs on trial and once confirmed until the record is
# ended; slot 1 on trial is the deadline, and before the reboot it ends the arm; the arm is over the stage's own bytes; the
# running hash takes the trailer; the confirm releases a floor hold. The service's side runs in the simulator.
F=src/helpers/updates/UpdLoaderBoard.h
T=unit:test_lora_loader
mutate ldrboard_confirmed_is_slot_one $F '    _running = (s == Ldr::TRIAL || s == Ldr::CONFIRMED) ? 2 : 1;' '    _running = (s == Ldr::TRIAL) ? 2 : 1;' $T
mutate ldrboard_deadline_not_booting_one $F '      return r.mark[Ldr::M_DEADLINE] ? 1 : 2;' '      return 2;' $T
mutate ldrboard_cancel_keeps_the_arm $F '    if (s == Ldr::ARMED) return settle();                                           // a cancel before the reboot' '    if (s == Ldr::ARMED) return true;' $T
mutate ldrboard_deadline_not_signalled $F '    if (s == Ldr::TRIAL) return Ldr::signalDeadline(_rec);                          // the loader reverts at the next reset' '    if (s == Ldr::TRIAL) return true;' $T
mutate ldrboard_settle_keeps_slot_two $F '    refresh();   // ended: what runs is main'"'"'s image, slot 1 for the next apply' '' $T
mutate ldrboard_hash_without_trailer $F '  *total = len + Ldr::IMG_TRAILER_LEN;' '  *total = len;' $T
mutate ldrboard_described_shorter $F '    return describedLength(g, &total) && total == size;' '    return describedLength(g, &total) && total <= size;' $T
mutate ldrboard_confirm_keeps_hold $F '  bool confirm() { return Ldr::confirm(_rec, _floor); }' '  bool confirm() { return Ldr::confirm(_rec); }' $T
mutate ldrboard_arm_over_other_digest $F '    return Ldr::arm(_rec, size, (uint32_t)_stage.pageSize(), sha) && Ldr::recordState(_rec) == Ldr::ARMED;' '    sha[0] ^= 1;
    return Ldr::arm(_rec, size, (uint32_t)_stage.pageSize(), sha) && Ldr::recordState(_rec) == Ldr::ARMED;' $T
mutate ldrboard_floor_on_trial $F '    return Ldr::raiseFloor(_rec, _boot, _floor, self, v);' '    return Upd::floorPageRaiseAs(_floor, v, self);' $T
# The service on a loader board (src/helpers/updates/UpdService.cpp), in the simulator
S=sim/tests/test_update_loader_board.py
mutate ldrboard_staged_end src/helpers/updates/UpdService.cpp '  if (slotIsStageBoard() && !slotIsLoaderBoard()) { stagedEnd(); return; }' '  if (slotIsStageBoard()) { stagedEnd(); return; }' $S::test_an_image_applies_through_the_loader_runs_on_trial_and_is_confirmed
mutate ldrboard_proven_at_start_up src/helpers/updates/UpdService.cpp '    if (runningState() == RS_PENDING && !slotIsLoaderBoard()) markProven();' '    if (runningState() == RS_PENDING) markProven();' $S::test_the_deadline_reverts_to_the_backup
