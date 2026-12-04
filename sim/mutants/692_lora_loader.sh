# The nRF52 apply loader's logic (src/helpers/updates/UpdLoader.h): the record read fail-closed, the backup before main
# is written, the re-hash of the stage, the trial's boot count and deadline, and the floor only after a confirm
F=src/helpers/updates/UpdLoader.h
T=unit:test_lora_loader
mutate loader_skips_backup_copy $F '          if (!copyPage(main, backup, pg, ps, ps, buf, rec, off, word, &unreadable)) return {HALT, s};' '          if (!putWord(rec, off, word)) return {HALT, s};' $T
mutate loader_backup_not_compared $F '          if (!shaEquals(backup, n, dig, buf, ps) || r.next_digest < 0) {' '          if (r.next_digest < 0) {' $T
mutate loader_skips_rehash $F '        if (s == ARMED && !shaEquals(stage, r.length, r.sha, buf, ps)) {' '        if (false) {' $T
mutate loader_floor_rises_on_trial $F '  return s == CONFIRMED || s == NONE;' '  return s == CONFIRMED || s == NONE || s == TRIAL;' $T
mutate loader_resumes_at_wrong_page $F '  *page = r.done[t];' '  *page = r.done[t] + (t == T_PROGRAM && r.done[t] > 2);' $T
mutate loader_corrupt_read_as_absent $F '  if (hw[0] != REC_MAGIC || crc != Dep::markerCrc32(h, 44)) return corrupt(r);   // torn, or not a record' '  if (hw[0] != REC_MAGIC || crc != Dep::markerCrc32(h, 44)) { r->state = NONE; return NONE; }' $T
mutate loader_reverts_after_four_boots $F 'const uint32_t TRIAL_BOOTS = 3;' 'const uint32_t TRIAL_BOOTS = 4;' $T
mutate loader_reverts_after_two_boots $F 'const uint32_t TRIAL_BOOTS = 3;' 'const uint32_t TRIAL_BOOTS = 2;' $T
mutate loader_skips_verify $F '        const bool ok = r.next_mark[M_VERIFIED] >= 0 && shaEquals(main, r.length, r.sha, buf, ps);' '        const bool ok = r.next_mark[M_VERIFIED] >= 0;' $T
mutate loader_deadline_ignored $F '        if (r.mark[M_DEADLINE] || r.boots >= TRIAL_BOOTS || r.next_boot < 0) {' '        if (r.boots >= TRIAL_BOOTS || r.next_boot < 0) {' $T
mutate loader_erases_before_reading $F '  if (!from.read(page * ps, buf, ps)) { *source_unreadable = true; return false; }
  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);
  if (!to.erasePage(page)) return false;' '  if (!to.erasePage(page)) return false;
  if (!from.read(page * ps, buf, ps)) { *source_unreadable = true; return false; }
  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);' $T
mutate loader_table_gap_allowed $F '    if (l->next >= 0 || l->done >= most) return false;' '    if (l->done >= most) return false;' $T
mutate loader_no_padding $F '  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);
  if (!to.erasePage(page)) return false;' '  if (!to.erasePage(page)) return false;' $T
# A torn word (a power cut during its write leaves any value) reads as that step not done, and the step is redone into
# the next free slot; CORRUPT stays for what no sequence of steps writes, and stays inert
mutate loader_torn_log_word_corrupt $F '    if (w == base + l->done) l->done++;
    else l->torn++;' '    if (w == base + l->done) l->done++;
    else return false;' $T
mutate loader_torn_mark_corrupt $F '      else r->torn++;   // a write a power cut stopped: not set; the next try is written' '      else return corrupt(r);' $T
mutate loader_torn_digest_corrupt $F '      r->torn++;   // the comparison is made again and the digest written into the next try' '      return corrupt(r);' $T
mutate loader_torn_log_word_counted_done $F '    if (w == base + l->done) l->done++;' '    if (w != ERASED) l->done++;' $T
mutate loader_torn_mark_counted_set $F '      if (w == markWord(m, a)) set = true;' '      if (w != ERASED) set = true;' $T
mutate loader_torn_digest_accepted $F '    if (dm == DIGEST_MAGIC && dc == Dep::markerCrc32(d, 36)) {' '    if (dm == DIGEST_MAGIC) {' $T
mutate loader_corrupt_treated_as_absent $F 'inline State corrupt(Record* r) { r->state = CORRUPT; return CORRUPT; }' 'inline State corrupt(Record* r) { r->state = NONE; return NONE; }' $T
mutate loader_torn_redo_in_the_same_slot $F '  *off = tableOff(t, (uint32_t)r.next_table[t]);' '  *off = tableOff(t, r.done[t]);' $T
mutate loader_torn_boots_never_end_the_trial $F '        if (r.mark[M_DEADLINE] || r.boots >= TRIAL_BOOTS || r.next_boot < 0) {' '        if (r.mark[M_DEADLINE] || r.boots >= TRIAL_BOOTS) {' $T
