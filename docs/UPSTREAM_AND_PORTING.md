# Upstream and porting

mecon-firmware is a fork of [MeshCore](https://github.com/meshcore-dev/MeshCore) built on the upstream v1.19.0 release (commit `a292187`, tagged `companion-v1.19.0`, `repeater-v1.19.0` and `room-server-v1.19.0` upstream), with upstream history kept. It was built on v1.18.0 (commit `81dbae5`) until v1.19.0 was merged in. Upstream's `dev` branch is used for investigation only: a release is always built on a pinned upstream release.

## What upstream provides

These are facts about the upstream code, relevant where this project extends it:

- the Companion protocol carries a CLI: `CMD_RUN_CLI_COMMAND` (66), answered by `RESP_CODE_CLI_REPLY` (29), and a remote `TXT_TYPE_CLI_COMMAND` for repeater administration;
- radio and related preferences are shared through `CommonRadioPrefs`;
- ESP32 BLE upstream is Bluedroid. NimBLE is this project's choice ([runtime platform](PLATFORM.md)).
- from 1.19.0 the role screens live in `src/helpers/ui/` (`companion-new`, `companion-orig`, `companion-tiny`, and `server` for the Repeater, Room server and Sensor), and each board's `target.cpp` owns the screen task. A screen reaches the mesh through `BaseChatMesh`; what this firmware's Companion screen needs beyond that comes through `src/helpers/ui/companion-new/CompanionHost.h`;
- from 1.19.0 GPS is configured through `CommonGpsPrefs` on every role, with its own CLI (`gps ...`), and the Companion keeps its preferences in `src/helpers/CompanionNodePrefs.h`.

## Patch-surface rule

Reuse upstream's configuration, CLI, board preferences, UI, radio, identity and role logic. Additions belong in the shared code under `src/helpers/`, with role, hardware and transport adapters kept thin ([architecture](ARCHITECTURE.md)). Do not add a parallel implementation of something upstream provides.

## Upgrading to a later MeshCore release

Every change to an upstream file is registered in the [upstream delta register](UPSTREAM_DELTA.md), and that register is the starting point for a merge:

1. merge the upstream release: add the upstream repository as a remote that cannot be pushed to (`git remote add upstream https://github.com/meshcore-dev/MeshCore`, `git remote set-url --push upstream DISABLED`), fetch only the release tag (`git fetch --no-tags upstream refs/tags/companion-v<x.y.z>:refs/tags/companion-v<x.y.z>`; upstream's tag names never match `v[0-9]*`, so they cannot become this firmware's version), and merge it with history;
2. review each registered hook against the new code;
3. build every target board and role, and run the unit, simulated-board and contract tests;
4. run the hardware checks on the four test boards;
5. classify every new upstream command line in the privilege table (`src/helpers/cli/CliRegistry.h`) and list it in the [CLI reference](CLI_REFERENCE.md);
6. record the new base (`MECON_UPSTREAM_BASE`, `tools/mecon_release_set.py`, the docs), re-record the stock compile failures from a full all-boards run, then release.

## Compatibility

An upstream change must not silently change the public contract. Contract and profile versions are independent of firmware and MeshCore release numbers.
