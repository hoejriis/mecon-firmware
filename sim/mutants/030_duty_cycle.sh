# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# --- duty-cycle rules (these run the 1.25 virtual hour load test, about 2.5 minutes each)
DC_LOAD="sim/tests/test_duty_cycle.py::test_sustained_load_stays_within_the_regulatory_limit"
mutate dutycycle_window_is_a_bucket src/Dispatcher.cpp "      if (duty.sum() + est > limit_ms) {
        uint32_t wait = duty.waitMs(now, duty.sum() + est - limit_ms);" "      static unsigned long bk_t = 0; static double bk_level = 0; static unsigned long bk_prev = 0;
      double bk_rate = (double)limit_ms / DUTY_WINDOW_MS;
      bk_level += (double)(total_air_time - bk_prev); bk_prev = total_air_time;
      bk_level -= (double)(now - bk_t) * bk_rate; if (bk_level < 0) bk_level = 0; bk_t = now;
      if (bk_level + est > limit_ms) {
        uint32_t wait = (uint32_t)((bk_level + est - limit_ms) / bk_rate) + 1;" $DC_LOAD
mutate dutycycle_floor_ignored src/Dispatcher.cpp "if (floor_bp < limit) limit = floor_bp;" "if (false) limit = floor_bp;" $DC_LOAD
mutate dutycycle_floor_clamped_like_the_cli src/Dispatcher.cpp "if (floor_bp < limit) limit = floor_bp;" "if (floor_bp < limit && floor_bp >= 1000) limit = floor_bp;" $DC_LOAD
mutate dutycycle_straddle_uses_the_looser_band src/helpers/RegulatoryDutyCycle.cpp "if (ov_hi - ov_lo > EDGE_TOLERANCE_KHZ && b.limit_bp < out.limit_bp) {" "if ((double)freq_mhz * 1000.0 >= b.lo_khz && (double)freq_mhz * 1000.0 < b.hi_khz && b.limit_bp < out.limit_bp) {" $DC_LOAD
mutate dutycycle_straddle_unit src/helpers/RegulatoryDutyCycle.cpp "if (ov_hi - ov_lo > EDGE_TOLERANCE_KHZ && b.limit_bp < out.limit_bp) {" "if ((double)freq_mhz * 1000.0 >= b.lo_khz && (double)freq_mhz * 1000.0 < b.hi_khz && b.limit_bp < out.limit_bp) {" unit:test_regulatory_duty_cycle
mutate dutycycle_radio_change_not_applied examples/companion_radio/MyMesh.cpp "_radio_freq = _prefs.freq; _radio_bw = _prefs.bw; _radio_sf = _prefs.sf; _radio_cr = _prefs.cr;   // the duty-cycle floor follows at once" "" sim/tests/test_duty_cycle.py::test_frequency_change_applies_without_reboot
mutate dutycycle_hour_not_seeded_at_boot src/helpers/DutyWindow.h "    band = band_lo_khz;
" "    band = band_lo_khz;
    return;
" sim/tests/test_duty_cycle.py::test_reboots_do_not_reset_the_hour
mutate dutycycle_room_server_floor_missing examples/simple_room_server/MyMesh.h "    return radio_freq > 0;" "    return false;" sim/tests/test_duty_cycle.py::test_room_server_gets_the_floor_too
mutate dutycycle_no_rule_not_said src/Dispatcher.cpp '          strcmp(flo, "none") == 0 ? ", no time rule enforced" : "");' '          "");' sim/tests/test_duty_cycle.py::test_get_dutycycle_reports_band_limit_floor_and_use
mutate dutycycle_no_rule_said_everywhere src/Dispatcher.cpp '          strcmp(flo, "none") == 0 ? ", no time rule enforced" : "");' '          ", no time rule enforced");' sim/tests/test_duty_cycle.py::test_get_dutycycle_reports_band_limit_floor_and_use
# --- a change of band starts the hour again, a change within it does not (Issue #223)
mutate dutycycle_band_change_keeps_the_hour src/helpers/DutyWindow.h "if (is_seeded && band == band_lo_khz) return;" "if (is_seeded) return;" unit:test_duty_window
mutate dutycycle_another_limit_starts_the_hour_again src/helpers/DutyWindow.h "if (is_seeded && band == band_lo_khz) return;" "if (is_seeded && band == band_lo_khz && limit_ms >= total) return;" unit:test_duty_window
mutate dutycycle_band_change_after_idle_is_empty src/helpers/DutyWindow.h "    if (is_seeded) advance(now);   // the new hour starts now, not when the window was last used
" "" unit:test_duty_window
mutate dutycycle_dispatcher_misses_the_band_change src/Dispatcher.cpp "duty.seed(now, getDutyLimitMs(), band);" "duty.seed(now, getDutyLimitMs(), 1);" sim/tests/test_duty_cycle.py::test_a_band_change_starts_the_hour_again_at_the_new_limit
mutate dutycycle_dispatcher_takes_the_channel_for_the_band src/Dispatcher.cpp "duty.seed(now, getDutyLimitMs(), band);" "duty.seed(now, getDutyLimitMs(), band + (uint32_t)bw);" sim/tests/test_duty_cycle.py::test_a_change_within_the_band_keeps_the_hour
mutate dutycycle_kiss_misses_the_band_change examples/kiss_modem/KissModem.cpp "regulatory::dutyFloor(_chan_freq_mhz, _chan_bw_khz).band_lo_khz);" "1);" unit:test_kiss_modem
