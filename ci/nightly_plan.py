"""The shards of an All boards run, and which envs a nightly builds (the rotation that fits the nightly lane).

Every env builds once a week on the nightly runners: a scheduled run builds the release variants (ci/release-variants.json,
the envs a signed release ships) every night, and one seventh of the other envs, chosen by ISO weekday (Monday takes the
1st, 8th, 15th ... of the sorted rest, Tuesday the 2nd, 9th ...). A run by hand and a pull request build every env.
Shards are packed by estimated minutes, not dealt round-robin (Issue #141). A shard pays a setup for each family it
builds (the platform's toolchain, and for a hybrid IDF env its rebuilt library set: about 10 to 15 minutes on the nightly
runner), then about ENV_MIN per env. Dealing a night's 108 envs round-robin into 8 shards put most families in every
shard, and run 1044 (2026-12-28) took 40 to 79 minutes a shard. So the envs of one family stay together, a family too
large for one shard is split, and the parts are packed into as few shards as keep each under SHARD_BUDGET_MIN and
SHARD_MAX envs.

Usage: nightly_plan.py <pio-config.json> [--weekday N | --drift] [--nightly BOOL] [--shard-max N]
  with --weekday: the rotation for that ISO weekday (1 Monday ... 7 Sunday); with --drift: the drift set of
  ci/drift_envs.py (one env per platform family, for a Sunday on which main has not moved); without either, every env.
Prints the shard list as JSON ([{"id": 0, "envs": "a b c", "nightly": false}, ...]) and, on stderr, a summary.

       nightly_plan.py --built <commit sha>   (the forge's run list of all-boards.yml on stdin)
  prints true when a finished scheduled run on today's weekday, within the last 8 days, tested that commit (so this
  weekday's slice is built and the night may skip it), else false.
"""
import argparse
import datetime
import json
import os
import sys

SHARD_MAX = 14
# The cost model, in minutes on the 1-CPU nightly runner (run 1044's env lines: most envs 2 to 4, a hybrid IDF library
# rebuild 9 to 15). The budget leaves the 45-minute job cap a margin for checkout, cache and a slow download.
ENV_MIN = 3
SETUP_MIN = 3
HYBRID_SETUP_MIN = 12
SHARD_BUDGET_MIN = 35
EXCLUDED = ("env:native", "env:idf5_")   # the host test builds and the IDF library helpers: not boards
VARIANTS_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "release-variants.json")


def all_envs(config):
    """Every board env of a `pio project config --json-output` document, sorted."""
    return sorted(s[0][4:] for s in config if s[0].startswith("env:") and not s[0].startswith(EXCLUDED))


def release_variants(path=VARIANTS_FILE):
    with open(path) as f:
        return [v["variant"] for v in json.load(f)["variants"]]


def day_envs(envs, variants, weekday):
    """The envs of one nightly: every release variant, and the weekday's seventh of the others (sorted, every 7th)."""
    if not 1 <= weekday <= 7:
        raise ValueError("weekday is the ISO weekday, 1 to 7")
    fixed = set(variants)
    rest = [e for e in sorted(envs) if e not in fixed]
    picked = {e for i, e in enumerate(rest) if i % 7 == weekday - 1}
    return [e for e in sorted(envs) if e in fixed or e in picked]


def _option(config, env, key):
    for section, items in config or ():
        if section == "env:" + env:
            for k, v in items:
                if k == key:
                    return str(v)
    return ""


def family(config, env):
    """(the PlatformIO core directory family, platform, IDF library set) of an env: envs with the same key share a
    toolchain install and a library build within one shard."""
    import core_dir   # beside this file: ci/ is the script's directory
    platform = _option(config, env, "platform")
    return (core_dir.core_dir(env, platform, ""), platform, _option(config, env, "custom_sdkconfig"))


def setup_min(key):
    if key == ("", "", ""):
        return 0   # no config given: names only, no family is known
    return HYBRID_SETUP_MIN if key[2] else SETUP_MIN


def _parts(envs, config, shard_max):
    """The families of envs, each split into parts that fit one shard: [(minutes, [envs])]."""
    fams = {}
    for env in sorted(envs):
        fams.setdefault(family(config, env), []).append(env)
    parts = []
    for key in sorted(fams):
        setup = setup_min(key)
        per = max(1, min(shard_max, (SHARD_BUDGET_MIN - setup) // ENV_MIN))
        members = fams[key]
        for i in range(0, len(members), per):
            chunk = members[i:i + per]
            parts.append((setup + ENV_MIN * len(chunk), chunk))
    return parts


def shards(envs, nightly, shard_max=SHARD_MAX, config=None):
    """Shards packed by estimated minutes: each family's parts (see _parts) go, longest first, to the least loaded of n
    shards; n is the smallest count, from the total over SHARD_BUDGET_MIN up, at which no shard is over the budget or
    holds more than shard_max envs. One empty shard for no envs."""
    parts = sorted(_parts(envs, config, shard_max), key=lambda p: (-p[0], p[1]))
    if not parts:
        return [{"id": 0, "envs": "", "nightly": nightly}]
    total = sum(m for m, _ in parts)
    n = max(1, -(-total // SHARD_BUDGET_MIN))
    while True:
        bins = [[0, []] for _ in range(n)]
        for minutes, chunk in parts:
            fits = [b for b in bins if len(b[1]) + len(chunk) <= shard_max]
            b = min(fits or bins, key=lambda x: (x[0], len(x[1])))
            b[0] += minutes
            b[1].extend(chunk)
        if all(b[0] <= SHARD_BUDGET_MIN and len(b[1]) <= shard_max for b in bins) or n >= len(parts):
            break
        n += 1
    out = [sorted(b[1]) for b in bins if b[1]]
    out.sort()
    return [{"id": i, "envs": " ".join(s), "nightly": nightly} for i, s in enumerate(out)]


def night_day(when):
    """The weekday a night belongs to: read six hours back, so a run that starts after midnight is the evening's."""
    return (when - datetime.timedelta(hours=6)).isoweekday()


def _time(r):
    v = r.get("started") or r.get("created") or ""
    try:
        return datetime.datetime.fromisoformat(v.replace("Z", "+00:00"))
    except ValueError:
        return None


def slice_built(runs, sha, now):
    """Whether a finished scheduled All boards run on now's weekday, within the last 8 days, tested sha."""
    day = night_day(now)
    for r in runs:
        if r.get("workflow_id") != "all-boards.yml" or r.get("trigger_event") != "schedule":
            continue
        if r.get("status") not in ("success", "failure") or r.get("commit_sha") != sha:
            continue
        t = _time(r)
        if t and now - t <= datetime.timedelta(days=8) and night_day(t) == day:
            return True
    return False


def main(argv):
    if len(argv) == 3 and argv[1] == "--built":
        runs = json.load(sys.stdin).get("workflow_runs", [])
        print("true" if slice_built(runs, argv[2], datetime.datetime.now(datetime.timezone.utc)) else "false")
        return 0
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("config")
    group = ap.add_mutually_exclusive_group()
    group.add_argument("--weekday", type=int)
    group.add_argument("--drift", action="store_true")
    ap.add_argument("--nightly", default="false")
    ap.add_argument("--shard-max", type=int, default=SHARD_MAX)
    args = ap.parse_args(argv[1:])
    with open(args.config) as f:
        config = json.load(f)
    envs = all_envs(config)
    total = len(envs)
    if args.drift:
        import drift_envs   # beside this file: ci/ is the script's directory
        envs = drift_envs.drift_envs(config, envs)
    if args.weekday is not None:
        envs = day_envs(envs, release_variants(), args.weekday)
    out = shards(envs, args.nightly == "true", args.shard_max, config)
    print("%d of %d environments in %d shards" % (len(envs), total, len(out)), file=sys.stderr)
    print(json.dumps(out))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
