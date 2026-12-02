# The breadcrumb a watchdog reset leaves (Issue #641): src/helpers/HangCrumb.h, reported by status.get, the boot event and
# `get mecon.lasthang`. Not here: the boot's capture call and the arming in NRF52Board.cpp, the section and scope stores and the
# phase guards at their call sites (nRF52 only: the native tests and the simulator, which has no watchdog reset, do not reach
# them; the hardware read of a real watchdog reset holds them).
mutate hang_record_never_cleared src/helpers/HangCrumb.h '  memset(&r, 0, sizeof(r));
  return report;' '  return report;' unit:test_hang_crumb
mutate hang_reported_after_a_normal_boot src/helpers/HangCrumb.h 'const bool report = abnormal && r.magic == MAGIC;' 'const bool report = r.magic == MAGIC;' unit:test_hang_crumb
mutate hang_reported_without_a_valid_record src/helpers/HangCrumb.h 'const bool report = abnormal && r.magic == MAGIC;' 'const bool report = abnormal;' unit:test_hang_crumb
mutate hang_name_pointer_unchecked src/helpers/HangCrumb.h '  if (a < lo || a >= hi) { strcpy(dst, "?"); return; }' '' unit:test_hang_crumb
mutate hang_name_not_checked_for_text src/helpers/HangCrumb.h '    if (c < 0x20 || c > 0x7e) { strcpy(dst, "?"); return; }' '' unit:test_hang_crumb
mutate hang_phase_not_put_back src/helpers/HangCrumb.h '  ~InPhase() { put(record().phase, _prev); }' '  ~InPhase() { put(record().phase, (uint8_t)PH_NONE); }' unit:test_hang_crumb
mutate hang_age_from_the_feed_only src/helpers/HangCrumb.h '    const int32_t age = (int32_t)(reset_ms - r.pass_ms);' '    const int32_t age = (int32_t)wdt_ms;' unit:test_hang_crumb
mutate hang_uptime_without_the_period src/helpers/HangCrumb.h '    out.uptime_s = r.fed_s + wdt_ms / 1000;' '    out.uptime_s = r.fed_s;' unit:test_hang_crumb
mutate hang_section_not_restored src/helpers/HangCrumb.h '  const char* prev = record().section;
  put(record().section, s);
  return prev;' '  put(record().section, s);
  return nullptr;' unit:test_hang_crumb
mutate hang_json_phase_dropped src/helpers/iface/Streams.h '  w.key("phase"); w.str(HangCrumb::phaseName(h.phase));' '' unit:test_hang_crumb
mutate hang_json_written_without_a_record src/helpers/iface/Streams.h '  if (!h.valid) return;
  w.key("last_hang");' '  w.key("last_hang");' unit:test_hang_crumb
mutate hang_cli_not_answered src/helpers/cli/MeconCli.h '    formatLastHang(HangCrumb::lastHang(), reply, max);' '    snprintf(reply, max, "> none");' unit:test_hang_crumb
