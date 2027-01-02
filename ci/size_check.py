"""ci/size_check.py: the Size budget step of .github/workflows/target-boards.yml.

Two checks per built env, from the memory.json files the build jobs record:
  1. growth: flash and static RAM stay within the env's row in ci/size-budget.txt (the size last measured, which the
     nightly keeps up to date, ci/size_baseline.py) plus the margin of its family, MARGIN;
  2. headroom floor (nRF52 only): the flash left of the part must not fall below FLOOR_FAIL
     (fail) and warns below FLOOR_WARN. The part size is the figure the build itself prints
     ("Flash: ... (used N bytes from PART bytes)"), recorded as flash[1]; no hand table.
An nRF52 env is one whose recorded PlatformIO platform is Nordic nRF52; an env with no recorded
platform or an nRF52 env with no reported part size fails, so the floor cannot be skipped silently.
"""
import glob
import json
import sys

# (flash, static RAM) a build may grow over its row before a pull request fails. From the 53 commits that raised a row in
# December 2026: these flash margins cover the largest single raise in 34 of 37 (ESP32) and 18 of 25 (nRF52) of them. One
# ESP32 build also came out 4.9 KB larger on one day than on the day before, with no change in this repository (Issue #41).
MARGIN = {'ESP32': (8192, 1024), 'nRF52': (6144, 1024)}
FLOOR_FAIL = 4096
FLOOR_WARN = 8192


def read_budget(text):
    budget = {}
    for line in text.splitlines():
        f = line.split('#', 1)[0].split()
        if f:
            budget[f[0]] = (int(f[1]), int(f[2]))
    return budget


def is_nrf52(d):
    return 'nrf52' in (d.get('platform') or '').lower()


def margin(d):
    return MARGIN['nRF52' if is_nrf52(d) else 'ESP32']


def read_sizes(root):
    """{env: its memory.json} for every one below root."""
    out = {}
    for p in glob.glob(root + '/**/memory.json', recursive=True):
        with open(p) as f:
            d = json.load(f)
        out[d['env']] = d
    return out


def check(budget, now, full=False):
    """Return (errors, warnings) for budget {env: (flash, ram)} and now {env: memory.json dict}."""
    bad, warn = [], []
    for env in sorted(now):
        d = now[env]
        if env not in budget:
            bad.append(f'{env}: no budget in ci/size-budget.txt')
            continue
        for i, k in enumerate(('flash', 'ram')):
            if not d.get(k):
                bad.append(f'{env}: {k} not reported by the build')
                continue
            used, part = d[k]
            grown, room = used - budget[env][i], margin(d)[i]
            if grown > room:
                left = f'{part - used:,} B of the {part:,} B' if part else 'an unreported part of the'
                bad.append(f'{env}: {k} {used:,} B is {grown:,} B over its row of {budget[env][i]:,} B, and the margin is '
                           f'{room:,} B; {left} {"flash part" if k == "flash" else "RAM"} is free')
        if not d.get('platform'):
            bad.append(f'{env}: platform not recorded by the build, so the nRF52 flash floor cannot be applied')
        elif is_nrf52(d) and d.get('flash'):
            used, part = d['flash']
            if not part:
                bad.append(f'{env}: nRF52 flash part size not reported by the build')
                continue
            free = part - used
            if free < FLOOR_FAIL:
                bad.append(f'{env}: only {free:,} B of the {part:,} B flash part is free, under the floor of '
                           f'{FLOOR_FAIL:,} B (shrink the build; raising its row will not help)')
            elif free < FLOOR_WARN:
                warn.append(f'{env}: {free:,} B of the {part:,} B flash part is free, under {FLOOR_WARN:,} B')
    # a pull request builds a subset (the plan job); every budgeted env must be built only on a full run
    if full:
        for env in sorted(set(budget) - set(now)):
            bad.append(f'{env}: in ci/size-budget.txt but not built by this workflow')
    return bad, warn


def main(argv):
    budget_path, now_dir, full = argv[1], argv[2], argv[3] == 'true'
    budget = read_budget(open(budget_path).read())
    now = read_sizes(now_dir)
    bad, warn = check(budget, now, full)
    print()
    for w in warn:
        print('WARNING: ' + w)
        print('::warning::' + w, file=sys.stderr)
    if bad:
        print('**Size budget: over** (shrink the build, or raise its row in this PR if the growth is intended)')
        for b in bad:
            print('- ' + b)
        for b in bad:
            print('::error::' + b, file=sys.stderr)
        return 1
    print(f'Size budget: all {len(now)} targets within ci/size-budget.txt and its margins.')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
