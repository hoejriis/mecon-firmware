#!/bin/sh
# usage: sim/build.sh [env...]  (default: every sim env)  -> .sim-logs/build.log ; prints errors
#        sim/build.sh --envs   prints the default env list
#        SIM_COVERAGE=1 sim/build.sh [env...]   the coverage build (docs/SIMULATION.md, "Coverage map")
# All envs go through one pio invocation: PlatformIO removes the build dirs of envs it was not asked for.
cd "$(dirname "$0")/.." || exit 1
DEFAULT_ENVS="sim_repeater sim_repeater_ui sim_repeater_wifi sim_sensor sim_room_server sim_room_server_wifi sim_repeater_eth sim_room_server_eth sim_companion sim_companion_stockcontacts sim_companion_wifi sim_companion_wifi_usb sim_companion_standalone sim_companion_iface_usb sim_companion_standalone_stockcontacts sim_companion_standalone_nolora sim_repeater_asan sim_companion_asan sim_companion_wifi_usb_asan"
if [ "${1:-}" = "--envs" ]; then echo "$DEFAULT_ENVS"; exit 0; fi   # for tools/pio_fetch.py
ENVS=${*:-$DEFAULT_ENVS}
# SIM_COVERAGE=1: the coverage build (Issue #190). gcov counts in every program, and a SIGTERM that writes them first
# (variants/sim/sim_coverage.cpp). It replaces the normal build in .pio/build: build again without the flag afterwards.
if [ "${SIM_COVERAGE:-0}" = "1" ]; then
  export PLATFORMIO_BUILD_FLAGS="${PLATFORMIO_BUILD_FLAGS:-} -D SIM_COVERAGE -fprofile-arcs -ftest-coverage -lgcov"
fi
ARGS=""; for e in $ENVS; do ARGS="$ARGS -e $e"; done
mkdir -p .sim-logs
sim/run.sh pio run ${PIO_JOBS:+-j $PIO_JOBS} $ARGS > .sim-logs/build.log 2>&1; echo "exit=$?"
grep -E "error|Error|SUCCESS|FAILED" .sim-logs/build.log | head -25
