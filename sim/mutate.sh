#!/bin/sh
# Mutation check: break one thing per test group, rebuild, expect that group to go red, restore.
# usage: sim/mutate.sh [name]   (run from the repo root; needs a clean tree, restores with git checkout)
#   name: run only that mutant. Exits 1 if any mutant SURVIVES (its tests still pass).
#   sim/mutate.sh --list prints the mutant names.
#   sim/mutate.sh --files prints, per mutant, its name, its topic file, the file it mutates and its test targets
#   (tab-separated), for sim/mutate_select.py to pick the mutants a change touches.
set -u
cd "$(dirname "$0")/.."
mkdir -p .sim-logs
ONLY="${1:-}"
SURVIVED=0
MATCHED=0
DRY=0
if [ "$ONLY" = "--dry" ]; then DRY=1; ONLY=""; DRY_IDS=$(mktemp); fi   # --dry: only check that every mutant's target text exists (no build, no tests)
FILES=0
if [ "$ONLY" = "--files" ]; then FILES=1; ONLY=""; fi
# Each mutant is undone with `git checkout`, which would also throw away uncommitted work: refuse a dirty tree.
if [ "$DRY" = 0 ] && [ "$FILES" = 0 ] && [ "$ONLY" != "--list" ]; then
  if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "REFUSED: uncommitted changes in tracked files; commit or stash them first (mutants are undone with git checkout)"; exit 2
  fi
fi
if [ "$ONLY" = "--list" ]; then cat sim/mutants/*.sh | grep -o "^mutate [a-z0-9_]*" | cut -d" " -f2; exit 0; fi

# --files only lists: the topic files that rebuild after their own mutants (on a full run) must not build here.
# build [env...]: those sim envs (default: all). A program a partial build left missing comes back from the clean stash.
build() {
  [ "$FILES" = 1 ] && return 0; BUILD_OK=1
  sim/build.sh "$@" > .sim-logs/mut_build.log 2>&1
  grep -q "^exit=0" .sim-logs/mut_build.log || { BUILD_OK=0; echo "BUILD FAILED"; tail -8 .sim-logs/mut_build.log; }
  unstash_missing
}

# Issue #46: a mutant rebuilds only the sim envs that compile the file it breaks, and the clean programs come back from a
# stash instead of a second build. The stash is the programs of a clean build of HEAD (the tree is refused when dirty).
ALL_ENVS=$(sim/build.sh --envs)
STASH=.sim-logs/clean-programs
stash_ok() {
  [ "$(cat "$STASH/HEAD" 2>/dev/null)" = "$(git rev-parse HEAD)" ] || return 1
  for e in $ALL_ENVS; do [ -f "$STASH/$e/program" ] || return 1; done
}
STASH_STATE=""   # this run's stash: "" not yet looked at, ready, or failed (one clean build is tried, not one per mutant)
make_stash() {
  [ "$STASH_STATE" = ready ] && return 0
  [ "$STASH_STATE" = failed ] && return 1
  if stash_ok; then
    # a run killed mid-mutant can have left a mutant's program in .pio/build: start every env from the stash
    # shellcheck disable=SC2086
    unstash $ALL_ENVS; STASH_STATE=ready; return 0
  fi
  echo "clean build of every sim env for the stash"
  rm -rf "$STASH"; build
  if [ "$BUILD_OK" = 1 ]; then
    for e in $ALL_ENVS; do mkdir -p "$STASH/$e" && cp -p ".pio/build/$e/program" "$STASH/$e/program" || { STASH_STATE=failed; return 1; }; done
    git rev-parse HEAD > "$STASH/HEAD"; STASH_STATE=ready; return 0
  fi
  STASH_STATE=failed; return 1
}
# put back the clean program of each env given (default: those missing); the objects stay, and the next build of that
# env recompiles the restored file, whose time changed
unstash() { for e in "$@"; do [ -f "$STASH/$e/program" ] && mkdir -p ".pio/build/$e" && cp -p "$STASH/$e/program" ".pio/build/$e/program"; done; return 0; }
unstash_missing() { for e in $ALL_ENVS; do [ -f ".pio/build/$e/program" ] || unstash "$e"; done; }
# the sim envs a mutated file goes into: a C or C++ file, the envs whose build has its object (PlatformIO names it
# <dir>/<stem>.o; none found: all); a Python tool, harness or CI script, or a doc, none; anything else (a header, an
# included .inc, a platformio.ini, a build script such as bin/mecon_version.py), all
envs_for() {
  case "$1" in
    tools/*.py|sim/*.py|sim/mutate.sh|ci/*.py|docs/*.md) return 0 ;;
    *.c|*.cc|*.cpp)
      base=$(basename "$1"); obj="$(basename "$(dirname "$1")")/${base%.*}.o"; found=""
      for e in $ALL_ENVS; do
        find ".pio/build/$e" -path "*/$obj" 2>/dev/null | grep -q . && found="$found $e"
      done
      echo "${found:-$ALL_ENVS}" ;;
    *) echo "$ALL_ENVS" ;;
  esac
}

# A download that fails after tools/pio_fetch.py had the packages in place (#258): say so rather than blame the mutant.
is_outage() { grep -Eq "HTTPClientError|ConnectionError|ConnectTimeout|ReadTimeout|Max retries exceeded|Connection reset|unrecognized status code '5[0-9][0-9]'" "$1"; }

# name | file | old text | new text | pytest target
mutate() {
  name="$1"; file="$2"; old="$3"; new="$4"; target="$5"
  if [ -n "$ONLY" ] && [ "$ONLY" != "$name" ]; then return 0; fi
  MATCHED=1
  if [ "$FILES" = 1 ]; then shift 4; printf '%s\t%s\t%s\t%s\n' "$name" "$TOPIC" "$file" "$*"; return 0; fi
  if [ "$DRY" = 1 ]; then
    python3 - "$file" "$old" "$new" <<'PY'
import sys
p, old, new = sys.argv[1:4]
s = open(p).read()
if old not in s:
    print("TARGET MISSING: %s in %s" % (sys.argv[0], p)); sys.exit(1)
if old == new:
    print("NO-OP MUTANT in %s" % p); sys.exit(1)
if s.count(old) > 1:
    # mutate() replaces only the first occurrence, which may be the wrong one: make the target unique
    print("AMBIGUOUS TARGET (%d occurrences) in %s" % (s.count(old), p)); sys.exit(1)
PY
    if [ $? -ne 0 ]; then echo "  -> $name"; SURVIVED=1; fi
    # The test it names must exist too: a renamed test or parameter id made a mutant error out only in the nightly.
    case "$target" in
      unit:*) [ -d "test/${target#unit:}" ] || { echo "TEST MISSING: $target  -> $name"; SURVIVED=1; } ;;
      *) printf '%s\t%s\n' "$name" "$target" >> "$DRY_IDS" ;;
    esac
    return 0
  fi
  # the stash comes from the clean tree, before the mutant is written
  if ! make_stash; then echo "ERROR: $name: the clean build for the stash failed (not the mutant)"; SURVIVED=1; return 0; fi
  # interrupted while the mutant is in the tree: put the source and every program back before exiting
  ENVS=""
  # shellcheck disable=SC2086
  trap 'git show "HEAD:$file" > "$file"; unstash $ALL_ENVS; exit 130' INT TERM HUP
  python3 - "$file" "$old" "$new" <<'PY'
import sys
p, old, new = sys.argv[1:4]
s = open(p).read()
assert old in s, "mutation target not found: " + old
open(p, "w").write(s.replace(old, new, 1))
PY
  if [ $? -ne 0 ]; then echo "TARGET MISSING: $name (the code it mutates has changed; update the mutant)"; SURVIVED=1; trap - INT TERM HUP; return 0; fi
  ENVS=$(envs_for "$file")
  echo "MUTANT $name builds: ${ENVS:-no sim env}"
  if [ -n "$ENVS" ]; then
    # Link each env again: the program in place is the stashed clean one, but the build judges it by its inputs at its
    # last build. A mutant that repeats the one before it (the same change to the same file) leaves those inputs as they
    # were, so nothing was linked and its tests ran the clean program (59 survivors of the weekly run of 2026-12-20).
    for e in $ENVS; do rm -f ".pio/build/$e/program"; done
    # shellcheck disable=SC2086
    build $ENVS
  else BUILD_OK=1; fi
  if [ "$BUILD_OK" = 0 ]; then
    # a mutant that does not compile proves nothing, and the tests would run the previous binaries: an error
    if is_outage .sim-logs/mut_build.log; then echo "INFRASTRUCTURE: $name: a PlatformIO download failed in the build; no verdict on the mutant"
    else echo "ERROR: $name does not build (fix the mutant)"; fi
    SURVIVED=1
    # shellcheck disable=SC2086
    git show "HEAD:$file" > "$file"; unstash $ENVS; trap - INT TERM HUP; return 0
  fi
  case "$target" in
    unit:test_kiss_modem) sim/run.sh pio test -e native_kiss_modem -f test_kiss_modem > ".sim-logs/mut_$name.log" 2>&1 ;;   # its own env
    unit:*) sim/run.sh pio test -e native -f "${target#unit:}" > ".sim-logs/mut_$name.log" 2>&1 ;;
    # no .pyc: Python tells one by the source's size and whole second, so the next mutant of the same file could run this one's
    *) sim/run.sh env PYTHONDONTWRITEBYTECODE=1 python3 -m pytest $target -q -x -p no:cacheprovider > ".sim-logs/mut_$name.log" 2>&1 ;;
  esac
  rc=$?
  echo "MUTATION $name -> exit $rc : $(tail -1 ".sim-logs/mut_$name.log")"
  # Only a failing test counts as caught. pytest exits 1 for failed tests and 2-5 for usage, collection or internal
  # errors; a missing tool is 126/127. The unit runner exits non-zero for a build error too, so it needs a failed case.
  verdict=error
  if [ $rc -eq 0 ]; then verdict=survived
  else case "$target" in
    # a test that crashes on the broken code (a read past a guard page) caught it too: a build error prints no signal
    unit:*) grep -Eq "test cases: [0-9]+ failed|[0-9]+ failed, [0-9]+ succeeded|\[FAILED\]|Program received signal" ".sim-logs/mut_$name.log" && verdict=caught ;;
    *) [ $rc -eq 1 ] && grep -Eq "[0-9]+ failed" ".sim-logs/mut_$name.log" && verdict=caught ;;
  esac; fi
  if [ "$verdict" = survived ]; then echo "SURVIVED: $name (its tests still pass with the code broken)"; SURVIVED=1; fi
  if [ "$verdict" = error ]; then
    if is_outage ".sim-logs/mut_$name.log"; then echo "INFRASTRUCTURE: $name: a PlatformIO download failed in the test run; no verdict on the mutant"
    else echo "ERROR: $name (exit $rc without a failing test: the test run itself broke)"; fi
    SURVIVED=1
  fi
  # restore from HEAD by content: `git checkout` does nothing for a same-size edit made within the index timestamp's second
  # (git calls the file unmodified), which left a protocol-level mutant in the tree on 2026-10-17
  git show "HEAD:$file" > "$file"
  # and the clean programs of the envs the mutant built, so the next test does not run the mutant's binary
  # shellcheck disable=SC2086
  unstash $ENVS
  trap - INT TERM HUP
}

# The mutants live in sim/mutants/*.sh, one file per topic. They are sourced in file-name order into this shell, so a
# variable a file sets is seen by the files after it. A new topic gets its own file, numbered after the ones it uses.
for f in sim/mutants/*.sh; do TOPIC="$f"; . "./$f"; done
[ "$FILES" = 1 ] && exit 0

# --dry ends here, after every mutant above has had its target checked (it used to exit two thirds of the way down)
if [ "$DRY" = 1 ]; then
  # Every pytest id a mutant names must collect: one collection for all of them.
  if python3 -c "import pytest" 2>/dev/null; then
    if ! cut -f2 "$DRY_IDS" | tr ' ' '\n' | sort -u | xargs python3 -m pytest --collect-only -q -p no:cacheprovider > "$DRY_IDS.out" 2>&1; then
      grep -E "^ERROR: not found|no match in any of" "$DRY_IDS.out" | head -20
      echo "TEST ID MISSING: a mutant names a test that does not collect (above)"; SURVIVED=1
    fi
  else
    echo "pytest is not installed: the test ids the mutants name were not checked"
  fi
  rm -f "$DRY_IDS" "$DRY_IDS.out"
  [ "$SURVIVED" = 0 ] && echo "DRY CHECK: every mutant target and test exists"; exit $SURVIVED
fi
echo "RESTORED; final clean run:"
if [ -z "$ONLY" ] && [ "$DRY" = 0 ]; then build; sim/run.sh python3 -m pytest sim/tests -q -p no:cacheprovider 2>&1 | tail -3; fi
# One mutant: no suite. The clean programs came back from the stash (#46), so the next test does not run the mutant's
# binary; the objects the mutant built are recompiled by the next build of those envs.
if [ -n "$ONLY" ] && [ "$DRY" = 0 ] && [ "$MATCHED" = 1 ]; then echo "clean programs restored from the stash"; fi
if [ -n "$ONLY" ] && [ "$DRY" = 0 ] && [ "$MATCHED" = 0 ]; then
  echo "NOT RUN: mutant '$ONLY' was listed but never reached (is it after the end of the list?)"; SURVIVED=1
fi
exit $SURVIVED
