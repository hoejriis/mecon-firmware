# The nRF52 stage writer (src/helpers/updates/UpdStage.h): each page erased before it is programmed whole, the ragged end
# padded, a resume inside a page that reads its first bytes back, a failed write closed, and an abandon that erases the first page at once
F=src/helpers/updates/UpdStage.h
T=unit:test_upd_stage
mutate stage_programs_without_erase $F '    if (page >= _pages || !_r.erasePage(_base + page) || !_r.programPage(_base + page, _buf)) {' '    if (page >= _pages || !_r.programPage(_base + page, _buf)) {' $T
mutate stage_ragged_end_not_padded $F '      memset(_buf + _fill, 0xFF, _r.pageSize() - _fill);' '' $T
mutate stage_resume_skips_read_back $F '    if (offset != start && !_r.read(_base * ps + start, _buf, offset - start)) return false;' '' $T
mutate stage_resume_loses_page_start $F '    _fill = offset - start;' '    _fill = 0;' $T
mutate stage_resume_abandon_misses_page $F '    _hi = start / ps + (offset != start ? 1 : 0);' '    _hi = start / ps;' $T
mutate stage_open_past_capacity $F '    if (size == 0 || size > capacity() || _r.pageSize() == 0) return false;' '    if (size == 0 || size > capacity() + _r.pageSize() || _r.pageSize() == 0) return false;' $T
mutate stage_failed_write_stays_open $F '    if (page >= _pages || !_r.erasePage(_base + page) || !_r.programPage(_base + page, _buf)) {
      _open = false;' '    if (page >= _pages || !_r.erasePage(_base + page) || !_r.programPage(_base + page, _buf)) {' $T
mutate stage_abandon_keeps_first_page $F '    _erase_to = _hi > 0 ? _hi : 1;
    eraseStep();' '    _erase_to = _hi > 0 ? _hi : 1;
    _erase_next = 1;' $T
mutate stage_abandon_erases_whole_stage $F '    _erase_to = _hi > 0 ? _hi : 1;' '    _erase_to = _pages;' $T
mutate stage_reads_ram_page_from_flash $F '    if (n) memcpy(p, _buf + (offset - _done), n);' '    if (n && !_r.read(_base * (uint32_t)_r.pageSize() + offset, p, n)) return false;' $T
mutate stage_write_out_of_order $F '    if (!_open || offset != _done + _fill || n > _size - offset) return false;' '    if (!_open || n > _size - offset) return false;' $T
