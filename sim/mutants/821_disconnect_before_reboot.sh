# A planned reboot ends the broker session with a DISCONNECT, so no last will (#821; MqttController::closeForReboot)
T=sim/tests/test_disconnect_before_reboot.py
mutate dbr_hook_not_registered src/helpers/mqtt/MqttController.cpp '  mesh::MainBoard::beforeRebootHook() = []() { mqttController().closeForReboot(); };   // every planned reboot ends the session cleanly (#821)' '' "$T"
mutate dbr_close_removed src/helpers/mqtt/MqttController.cpp '  if (_started && !_job_active) closeSession();' '' "$T"
mutate dbr_board_skips_hook variants/sim/target.cpp 'void SimBoard::reboot() { runBeforeReboot(); fflush(NULL); exit(75); }' 'void SimBoard::reboot() { fflush(NULL); exit(75); }' "$T"
mutate dbr_hook_never_runs src/MeshCore.h '  static void runBeforeReboot() { BeforeRebootFn fn = beforeRebootHook(); if (fn) fn(); }' '  static void runBeforeReboot() { }' "$T"
