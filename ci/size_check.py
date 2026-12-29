"""ci/size_check.py: the Size budget step of .github/workflows/target-boards.yml.

Two checks per built env, from the memory.json files the build jobs record:
  1. growth: flash and static RAM stay within the env's row in ci/size-budget.txt;
  2. headroom floor (nRF52 only): the flash left of the part must not fall below FLOOR_FAIL
     (fail) and warns below FLOOR_WARN. The part size is the figure the build itself prints
     ("Flash: ... (used N bytes from PART bytes)"), recorded as flash[1]; no hand table.
An nRF52 env is one whose recorded PlatformIO platform is Nordic nRF52; an env with no recorded
platform or an nRF52 env with no reported part size fails, so the floor cannot be skipped silently.
"""
import glob
import json
import sys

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
            if d[k][0] > budget[env][i]:
                bad.append(f'{env}: {k} {d[k][0]:,} B is over its budget of {budget[env][i]:,} B '
                           f'(+{d[k][0] - budget[env][i]:,} B)')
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
    now = {}
    for p in glob.glob(now_dir + '/**/memory.json', recursive=True):
        d = json.load(open(p))
        now[d['env']] = d
    bad, warn = check(budget, now, full)
    print()
    for w in warn:
        print('WARNING: ' + w)
        print('::warning::' + w, file=sys.stderr)
    if bad:
        print('**Size budget: over** (raise the budget in this PR if the growth is intended)')
        for b in bad:
            print('- ' + b)
        for b in bad:
            print('::error::' + b, file=sys.stderr)
        return 1
    print(f'Size budget: all {len(now)} targets within ci/size-budget.txt.')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
