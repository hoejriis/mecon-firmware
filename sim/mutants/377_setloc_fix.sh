# gps.setloc saves only a fix (#570): src/helpers/iface/ConsoleIface.cpp
T=sim/tests/test_server_gps_sensor_ops.py
mutate setloc_without_fix src/helpers/iface/ConsoleIface.cpp '  if (!loc->isActive() || !loc->isValid()) { c.error = "no-fix"; return ST_FAILED; }' '  (void)g;' $T
mutate setloc_no_receiver_misnamed src/helpers/iface/ConsoleIface.cpp '  if (loc == nullptr) { c.error = "no-gps"; return ST_FAILED; }' '  if (loc == nullptr) { c.error = "no-fix"; return ST_FAILED; }' $T
