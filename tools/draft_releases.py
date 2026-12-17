#!/usr/bin/env python3
"""The releases left as drafts too long (ci/forge_alarm.py, run by .github/workflows/forge-watch.yml).

The signed release ends with a draft pre-release, so its notes can be written before anyone sees it. GitHub answers 404 by
tag for a draft, so a manager that looks a release up by tag cannot see it until it is published. This reads the
releases, one JSON object per line ({"tag_name", "draft", "created_at"}, as `gh api --paginate repos/<repo>/releases
--jq '.[] | {tag_name, draft, created_at}'` prints them), and names every draft created more than `--limit-h` hours
before now. The signed release's last step creates the draft, so its age is the time since that run succeeded.

Usage: draft_releases.py [--limit-h 6] [--now <ISO time>] < releases.jsonl
Prints one line per stale draft and exits 1 when there is one; exits 0, printing nothing, otherwise.
"""
import argparse
import json
import sys
from datetime import datetime, timezone


def parse_time(s):
    return datetime.fromisoformat(s.replace("Z", "+00:00"))


def stale(releases, now, limit_h):
    """(tag, age in whole hours) of every draft older than limit_h hours, oldest first."""
    out = []
    for r in releases:
        if not r.get("draft"):
            continue
        age_h = (now - parse_time(r["created_at"])).total_seconds() / 3600
        if age_h > limit_h:
            out.append((r["tag_name"] or "(no tag)", int(age_h)))
    return sorted(out, key=lambda t: -t[1])


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--limit-h", type=float, default=6)
    ap.add_argument("--now", default=None)
    a = ap.parse_args(argv)
    now = parse_time(a.now) if a.now else datetime.now(timezone.utc)
    releases = [json.loads(line) for line in sys.stdin if line.strip()]
    found = stale(releases, now, a.limit_h)
    for tag, age in found:
        print("%s has been a draft for %d h" % (tag, age))
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
