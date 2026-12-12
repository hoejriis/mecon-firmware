# Blind joins (the scan failed) rotate through the profiles and count toward the stack restart and the reboot (#833)
BJ_CORE=src/helpers/wifi/WifiCore.cpp
mutate wifi_blind_no_rotation $BJ_CORE "      if (!_profiles->configured(i) || cooling(i, now) || _p[i].blind_tried) continue;" "      if (!_profiles->configured(i) || cooling(i, now)) continue;" unit:test_wifi_core
mutate wifi_blind_timeout_not_counted $BJ_CORE "        const bool in_view = _blind || _p[_cur].vis;" "        const bool in_view = !_blind && _p[_cur].vis;" unit:test_wifi_core
mutate wifi_failed_scan_ends_the_count $BJ_CORE "  if (_state != WifiState::Scanning) return;
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) _p[i].vis = false;" "  if (_state != WifiState::Scanning) return;
  if (_restarts == 0) clearStuck();
  for (uint8_t i = 0; i < WifiProfiles::COUNT; i++) _p[i].vis = false;" unit:test_wifi_core
