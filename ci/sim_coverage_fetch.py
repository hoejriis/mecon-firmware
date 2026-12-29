#!/usr/bin/env python3
"""The measured coverage map for a pull request's simulator plan, or nothing (Issue #191).

    sim_coverage_fetch.py <server url> <repo> [out file]   (token, if any, in $FORGE_TOKEN)

The nightly `Sim coverage` workflow commits `sim-coverage-map.json` (ci/sim_coverage_map.py) to the branch BRANCH, one
commit a night: this forge keeps no artefacts a later run could fetch. This reads it back through the raw-file API.
It prints `map=<file>` when the map is usable and `map=` when it is not: no branch, no file, an API or JSON error, a map
without a source list or a made_at time, or one made more than MAX_AGE_DAYS ago. With no map the plan behaves exactly
as it did before there was one, so every failure here is quiet and the reason goes to stderr.
"""
import datetime
import json
import os
import sys
import urllib.parse
import urllib.request

BRANCH = "ci/sim-coverage-map"
FILE = "sim-coverage-map.json"
MAX_AGE_DAYS = 7


def raw_url(server, repo):
    return "%s/api/v1/repos/%s/raw/%s?ref=%s" % (server.rstrip("/"), repo, FILE, urllib.parse.quote(BRANCH, safe=""))


def http_get(url, token):
    req = urllib.request.Request(url, headers={"Authorization": "token " + token} if token else {})
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.read()


def usable(doc, now):
    """(True, "") or (False, why) for a parsed map."""
    if not isinstance(doc, dict) or not isinstance(doc.get("map"), dict) or not isinstance(doc.get("tests"), list):
        return False, "not a map"
    if not doc["map"]:
        return False, "an empty map"
    try:
        made = datetime.datetime.fromisoformat(str(doc.get("made_at", "")).replace("Z", "+00:00"))
    except ValueError:
        return False, "no made_at time"
    if made.tzinfo is None:
        return False, "made_at has no time zone"
    age = now - made
    if age > datetime.timedelta(days=MAX_AGE_DAYS):
        return False, "made %s, more than %d days ago" % (doc["made_at"], MAX_AGE_DAYS)
    if age < -datetime.timedelta(hours=1):
        return False, "made_at %s is in the future" % doc["made_at"]
    return True, ""


def fetch(server, repo, token, now=None, get=http_get):
    """The parsed map, or (None, why)."""
    now = now or datetime.datetime.now(datetime.timezone.utc)
    try:
        doc = json.loads(get(raw_url(server, repo), token))
    except Exception as e:  # noqa: BLE001 - no branch, no file, the API down, bad JSON: no map, the plan as before
        return None, "no map (%s)" % type(e).__name__
    ok, why = usable(doc, now)
    return (doc, "map from %s made %s" % (str(doc.get("sha", ""))[:8] or "?", doc["made_at"])) if ok else (None, why)


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    doc, why = fetch(argv[1], argv[2], os.environ.get("FORGE_TOKEN", ""))
    print(why, file=sys.stderr)
    if doc is None:
        print("map=")
        return 0
    out = argv[3] if len(argv) > 3 else FILE
    with open(out, "w") as f:
        json.dump(doc, f)
    print("map=%s" % out)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
