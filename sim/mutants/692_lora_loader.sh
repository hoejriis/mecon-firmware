# The nRF52 apply loader's logic (src/helpers/updates/UpdLoader.h): the record read fail-closed, the backup before main
# is written, the re-hash of the stage, the trial's boot count and deadline, and the floor only after a confirm
F=src/helpers/updates/UpdLoader.h
T=unit:test_lora_loader
mutate loader_skips_backup_copy $F '          if (!copyPage(main, backup, r.done[T_BACKUP], ps, ps, buf, rec, T_BACKUP, &unreadable)) return {HALT, s};' '          if (!putWord(rec, tableOff(T_BACKUP, r.done[T_BACKUP]), progressWord(T_BACKUP, r.done[T_BACKUP]))) return {HALT, s};' $T
mutate loader_backup_not_compared $F '          if (!shaEquals(backup, n, dig, buf, ps)) {' '          if (false) {' $T
mutate loader_skips_rehash $F '        if (!shaEquals(stage, r.length, r.sha, buf, ps)) {' '        if (false) {' $T
mutate loader_floor_rises_on_trial $F '  return s == CONFIRMED || s == NONE;' '  return s == CONFIRMED || s == NONE || s == TRIAL;' $T
mutate loader_resumes_at_wrong_page $F '          const uint32_t pg = r.done[T_PROGRAM];' '          const uint32_t pg = r.done[T_PROGRAM] + (r.done[T_PROGRAM] > 2);' $T
mutate loader_corrupt_read_as_absent $F '  if (hw[0] != REC_MAGIC || crc != Dep::markerCrc32(h, 44)) return corrupt(r);   // torn, or not a record' '  if (hw[0] != REC_MAGIC || crc != Dep::markerCrc32(h, 44)) { r->state = NONE; return NONE; }' $T
mutate loader_reverts_after_four_boots $F 'const uint32_t TRIAL_BOOTS = 3;' 'const uint32_t TRIAL_BOOTS = 4;' $T
mutate loader_reverts_after_two_boots $F 'const uint32_t TRIAL_BOOTS = 3;' 'const uint32_t TRIAL_BOOTS = 2;' $T
mutate loader_skips_verify $F '        if (!putMark(rec, shaEquals(main, r.length, r.sha, buf, ps) ? M_VERIFIED : M_REVERTING)) return {HALT, s};' '        if (!putMark(rec, M_VERIFIED)) return {HALT, s};' $T
mutate loader_deadline_ignored $F '        if (r.mark[M_DEADLINE] || r.boots >= TRIAL_BOOTS) {' '        if (r.boots >= TRIAL_BOOTS) {' $T
mutate loader_erases_before_reading $F '  if (!from.read(page * ps, buf, ps)) { *source_unreadable = true; return false; }
  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);
  if (!to.erasePage(page)) return false;' '  if (!to.erasePage(page)) return false;
  if (!from.read(page * ps, buf, ps)) { *source_unreadable = true; return false; }
  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);' $T
mutate loader_table_gap_allowed $F '      if (ended || w != progressWord(t, i) || i >= r->pages) return corrupt(r);' '      if (w != progressWord(t, i) || i >= r->pages) return corrupt(r);' $T
mutate loader_no_padding $F '  if (pad_from < ps) memset(buf + pad_from, 0xFF, ps - pad_from);
  if (!to.erasePage(page)) return false;' '  if (!to.erasePage(page)) return false;' $T
