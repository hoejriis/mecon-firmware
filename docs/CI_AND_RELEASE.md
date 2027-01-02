# CI and release

How a change is checked and how a release is made. The development forge is git.deimos.dk; the GitHub repository is a mirror of the source and documentation.

## Where things live

| On the forge | On the GitHub mirror |
|---|---|
| Issues, pull requests, CI runs, releases and release assets | Source and documentation, as pushed to `main` |

Release assets (images, manifests, `update-set.json`) exist only on the forge's [releases page](https://git.deimos.dk/hoejriis/mecon-firmware/releases); the mirror carries none. The workflow files live in `.github/workflows/` and run on the forge's runners only; no CI runs on the GitHub mirror. `ci/doc_links.py` keeps the documentation's links to the forge to its tracker, CI and releases paths.

## The CI workflow

`ci.yml` is the one check a pull request needs: its `gate` job fails when any job it calls failed or was cancelled, and a called workflow with nothing to do counts as passed.

| Job | What it does |
|---|---|
| `changes` | Decides whether the heavy jobs may run (`ci/heavy_gate.py`, see below). Decides from the changed paths which workflows have work (`ci/ci_paths.py`), whether a push to `main` runs the full set or the gate subset (`ci/main_inherit.py`, below), and checks the documentation links (`ci/doc_links.py`) and that every upstream file changed here has a row in the [upstream delta register](UPSTREAM_DELTA.md) (`ci/upstream_check.py`, which also puts the counts in the run's summary). |
| `unit` | `run-unit-tests.yml`: the native unit tests, the generated-file checks and the release-key tool tests. |
| `floor` | `floor-layout.yml`: every nRF52 build with a security floor page ends its image below it (`ci/floor_layout.py`). |
| `sim` | `sim-tests.yml`: the simulated-board suite (`docs/SIMULATION.md`), planned by `ci/sim_plan.py` from the source areas in `ci/sim_areas.py`. |
| `boards` | `target-boards.yml`: compiles the boards the project intends to verify on hardware, planned by `ci/board_plan.py`. A pull request builds those its change reaches (see below). |
| `mutation` | `mutation.yml`: breaks one piece of code at a time (`sim/mutate.sh`) and requires the tests that guard it to fail. A pull request runs the mutants its change touches; the full set runs weekly on `main`. |
| `gate` | The one verdict. It reads each simulator shard's newest attempt (`ci/shard_rerun.py`). |

### Heavy jobs run on an approved head

- On a pull request, `sim`, `boards` and `mutation` run only once a review approves the current head. Until then `gate` is red and says "heavy jobs wait for an approval of this head", which is expected. The documentation links, `unit` and `floor` run on every push.
- So push freely and ask for review; the heavy jobs follow the approval. The approval starts a run by itself. A push makes the approval stale, and the new head needs its own.
- An approval counts when it names the head commit, is official (from somebody who may approve a merge), is not dismissed, and is that reviewer's newest approval or change request on that commit.
- To run them on a head without an approval, set the `full-ci` label on a ready pull request. It runs the full sets, and it takes effect on the next run: a push, or a re-run from the run's page.
- One run does the heavy jobs of a head. A second run of the same head, started by an approval or by reopening the pull request, starts none while the first is going, nor after it passed or failed. So a new approval does not retry a failed job: rerun that job in the run that has it (below), or that whole run. A cancelled run, or one whose unit tests failed, does not count, and the next approval starts the jobs.
- When the reviews cannot be read, the heavy jobs run. Pushes to `main` and runs by hand do not look at reviews.

### A head that only merged `main`

Merging `main` into an approved pull request makes a new head, which needs its own approval. It does not repeat what the earlier head already showed (`ci/reuse_head.py`):

- It applies when the new head is an earlier head plus merges of `main`, the change is line for line the same, and the earlier head's `gate` passed.
- **Simulator:** only the tests that both sides reach run: the pull request, and what `main` brought in since. When `main` brought in something that plans the whole suite (a shared source, the harness, `docs/contract/`), the simulator runs as for any head.
- **Mutants:** a mutant runs again only when `main` changed its file, or a test it runs or anything that test is planned for.
- **Board builds** always run: two changes that each fit the size budget can overrun it together.
- Merge `main`, do not rebase, to keep the earlier head's results: a rebased head has no earlier head to compare with.
- One line changed beside the merge, a change to these rules, to the approval gate or to the simulator's or the mutation workflow, or any error reading the forge runs everything the change plans. So does the `full-ci` label.

The `changes` job says which earlier head counts, and why or why not, in the step "Which earlier head's results count"; the gate's log names it. The plan is a match on names and areas, so it can miss an interaction between two changes. A merge to `main` runs the gate subset when its tree is the one the pull request tested, so nothing repeats the whole suite there until a nightly run of it exists (Issue #183).

A documentation-only change starts no build or test job, only `changes` and `gate`.

### Boards a pull request builds

| The change | Builds |
|---|---|
| One `variants/` directory | that board's envs |
| One role's own sources (`examples/<role>/`, its screens) | that role on the Heltec V3 and in each of its envs that the stack gate checks |
| Any other firmware source | ten envs in two jobs: the V3's standalone Companion and Repeater, and the eight nRF52 envs that the stack gate checks. The nRF52 loader too, when the change reaches it |
| The build job (the workflow, its tools, the plan) | the same ten envs and the loader |
| Rows of `ci/size-budget.txt` | the envs of those rows |
| What every build shares (`platformio.ini` outside its native test sections, `boards/`, the library lock), or the label `full-ci` | every env |

So a pull request can pass and still put another env over its size budget. That env is checked in the next run that builds every env, the nightly at the latest.

A push to `main` that merges a pull request has one of three outcomes (`ci/main_inherit.py`):

- **Gate subset** (the unit tests; no simulator shard, board build or mutant): the pull request's `gate` passed and the push has exactly the tree it tested, which is the case when `main` did not move under the pull request.
- **Scoped run**: that `gate` passed but `main` moved, so the trees differ. The simulator tests and target boards are planned as for a pull request, from the files `main` brought under the pull request together with the pull request's own change. A file every build or test depends on still selects everything. The size budgets compared are those of `main` before the merge and of the pull request's head.
- **Full set** (every simulator test and every target board): the gate on the pull request's head did not pass, the pull request or its changed files cannot be read, or the run was started by hand.

No push to `main` runs a mutation spot check. `PR Build Check` follows the same three outcomes: nothing, its pull request list, or its whole list. The `changes` job decides it in the step "Main run: full set or gate subset" and writes the reason to the run summary. Size budgets are checked by the pull request's board builds, and a tag builds its own release artefacts.

### A failed simulator shard

Do not push again to retry a shard. When its failure is not caused by the change:

1. Save the failed shard's log: the rerun replaces it.
2. On the run's page, rerun that one job, `sim (4 of 5)` for example. It takes about 40 minutes, not a full run. The simulator programs it needs are kept for three days (a run of one job builds its own).
3. When it has passed, rerun the `matrix` job, which failed for want of that shard's record. It checks the conformance matrix against what every shard did, and takes seconds.
4. Then rerun the `gate` job. The forge starts neither again by itself. The gate passes when the newest attempt of every shard passed, and `matrix` after them.

The `sim` line of the run keeps its first result; the gate's log says which attempt it read. Rerun a shard once: a second failure is a bug, or a flaky test with an Issue of its own.

### Libraries from the cache

The workflows that build or test (`sim-tests.yml`, `mutation.yml`, `target-boards.yml`, `all-boards.yml`, `pr-build-check.yml`, `run-unit-tests.yml`) keep `.pio/libdeps` in the actions cache, so a job whose libraries have not changed installs none from the PlatformIO registry. The cache key is a hash of `platformio.ini`, the `variants/*/platformio.ini` files, `ci/lib-lock.json`, `arch/` and the `library.json` files under `lib/`, with the job and, where they differ between runs, its environments. A library named by a version range therefore stays at the cached version until one of these files changes. The Sunday drift set of `all-boards.yml` takes no cache, since it is there to see what the registry offers today for a range. A job that starts from another job's cache saves only its own environments' folders. Only runs on `main`, nightly runs and runs by hand save: a pull request restores the cache but never writes it, so a change under review cannot place libraries that `main` then uses. To fetch everything again, raise the `v1` in the keys. Platforms and tools are not in this cache, and release builds (`signed-release.yml`) use none.

## Other workflows

| Workflow | Trigger | What it does |
|---|---|---|
| `all-boards.yml` | Nightly, by hand | Compiles every PlatformIO environment in the repository, in shards, against `ci/known-upstream-failures.txt`. `ci/nightly_plan.py` packs the shards by family (platform and IDF library set) and estimated minutes, so a toolchain or library rebuild is paid in as few shards as fit and each shard stays under about 35 minutes. `ci/drift_envs.py` picks the environments for a rebuild of an unchanged commit, and `ci/core_dir.py` gives each shard its PlatformIO core directory. Compiling is not a hardware-support claim. |
| `sim-tests.yml` | Nightly (00:10 UTC), by hand, and called by `ci.yml` | Nightly, runs the whole simulator suite on `main` in shards (`ci/sim_pack.py` decides how many), two at a time, on the nightly runners. A run that planned tests and ran none fails (`tests-ran`). It skips a commit that a finished scheduled run already tested. `ci/night_sim.py` posts the commit status `nightly / sim` and, when a test, a shard or the conformance matrix fails, opens or comments on one Issue naming each shard and its failed tests. The result is advisory. A run by hand with `report` posts `nightly / sim (by hand)` and prints the Issue text instead. |
| `target-boards.yml` | Nightly (22:35 UTC), by hand, and called by `ci.yml` | Nightly, builds every target board on `main` (the list in `ci/board_plan.py`) on the nightly runners and checks the size budgets, so a board that a pull request or a scoped push to `main` did not build is still built and checked. It skips a commit that a finished scheduled run already tested. A failed or cancelled run opens or comments on the Issue "Nightly target boards failed". The result is advisory. |
| `pr-build-check.yml` | Push to `main` | The upstream pull-request build check; builds nothing when the push runs the gate subset, and the shorter list on a scoped run. |
| `forge-watch.yml` | Every two hours | Runs `ci/forge_alarm.py watch`: raises one tracking Issue for a release left as a draft too long (`tools/draft_releases.py` decides which) or a nightly that did not start. |
| `signed-release.yml` | A `vX.Y.Z` tag | Builds a release; see below. |

`ci/forge_alarm.py alarm` opens or comments on one Issue per cause, and the nightly and weekly workflows call it when they fail. `ci/release-variants.json` lists the release variants.

`ci/size-budget.txt` holds each build's size when it was last measured. A pull request fails when a build is over its row by more than the margin of its family (`ci/size_check.py`): 8 KB of flash on ESP32, 6 KB on nRF52, and 1 KB of static RAM on both. The message names the build, its growth and what is left of the part. `all-boards.yml` measures its builds every night, and `ci/size_baseline.py` opens one pull request that updates the rows when a size has moved by more than a quarter of its margin. The release variants are measured every night and the other rows once a week. If CI has not started on that pull request, an approving review starts it.

## A release

A release is a `vX.Y.Z` tag on a commit of `main` ([versioning and releases](VERSIONING_AND_RELEASES.md)). Pushing the tag runs `signed-release.yml`, which builds every variant in `ci/release-variants.json` and leaves a draft pre-release with the unsigned images. A person then signs the set with `tools/sign_release_by_hand.sh` on the signing host and publishes the release with its notes ([release keys](RELEASE_KEYS.md#how-a-release-is-signed)). A tag alone signs nothing.
