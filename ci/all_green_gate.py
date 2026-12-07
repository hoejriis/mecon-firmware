#!/usr/bin/env python3
"""The required `all-green` check for a pull request, as a gate that runs for seconds each time
(.github/workflows/all-green.yml).

Branch protection names one stable check instead of the per-PR matrix names, and a path-filtered workflow that does not
trigger leaves no run, so nothing could wait for it. On every event that can change the picture (a pull request event, or
any other workflow finishing) the gate reads the check runs and workflow runs on the head commit once, applies the merge
rule, and writes the result to a check run named `all-green` on that commit: in progress while anything is unfinished,
success when every other check run and workflow run succeeded, was skipped or was neutral, failure on the first red one.
Workflow runs are read beside the check runs because a run can fail before any job starts (a matrix over GitHub's job
limit), and then it has no check run at all.

    all_green_gate.py <owner/repo> <head sha> [--grace SECONDS]
Reads GH_TOKEN. Exits 0 once the check run is written, whatever the verdict (the verdict is the check run, not the exit
code); a failed API call exits non-zero and leaves the check run unfinished, which blocks the merge."""
import calendar
import json
import os
import sys
import time
import urllib.request

OK = {"success", "skipped", "neutral"}
CHECK_NAME = "all-green"           # the check run branch protection requires
IGNORED_CHECKS = {CHECK_NAME, "all-green-gate"}   # the written check run, and the gate job's own check run
GATE_WORKFLOW_PATH = ".github/workflows/all-green.yml"
ACTIONS_APP_ID = 15368


def api(method, path, body=None):
    req = urllib.request.Request("https://api.github.com" + path, method=method,
                                 data=None if body is None else json.dumps(body).encode(), headers={
        "Authorization": "Bearer " + os.environ["GH_TOKEN"], "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.load(r)


def pages(path, key):
    out, page = [], 1
    while True:
        sep = "&" if "?" in path else "?"
        items = api("GET", "%s%sper_page=100&page=%d" % (path, sep, page)).get(key, [])
        out += items
        if len(items) < 100:
            return out
        page += 1


def verdict(checks, runs):
    """(done, red, lines): the latest check run per name and the latest workflow run per workflow, bar the gate's own."""
    latest = {}
    for c in checks:
        if c["name"] in IGNORED_CHECKS:
            continue
        if c["name"] not in latest or c["id"] > latest[c["name"]]["id"]:
            latest[c["name"]] = c
    wf = {}
    for r in runs:
        if r.get("path", "").split("@")[0] == GATE_WORKFLOW_PATH:   # path may read "<file>@refs/heads/x"
            continue
        if r["workflow_id"] not in wf or r["id"] > wf[r["workflow_id"]]["id"]:
            wf[r["workflow_id"]] = r
    done, red = True, []
    for name, c in sorted(latest.items()):
        if c["status"] != "completed":
            done = False
        elif c["conclusion"] not in OK:
            red.append("check %s: %s" % (name, c["conclusion"]))
    for r in sorted(wf.values(), key=lambda r: r["name"]):
        if r["status"] != "completed":
            done = False
        elif r["conclusion"] not in OK:
            red.append("workflow %s: %s" % (r["name"], r["conclusion"]))
    return done, red, ["%d checks, %d workflows" % (len(latest), len(wf))]


SETTLE_S = 90   # every workflow of a push registers its run within moments; a pass waits until the oldest is this old


def settle_wait(runs, now, settle=SETTLE_S):
    """Seconds to wait before a pass may be written: a fast workflow can finish (and fire the gate) before a slower,
    path-filtered one of the same push has registered its run, so a pass waits until the oldest run is `settle` old."""
    times = [r["created_at"] for r in runs if r.get("created_at") and r.get("path", "").split("@")[0] != GATE_WORKFLOW_PATH]
    if not times:
        return 0
    oldest = min(calendar.timegm(time.strptime(t, "%Y-%m-%dT%H:%M:%SZ")) for t in times)
    return max(0.0, oldest + settle - now)


def outcome(done, red, lines):
    """(status, conclusion, title, summary) of the all-green check run for a verdict."""
    if red:
        return "completed", "failure", "Failed: %d red" % len(red), "\n".join(["Red:"] + ["- " + x for x in red] + lines)
    if done:
        return "completed", "success", "All checks passed", "\n".join(lines)
    return "in_progress", None, "Waiting for the other checks", "\n".join(lines)


def write(repo, sha, status, conclusion, title, summary):
    """Create or update the single all-green check run owned by the Actions app on the commit."""
    found = [c for c in pages("/repos/%s/commits/%s/check-runs?check_name=%s" % (repo, sha, CHECK_NAME), "check_runs")
             if c["app"]["id"] == ACTIONS_APP_ID]
    cur = max(found, key=lambda c: c["id"]) if found else None
    body = {"status": status, "output": {"title": title, "summary": summary}}
    if conclusion:
        body["conclusion"] = conclusion
    # A finished check run is never turned back into a running one: that could leave its old conclusion standing.
    # A new check run is the latest of its name, so it holds the merge.
    if cur is None or (cur["status"] == "completed" and status != "completed"):
        body.update(name=CHECK_NAME, head_sha=sha)
        return api("POST", "/repos/%s/check-runs" % repo, body)
    return api("PATCH", "/repos/%s/check-runs/%d" % (repo, cur["id"]), body)


def read(repo, sha):
    checks = pages("/repos/%s/commits/%s/check-runs" % (repo, sha), "check_runs")
    runs = pages("/repos/%s/actions/runs?head_sha=%s" % (repo, sha), "workflow_runs")
    return checks, runs


def main(argv):
    repo, sha = argv[1], argv[2]
    grace = float(argv[argv.index("--grace") + 1]) if "--grace" in argv else 0
    if grace:
        # A pull request event: the other workflows register their runs within moments. Hold the merge meanwhile.
        write(repo, sha, "in_progress", None, "Waiting for the other checks", "Starting.")
        time.sleep(grace)
    checks, runs = read(repo, sha)
    done, red, lines = verdict(checks, runs)
    wait = settle_wait(runs, time.time()) if done and not red else 0
    if wait:   # a pass this early could miss a workflow that has not registered yet: wait once, then read again
        time.sleep(wait)
        checks, runs = read(repo, sha)
        done, red, lines = verdict(checks, runs)
    status, conclusion, title, summary = outcome(done, red, lines)
    write(repo, sha, status, conclusion, title, summary)
    print(time.strftime("%H:%M:%SZ", time.gmtime()), status, conclusion or "", "|", lines[0], "| red:", red or "none")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
