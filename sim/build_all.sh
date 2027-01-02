#!/bin/sh
# Builds every sim_* environment of platformio.ini in the CI container (.github/workflows/sim-tests.yml).
# PIO_JOBS limits the compiler processes. On a workstation use sim/build.sh, which runs in the dev container.
set -e
cd "$(dirname "$0")/.."
config=$(pio project config --json-output)
envs=$(printf '%s' "$config" | python3 -c "import json,sys; print(' '.join('-e '+s[0][4:] for s in json.load(sys.stdin) if s[0].startswith('env:sim_')))")
echo "$envs"
# shellcheck disable=SC2086
pio run ${PIO_JOBS:+-j $PIO_JOBS} $envs
