#!/usr/bin/env python3
"""Alarms on the forge: one tracking Issue per cause, opened, or commented on while it is open.

A scheduled run that failed or was cancelled, a release left a draft, and a nightly that never started each raise an alarm
through the forge's API with the job's token (env FORGE_TOKEN, never printed). Stdlib only.

  forge_alarm.py alarm --title T --message M     open the Issue titled T, or comment on it when one is open
  forge_alarm.py watch                           stale release drafts and an All boards nightly that did not start

Environment: FORGE_TOKEN; GITHUB_SERVER_URL, GITHUB_REPOSITORY and GITHUB_RUN_ID (set by the runner) for the API and the
run's link. `watch` reads releases (tools/draft_releases.py decides which are stale) and the All boards run list.
"""
import argparse
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timezone

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools"))
import draft_releases  # noqa: E402

NIGHTLY_LIMIT_H = 26      # the nightly runs once a day: older than this and it did not start
DRAFT_LIMIT_H = 6
NIGHTLY_WORKFLOW = "all-boards.yml"
NIGHTLY_TITLE = "Nightly All boards did not start"
DRAFT_TITLE = "Release draft left unpublished"


class ApiError(Exception):
    pass


def stamp(now):
    return now.strftime("%Y-%m-%d %H:%M UTC")


def body_text(message, run_url, now):
    """The text of a comment, or of a new Issue's body: what happened, the run and the time."""
    return "%s\n\nRun: %s\nAt: %s" % (message, run_url, stamp(now))


def run_url(server, repo, run_id):
    return "%s/%s/actions/runs/%s" % (server.rstrip("/"), repo, run_id)


def decide(open_issues, title, message, run_link, now):
    """('comment', issue number, body) when an open Issue has exactly this title, else ('create', title, body).
    The forge's search matches words, not titles, so a title that merely contains this one does not count."""
    body = body_text(message, run_link, now)
    for issue in open_issues:
        if issue.get("title") == title and not issue.get("pull_request"):
            return ("comment", issue["number"], body)
    return ("create", title, body)


def nightly_late(runs, now, limit_h=NIGHTLY_LIMIT_H):
    """(late, text): the latest scheduled or by-hand All boards run must have started within limit_h hours.
    A run's start is read from `started`, else `created` (the field names differ between forge versions); a run with
    neither is not evidence of a start. A pull request's run is not the nightly."""
    best = None
    for r in runs:
        if r.get("trigger_event") not in ("schedule", "workflow_dispatch"):
            continue
        # the query filters by workflow; if a forge ever ignored that filter, another scheduled workflow (this watch
        # itself) must not count as the nightly
        wf = r.get("workflow_id") or r.get("path")
        if wf and "all-boards.yml" not in str(wf):
            continue
        t = r.get("started") or r.get("created") or r.get("created_at") or r.get("run_started_at")
        if not t or str(t).startswith("0001-"):
            continue
        t = draft_releases.parse_time(t)
        if best is None or t > best:
            best = t
    if best is None:
        return True, "no scheduled or by-hand All boards run found in the run list"
    age = (now - best).total_seconds() / 3600
    return age > limit_h, "the last All boards run started %.1f h ago (limit %d h)" % (age, limit_h)


def release_lines(releases):
    """The JSON lines tools/draft_releases.py reads."""
    return [json.dumps({"tag_name": r.get("tag_name"), "draft": bool(r.get("draft")), "created_at": r.get("created_at")})
            for r in releases]


class Forge:
    def __init__(self, server, repo, token):
        self.base = "%s/api/v1/repos/%s" % (server.rstrip("/"), repo)
        self._token = token

    def call(self, method, path, data=None):
        url = self.base + path
        req = urllib.request.Request(url, method=method, data=None if data is None else json.dumps(data).encode(),
                                     headers={"Authorization": "token " + self._token, "Content-Type": "application/json",
                                              "Accept": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=30) as r:
                return json.loads(r.read() or "null")
        except urllib.error.HTTPError as e:
            raise ApiError("%s %s: HTTP %d" % (method, path.split("?")[0], e.code)) from None
        except (urllib.error.URLError, OSError, ValueError) as e:
            raise ApiError("%s %s: %s" % (method, path.split("?")[0], type(e).__name__)) from None

    def raise_alarm(self, title, message, run_link, now):
        q = urllib.parse.urlencode({"state": "open", "type": "issues", "q": title, "limit": 50})
        action, what, body = decide(self.call("GET", "/issues?" + q) or [], title, message, run_link, now)
        if action == "comment":
            self.call("POST", "/issues/%d/comments" % what, {"body": body})
            return "commented on Issue #%d: %s" % (what, title)
        self.call("POST", "/issues", {"title": what, "body": body})
        return "opened an Issue: %s" % title


def watch(forge, run_link, now):
    """Alarm for each stale draft and a late nightly. Returns the list of alarms raised; an API error raises ApiError."""
    raised = []
    releases = forge.call("GET", "/releases?draft=true&limit=50") or []
    stale = draft_releases.stale([json.loads(l) for l in release_lines(releases)], now, DRAFT_LIMIT_H)
    if stale:
        names = "; ".join("%s (%d h)" % t for t in stale)
        raised.append(forge.raise_alarm(DRAFT_TITLE, "A release has stayed a draft for more than %d h after its signed run: "
                                        "%s. Write its notes and publish it." % (DRAFT_LIMIT_H, names), run_link, now))
    data = forge.call("GET", "/actions/runs?workflow_id=%s&limit=50" % NIGHTLY_WORKFLOW)
    runs = data.get("workflow_runs", []) if isinstance(data, dict) else (data or [])
    late, text = nightly_late(runs, now)
    if late:
        raised.append(forge.raise_alarm(NIGHTLY_TITLE, "The nightly All boards did not start: " + text + ".", run_link, now))
    return raised


def _env():
    try:
        server, repo = os.environ["GITHUB_SERVER_URL"], os.environ["GITHUB_REPOSITORY"]
        token = os.environ["FORGE_TOKEN"]
    except KeyError as e:
        raise SystemExit("missing environment variable %s" % e.args[0])
    return server, repo, token, run_url(server, repo, os.environ.get("GITHUB_RUN_ID", "0"))


def main(argv=None):
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("alarm")
    a.add_argument("--title", required=True)
    a.add_argument("--message", required=True)
    sub.add_parser("watch")
    args = ap.parse_args(argv)
    server, repo, token, link = _env()
    forge, now = Forge(server, repo, token), datetime.now(timezone.utc)
    try:
        if args.cmd == "alarm":
            print(forge.raise_alarm(args.title, args.message, link, now))
        else:
            raised = watch(forge, link, now)
            print("\n".join(raised) if raised else "no stale draft; the nightly started in time")
    except ApiError as e:
        print("::error::%s" % e)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
