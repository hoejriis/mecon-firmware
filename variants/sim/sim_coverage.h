// The coverage build of the simulator (sim/build.sh with SIM_COVERAGE=1, Issue #190): gcov writes a process's counts at
// exit(), not when a signal ends it or at _exit(). sim_coverage_dump() writes them now; sim_coverage_begin() makes SIGTERM
// (how the harness stops a node) write them before the process ends by the same signal. Without SIM_COVERAGE both do nothing.
#pragma once

void sim_coverage_begin();
void sim_coverage_dump();
