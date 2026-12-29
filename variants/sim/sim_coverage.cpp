#include "sim_coverage.h"

#ifdef SIM_COVERAGE
#include <signal.h>

extern "C" void __gcov_dump(void);

void sim_coverage_dump() { __gcov_dump(); }

static void onTerm(int sig) {
  __gcov_dump();
  signal(sig, SIG_DFL);   // end by the same signal, so the harness sees the return code it always saw (-15)
  raise(sig);
}

void sim_coverage_begin() { signal(SIGTERM, onTerm); }
#else
void sim_coverage_begin() {}
void sim_coverage_dump() {}
#endif
