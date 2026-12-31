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
| `changes` | Decides whether the heavy jobs may run (`ci/heavy_gate.py`, see below). Decides from the changed paths which workflows have work (`ci/ci_paths.py`), whether a push to `main` runs the full set or the gate subset (`ci/main_inherit.py`, below), and checks the documentation links (`ci/doc_links.py`). |
| `unit` | `run-unit-tests.yml`: the native unit tests, the generated-file checks and the release-key tool tests. |
| `floor` | `floor-layout.yml`: every nRF52 build with a security floor page ends its image below it (`ci/floor_layout.py`). |
| `sim` | `sim-tests.yml`: the simulated-board suite (`docs/SIMULATION.md`), planned by `ci/sim_plan.py` from the source areas in `ci/sim_areas.py`. |
| `boards` | `target-boards.yml`: compiles the boards the project intends to verify on hardware, planned by `ci/board_plan.py`. |
| `mutation` | `mutation.yml`: breaks one piece of code at a time (`sim/mutate.sh`) and requires the tests that guard it to fail. A pull request runs the mutants its change touches; the full set runs weekly on `main`. |
| `gate` | The one verdict. It reads each simulator shard's newest attempt (`ci/shard_rerun.py`). |

### Heavy jobs run on an approved head

- On a pull request, `sim`, `boards` and `mutation` run only once a review approves the current head. Until then `gate` is red and says "heavy jobs wait for an approval of this head", which is expected. The documentation links, `unit` and `floor` run on every push.
- So push freely and ask for review; the heavy jobs follow the approval. The approval starts a run by itself. A push makes the approval stale, and the new head needs its own.
- An approval counts when it names the head commit, is official (from somebody who may approve a merge), is not dismissed, and is that reviewer's newest approval or change request on that commit.
- To run them on a head without an approval, set the `full-ci` label on a ready pull request. It runs the full sets, and it takes effect on the next run: a push, or a re-run from the run's page.
- One run does the heavy jobs of a head. A second run of the same head, started by an approval or by reopening the pull request, starts none while the first is going, nor after it passed or failed. So a new approval does not retry a failed job: rerun that job in the run that has it (below), or that whole run. A cancelled run, or one whose unit tests failed, does not count, and the next approval starts the jobs.
- When the reviews cannot be read, the heavy jobs run. Pushes to `main` and runs by hand do not look at reviews.

A documentation-only change starts no build or test job, only `changes` and `gate`.

A push to `main` runs the gate subset (the unit tests, no simulator shard, board build or mutant) when its tree is exactly the one its pull request's passed `gate` tested, which is the case when `main` did not move under the pull request. It runs the full set (every simulator test and every target board) when `main` moved, when the gate on the pull request's head did not pass, or when the pull request cannot be read. `PR Build Check` follows the same rule. The `changes` job decides it in the step "Main run: full set or gate subset" and writes the reason to the run summary. Size budgets are checked by the pull request's board builds, and a tag builds its own release artefacts.

### A failed simulator shard

Do not push again to retry a shard. When its failure is not caused by the change:

1. Save the failed shard's log: the rerun replaces it.
2. On the run's page, rerun that one job, `sim (4 of 6)` for example. It takes about half an hour, not a full run. The simulator programs it needs are kept for three days.
3. When it has passed, rerun the `matrix` job, which failed for want of that shard's record. It checks the conformance matrix against what every shard did, and takes seconds.
4. Then rerun the `gate` job. The forge starts neither again by itself. The gate passes when the newest attempt of every shard passed, and `matrix` after them.

The `sim` line of the run keeps its first result; the gate's log says which attempt it read. Rerun a shard once: a second failure is a bug, or a flaky test with an Issue of its own.

## Other workflows

| Workflow | Trigger | What it does |
|---|---|---|
| `all-boards.yml` | Nightly, by hand | Compiles every PlatformIO environment in the repository, in shards, against `ci/known-upstream-failures.txt`. `ci/nightly_plan.py` packs the shards by family (platform and IDF library set) and estimated minutes, so a toolchain or library rebuild is paid in as few shards as fit and each shard stays under about 35 minutes. `ci/drift_envs.py` picks the environments for a rebuild of an unchanged commit, and `ci/core_dir.py` gives each shard its PlatformIO core directory. Compiling is not a hardware-support claim. |
| `sim-tests.yml` | Nightly (00:10 UTC), by hand, and called by `ci.yml` | Nightly, runs the whole simulator suite on `main` in six shards, two at a time, on the nightly runners. It skips a commit that a finished scheduled run already tested. `ci/night_sim.py` posts the commit status `nightly / sim` and, when a test, a shard or the conformance matrix fails, opens or comments on one Issue naming each shard and its failed tests. The result is advisory. A run by hand with `report` posts `nightly / sim (by hand)` and prints the Issue text instead. |
| `mutant-report.yml` | Nightly, by hand | Runs a share of the generated mutants of the guarded modules and keeps the counts as an artefact ([generated mutants](SIMULATION.md#generated-mutants)). A survivor does not fail it. |
| `pr-build-check.yml` | Push to `main` | The upstream pull-request build check; builds nothing when the push runs the gate subset. |
| `forge-watch.yml` | Every two hours | Runs `ci/forge_alarm.py watch`: raises one tracking Issue for a release left as a draft too long (`tools/draft_releases.py` decides which) or a nightly that did not start. |
| `signed-release.yml` | A `vX.Y.Z` tag | Builds a release; see below. |

`ci/forge_alarm.py alarm` opens or comments on one Issue per cause, and the nightly and weekly workflows call it when they fail. `ci/release-variants.json` lists the release variants, and `ci/size-budget.txt` the size budget the board builds check.

## A release

A release is a `vX.Y.Z` tag on a commit of `main` ([versioning and releases](VERSIONING_AND_RELEASES.md)). Pushing the tag runs `signed-release.yml`, which builds every variant in `ci/release-variants.json` and leaves a draft pre-release with the unsigned images. A person then signs the set with `tools/sign_release_by_hand.sh` on the signing host and publishes the release with its notes ([release keys](RELEASE_KEYS.md#how-a-release-is-signed)). A tag alone signs nothing.
