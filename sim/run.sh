#!/bin/sh
# Run a command inside the dev container with the repo mounted. Usage: sim/run.sh <cmd...>
# Long jobs: run detached and redirect output to .sim-logs/<name>.log, then poll the file.
# On a CI runner the toolchain is installed directly: SIM_NO_DOCKER=1 runs the command as is.
if [ "${SIM_NO_DOCKER:-0}" = "1" ]; then exec "$@"; fi
# SIM_DOCKER_ARGS adds docker options, e.g. SIM_DOCKER_ARGS="--cpus 1" to approximate a small CI runner
# The coverage build and run (Issue #190) pass their settings into the container.
exec docker run --rm ${SIM_DOCKER_ARGS:-} ${PLATFORMIO_BUILD_FLAGS:+-e PLATFORMIO_BUILD_FLAGS} ${SIM_COVERAGE_DIR:+-e SIM_COVERAGE_DIR} -v "$(pwd)":/workspaces/mecon-firmware -v mecon-firmware-platformio:/home/dev/.platformio mecon-firmware-dev "$@"
