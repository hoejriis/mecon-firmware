# The nRF52 apply loader's logic (src/helpers/updates/UpdLoader.h): the record read fail-closed, the backup before main
# is written, the re-hash of the stage, the trial's boot count and deadline, and the floor only after a confirm
F=src/helpers/updates/UpdLoader.h
T=unit:test_lora_loader
mutate loader_skips_backup_copy $F '          if (!copyPage(main, backup, pg, ps, ps, buf, rec, off, word, &unreadable)) return halt(rec, r, s, main, buf);' '          if (!putWord(rec, off, word)) return halt(rec, r, s, main, buf);' $T
mutate loader_floor_rises_on_trial $F '  return s == CONFIRMED || s == NONE;' '  return s == CONFIRMED || s == NONE || s == TRIAL;' $T
mutate loader_resumes_at_wrong_page $F '  *page = r.done[t];' '  *page = r.done[t] + (t == T_PROGRAM && r.done[t] > 2);' $T
mutate loader_corrupt_read_as_absent $F '  if (hw[0] != REC_MAGIC || crc != Dep::markerCrc32(h, 44)) return corrupt(r);   // torn, or not a record' '  if (hw[0] != REC_MAGIC || crc != Dep::markerCrc32(h, 44)) { r->state = NONE; return NONE; }' $T
mutate loader_reverts_after_four_boots $F 'const uint32_t TRIAL_BOOTS = 3;' 'const uint32_t TRIAL_BOOTS = 4;' $T
mutate loader_reverts_after_two_boots $F 'const uint32_t TRIAL_BOOTS = 3;' 'const uint32_t TRIAL_BOOTS = 2;' $T
mutate loader_erases_before_reading $F '  if (!from.read(page * ps, buf, ps)) { *source_unreadable = true; return false; }
  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);
  if (!to.erasePage(page)) return false;' '  if (!to.erasePage(page)) return false;
  if (!from.read(page * ps, buf, ps)) { *source_unreadable = true; return false; }
  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);' $T
# A torn word (a power cut during its write leaves any value) reads as that step not done, and the step is redone into
# the next free slot; CORRUPT stays for what no sequence of steps writes, and stays inert
mutate loader_torn_log_word_corrupt $F '    if (w == base + l->done) l->done++;
    else l->torn++;' '    if (w == base + l->done) l->done++;
    else return false;' $T
mutate loader_torn_mark_corrupt $F '      else r->torn++;   // a write a power cut stopped: not set; the next try is written' '      else return corrupt(r);' $T
mutate loader_torn_digest_corrupt $F '      r->torn++;   // the comparison is made again and the digest written into the next try' '      return corrupt(r);' $T
mutate loader_torn_log_word_counted_done $F '    if (w == base + l->done) l->done++;' '    if (w != ERASED) l->done++;' $T
mutate loader_torn_mark_counted_set $F '      if (w == markWord(m, a)) set = true;' '      if (w != ERASED) set = true;' $T
mutate loader_corrupt_treated_as_absent $F 'inline State corrupt(Record* r) { r->state = CORRUPT; return CORRUPT; }' 'inline State corrupt(Record* r) { r->state = NONE; return NONE; }' $T
mutate loader_torn_redo_in_the_same_slot $F '  *off = tableOff(t, (uint32_t)r.next_table[t]);' '  *off = tableOff(t, r.done[t]);' $T
# Ending an apply: the cleared mark before the erase, both sources spoiled, the stage free only over an erased record;
# a torn erase of the record never copies into main; HALT counted and bounded, then main if whole, else DFU
mutate loader_clear_without_mark $F '  if (s != CLEARING && a >= 0 && !putWord(p, markOff(M_CLEARED, (uint32_t)a), markWord(M_CLEARED, (uint32_t)a)))
    return false;' '  if (s != CLEARING && a < -1) return false;' $T
mutate loader_stage_reused_before_erased $F 'inline bool stageFree(Dep::FlashPage& p) { return recordState(p) == NONE; }' 'inline bool stageFree(Dep::FlashPage& p) { const State s = recordState(p); return s == NONE || s == CLEARING; }' $T
mutate loader_halt_retries_unbounded $F '  if (r.next_halt >= 0 && putWord(rec, haltOff((uint32_t)r.next_halt), haltWord(r.halts))) return {HALT, s};' '  if (r.next_halt >= -1) return {HALT, s};' $T
mutate loader_torn_erase_reads_earlier_step $F '    if (w != ERASED) r->touched_mark[M_CLEARED] = true;' '    if (w == markWord(M_CLEARED, a)) r->touched_mark[M_CLEARED] = true;' $T
mutate loader_halted_boots_any_main $F '  if (!r.digest_set) return true;
  return shaEquals(main, r.length, r.sha, buf, PAGE_MAX) ||' '  if (r.digest_set || !r.digest_set) return true;
  return shaEquals(main, r.length, r.sha, buf, PAGE_MAX) ||' $T
mutate loader_halted_never_reached $F '  if (r->halts >= HALT_TRIES || (r->touched_halts && r->next_halt < 0)) r->state = HALTED;' '  if (r->halts > HALT_TRIES) r->state = HALTED;' $T
mutate loader_floor_rises_after_clearing_halted $F '  if (s != CONFIRMED) boot.floor_held = true;   // before anything is written: the hold does not depend on the clear' '  if (s != CONFIRMED && s != HALTED) boot.floor_held = true;' $T
# The floor hold across resets (src/helpers/updates/UpdFloorPage.h): a hold naming the running image, written into the
# floor page before an unconfirmed apply's record is touched, read fail-closed (a torn hold or release is held), ended
# only by a confirm on the loader path or a USB install (another image running), and never written by erasing the page
P=src/helpers/updates/UpdFloorPage.h
TP=unit:test_upd_floor_page
mutate floor_hold_written_after_the_record $F '    boot.floor_held = true;
    if (!Upd::floorPageHold(floor, self)) return false;
  }
  return clear(p, stage, backup, boot);' '    boot.floor_held = true;
    if (!clear(p, stage, backup, boot)) return false;
    return Upd::floorPageHold(floor, self);
  }
  return clear(p, stage, backup, boot);' $T
mutate floor_torn_hold_reads_released $P '  if (!s.readable) { *held = true; return false; }' '  if (!s.readable) { *held = false; return true; }' $T
mutate floor_usb_install_keeps_hold $P '  *held = tagEqual(t, s.tag);' '  *held = true;' $T
mutate floor_usb_raise_keeps_hold $P '    if (tagEqual(t, s.tag)) return s.floor >= v;                     // held for this image: no raise' '    return s.floor >= v;' $T
mutate floor_confirm_keeps_hold $F '  if (!confirm(p)) return false;
  return Upd::floorPageRelease(floor);' '  if (!confirm(p)) return false;
  return true;' $T
mutate floor_hold_erases_a_full_page $P '  if (!floorPageRoom(p, s, 1)) return false;
  if (!floorPageAppend(p, s.next, HOLD_MAGIC, t.w[0], t.w[1])) return false;' '  if (!floorPageRoom(p, s, 1) && !floorPageCompact(p, s.floor)) return false;
  if (!floorPageAppend(p, floorPageRoom(p, s, 1) ? s.next : FLOOR_SLOT * (s.floor != 0), HOLD_MAGIC, t.w[0], t.w[1])) return false;' $TP
mutate floor_no_room_kept_for_holds $P 'const size_t FLOOR_RESERVE = 2;' 'const size_t FLOOR_RESERVE = 0;' $TP
