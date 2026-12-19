"""The PlatformIO core directory an env of the nightly All boards build uses (Issue #91).

A shard builds about 20 envs one after another in one job. PlatformIO keeps a platform under platforms/<name>, so two
envs that name the same platform (espressif32) at different sources cannot share a core directory: the second install
takes the plain platforms/espressif32 path from the first. The hybrid ESP-IDF envs (the Heltec V3, WSL3 and V4 TFT
builds: custom_sdkconfig on the pioarduino platform) read builder/build_lib from platforms/espressif32 and fail
without it, which is what the nightly of 2026-12-19 did after a stock espressif32@6.x env had built first in the same
shard. The pull request's board builds never meet this: they build one env per job.

So each family gets its own directory:
- the ESP32-C6 envs: ~/.platformio-stock (their stock IDF libraries, docs/PLATFORM.md);
- envs on the registry's stock espressif32 (platformio/espressif32@...): ~/.platformio-esp32-stock;
- the other heltec_v4_* envs: ~/.platformio-v4 (their own rebuilt IDF libraries);
- everything else: the runner's default directory (printed as an empty line: the caller unsets the variable).

Usage: core_dir.py <pio-config.json> <env>   (the file from `pio project config --json-output`)
"""
import json
import os
import sys


def platform_of(config, env):
    """The env's resolved platform value, or '' when the env or the option is missing."""
    for section, items in config:
        if section == "env:" + env:
            for key, value in items:
                if key == "platform":
                    return str(value)
    return ""


def is_stock_esp32(platform):
    p = platform.strip()
    return p in ("espressif32", "platformio/espressif32") or p.startswith(("platformio/espressif32@", "espressif32@"))


def core_dir(env, platform, home):
    if "C6" in env or "c6" in env:
        return os.path.join(home, ".platformio-stock")
    if is_stock_esp32(platform):
        return os.path.join(home, ".platformio-esp32-stock")
    if env.startswith("heltec_v4_"):
        return os.path.join(home, ".platformio-v4")
    return ""


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    with open(argv[1]) as f:
        config = json.load(f)
    print(core_dir(argv[2], platform_of(config, argv[2]), os.path.expanduser("~")))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
