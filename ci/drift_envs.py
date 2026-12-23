"""One env per platform family: the nightly's drift set (Issue #102).

The nightly All boards build skips a commit it has already built, except on Sundays, where a dependency fetched by version
range can break an unchanged commit. When main has not moved, a full rebuild of every env is more than that check needs:
one env per distinct resolved `platform` value (the pinned pioarduino zip, the registry's stock espressif32, the other
vendors' platforms) pulls the platform and its package ranges once each, which is where drift enters. The first env in
sorted order represents its family, so the set is the same from night to night.

Usage: drift_envs.py <pio-config.json> <env> [<env> ...]   (the file from `pio project config --json-output`;
prints the chosen envs, space separated)
"""
import json
import sys

from core_dir import platform_of


def drift_envs(config, envs):
    """The first env (in the order given) of each distinct platform value."""
    seen = {}
    for env in envs:
        seen.setdefault(platform_of(config, env).strip(), env)
    return list(seen.values())


def main(argv):
    if len(argv) < 3:
        print(__doc__.strip().splitlines()[-2] + " " + __doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    with open(argv[1]) as f:
        config = json.load(f)
    print(" ".join(drift_envs(config, argv[2:])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
