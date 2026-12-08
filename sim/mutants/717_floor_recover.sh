# update.floor.recover, the signed recovery of a security floor that cannot be read (docs/contract/UPDATES.md section 4,
# "Recovery"): only an unreadable page is touched, the floor written is never below the highest verifying slot, the write is
# read back, holds are dropped and reported, only a signature runs it, and the replay mark guards it like every signed write
P=src/helpers/updates/UpdFloorPage.h
FP=unit:test_upd_floor_page
T=sim/tests/test_update_floor_recover.py
mutate floor_recover_readable_page_rewritten $P '  if (floorPageScan(p).readable) return FLOOR_PAGE_READABLE;' '' $FP
mutate floor_recover_compiled_only $P '  r->floor = r->from_slot ? r->slot_max : compiled;' '  r->floor = compiled;' $FP
mutate floor_recover_no_read_back $P '  return (after.readable && !after.held && after.floor >= r->floor) ? FLOOR_RECOVERED : FLOOR_RECOVER_IO;' '  (void)after; return FLOOR_RECOVERED;' $FP
mutate floor_recover_hold_kept $P '  r->holds_dropped = last_is_hold || torn_hold;' '  r->holds_dropped = false; (void)last_is_hold; (void)torn_hold;' $FP
mutate floor_recover_unsigned src/helpers/updates/UpdService.cpp '  if (!(_host.signed_now && _host.signed_now(_host.user))) { c.error = "signature-required"; return ST_REFUSED; }' '' $T::test_an_unsigned_caller_is_refused_standalone_and_enrolled
# The replay mark: a signed request of the job class has its job_id checked against the member's mark before it runs. Classed
# plain, the operation would run again under an older job_id. (Its table row's keep-result flag is the unsigned id cache's: a
# signed request is never answered from it, so turning that flag off is equivalent for this signed-only operation.)
mutate floor_recover_replay_mark_ignored src/helpers/deployment/DepWrapper.cpp '  for (const char* p : PLAIN)
    if (strcmp(op, p) == 0) return OPC_PLAIN;' '  for (const char* p : PLAIN)
    if (strcmp(op, p) == 0) return OPC_PLAIN;
  if (strcmp(op, "update.floor.recover") == 0) return OPC_PLAIN;' $T::test_the_same_signed_bytes_never_run_twice_and_an_older_job_is_a_replay
mutate floor_recover_sim_readable_rewritten src/helpers/updates/UpdFloor.cpp '  if (floorRead(&cur)) { r->torn_slots = 0; return FLOOR_PAGE_READABLE; }' '' $T::test_a_readable_floor_is_refused_and_left_as_it_is
mutate floor_recover_not_busy src/helpers/updates/UpdService.cpp '  const Job* open = t ? t->openJob() : nullptr;' '  const Job* open = nullptr; (void)t;' $T::test_busy_while_another_job_is_open
