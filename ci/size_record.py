"""One build's RAM and flash as memory.json, from its PlatformIO log (target-boards.yml and all-boards.yml).

Usage: size_record.py <env> <build log> <memory.json>
Read by ci/size_check.py (the size budget) and ci/size_baseline.py (the nightly's re-baseline)."""
import hashlib
import json
import os
import re
import sys


def record(env, log, root="."):
    def used(kind):
        # the last one: the log may hold an IDF library build before the env's own
        m = re.findall(kind + r":\s*\[[^\]]*\]\s*[\d.]+% \(used (\d+) bytes from (\d+) bytes\)", log)
        return [int(m[-1][0]), int(m[-1][1])] if m else None
    # The image's SHA-256, so two builds of one commit on different days and runners can be compared (#220)
    image = next((p for p in (os.path.join(root, ".pio/build", env, n) for n in ("firmware.bin", "firmware.hex"))
                  if os.path.exists(p)), None)
    sha = None
    if image:
        with open(image, "rb") as f:
            sha = hashlib.sha256(f.read()).hexdigest()
    # The PlatformIO platform from the build banner ("PLATFORM: Nordic nRF52 (x) > board"): the board's family
    pm = re.findall(r"PLATFORM:\s*([^(>\n]+?)\s*(?:\(|>|$)", log, re.M)
    return {"env": env, "ram": used("RAM"), "flash": used("Flash"), "image": image and os.path.basename(image),
            "sha256": sha, "platform": pm[-1] if pm else None}


def main(argv):
    env, log, out = argv[1:4]
    with open(log) as f:
        d = record(env, f.read())
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "w") as f:
        json.dump(d, f)
    print(json.dumps(d))


if __name__ == "__main__":
    main(sys.argv)
