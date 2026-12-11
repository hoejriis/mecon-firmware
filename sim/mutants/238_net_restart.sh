# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# net.restart (#800): answer first, the session closed cleanly before its link goes, each controller started afresh,
# carried over LoRa.
NR=src/helpers/iface/NetProfileOps.cpp
NRSIM=sim/tests/test_net_restart.py
mutate net_restart_not_delayed src/helpers/iface/NetProfileOps.h 'static const uint32_t NET_RESTART_DELAY_MS = 2000;' 'static const uint32_t NET_RESTART_DELAY_MS = 0;' unit:test_net_profile_ops
mutate net_restart_wifi_before_session $NR '  const bool w = wifi && h.restart_wifi && h.restart_wifi(NET_RESTART_DELAY_MS + (m ? 500 : 0));' '  const bool w = wifi && h.restart_wifi && h.restart_wifi(NET_RESTART_DELAY_MS);' unit:test_net_profile_ops
mutate net_restart_bad_link_taken $NR '  if (!wifi && !mqtt) { c.error = "bad-link"; return ST_INVALID; }' '' unit:test_net_profile_ops
mutate net_restart_missing_link_taken $NR '  if ((wifi && !all && !h.restart_wifi) || (mqtt && !all && !h.restart_mqtt) || (!h.restart_wifi && !h.restart_mqtt)) {' '  if (false) {' unit:test_net_profile_ops
mutate net_restart_mqtt_ignored src/helpers/mqtt/MqttController.cpp '  if (_restart_due && (int32_t)(now - _restart_at) >= 0) {   // net.restart (#800): a clean close, then a fresh start' '  if (false) {' $NRSIM::test_the_session_closes_cleanly_and_comes_back_without_a_reboot
mutate net_restart_wifi_ignored src/helpers/wifi/WifiController.cpp '  if (_restart_due && (int32_t)(now - _restart_at) >= 0) {   // net.restart (#800)' '  if (false) {' $NRSIM::test_all_restarts_the_wifi_link_and_the_session
mutate net_restart_off_lora src/helpers/iface/LoraLink.h '"report.list", "report.ack",
                                    "net.restart"};' '"report.list", "report.ack"};' unit:test_lora_link
mutate net_restart_off_the_channel src/helpers/iface/LoraLink.h '"device.reboot", "net.restart"};' '"device.reboot"};' unit:test_lora_link
