# Contributing

This repository holds the firmware source (MeshCore 1.19.0 with this project's additions), its simulated-board test suite, the documentation and the public contracts. Useful contributions are hardware evidence on the four test boards, bug reports with a reproduction, tests, documentation corrections and contract questions. To build and test, follow [architecture: testing](docs/ARCHITECTURE.md#testing) and the [test harness](docs/SIMULATION.md). Every change to a file that exists upstream is added to [`docs/UPSTREAM_DELTA.md`](docs/UPSTREAM_DELTA.md) in the same pull request. Push freely and ask for review: the simulator, board builds and mutation check run once a review approves the head, and the gate is red until then ([CI](docs/CI_AND_RELEASE.md#heavy-jobs-run-on-an-approved-head)).

Problems, questions and beta interest from people without a forge account go to [GitHub Issues on the mirror](https://github.com/hoejriis/mecon-firmware/issues); the project refiles anything actionable on the forge and closes the GitHub Issue with a pointer. The documentation and source are mirrored on GitHub; Issues, pull requests, CI, releases and release assets stay on the forge ([git.deimos.dk](https://git.deimos.dk/hoejriis/mecon-firmware/issues)), and release assets are not mirrored.

Contributions here use the [MIT licence](LICENSE), with upstream MeshCore's copyright retained. Do not publish secrets, private traffic or provisioning exports. Report security problems privately, through [GitHub private vulnerability reporting](https://github.com/hoejriis/mecon-firmware/security/advisories/new); see [security reporting](SECURITY.md).

mecon-firmware is an upstream-derived MeshCore firmware project with a public backend-neutral integration contract.

## Before changing code

- Preserve native MeshCore behavior and offline independence.
- Prefer changes in the shared MECON runtime over role-specific duplication.
- Keep Companion/Repeater and hardware adapters thin.
- A new behaviour change needs a test that fails on stock MeshCore and passes here, and the mutation check (`sim/mutate.sh`) should show the test can fail. A new mutant goes in its topic's file under `sim/mutants/`, or a new numbered file for a new topic ([mutation check](docs/SIMULATION.md#mutation-check)).
- Do not introduce mecon-backend-specific hosts, credentials, database concepts or private deployment names into firmware.
- Treat `docs/contract/` as the public device API.

## Build and test

Build and test inside the project container:

```sh
docker build -t mecon-firmware-dev .
sim/run.sh bin/idf5_libs.sh Heltec_v3_companion_radio_standalone   # Heltec V3/V4: board libraries, before the first build
sim/run.sh pio run -e Heltec_v3_companion_radio_standalone         # build a target board
sim/build.sh                                                       # build the simulated boards
sim/run.sh python3 -m pytest sim/tests -q                          # simulated-board suite
sim/run.sh pio test -e native                                      # native unit tests
```

[Architecture](docs/ARCHITECTURE.md#testing) lists every check. Installing the firmware on a device is in [install and set up a device](docs/GETTING_STARTED.md), and needs none of these tests.

## Contract changes

A contract change must:

1. explain why the existing profile/version cannot represent the behavior;
2. remain implementable by a third-party backend/Reader;
3. define compatibility behavior;
4. update contract tests and documentation;
5. coordinate with the mecon-backend reference implementation without making it normative.

Legacy compatibility belongs in migration adapters, not in the target contract.

## Upstream changes

Keep upstream MeshCore ancestry intact. Put new behaviour in this project's own files: a hook, `src/helpers/iface/` or an added variant. A change inside an upstream file costs work at every upstream release, so it needs a row in the [upstream delta register](docs/UPSTREAM_DELTA.md) that says why it cannot be an extension. CI fails without one (`ci/upstream_check.py`). New MeshCore releases should be merged and tested across every supported board/role.

## Hardware claims

Do not describe a target or behavior as hardware-verified unless it was tested on the named physical board. CI/build success is not hardware verification.