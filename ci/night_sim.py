#!/usr/bin/env python3
"""The nightly run of the whole simulator suite on main (Issue #183): whether tonight's run has work, and its report.

  night_sim.py tested <commit sha>    (the forge's run list of sim-tests.yml on stdin)
      prints true when a finished scheduled run already tested that commit, else false. A red run counts: it has already
      raised its alarm, and the same tests on the same commit only repeat it. A cancelled run does not count.
  night_sim.py report --results DIR --shards N --plan RESULT --sim RESULT [--build RESULT] [--matrix RESULT]
      reads each shard's JUnit file (DIR/**/night-<shard>.xml), posts one commit status and, when the run did not pass,
      opens or comments on one tracking Issue that names each shard and its failed tests.

A scheduled run posts the status "nightly / sim". A run by hand posts "nightly / sim (by hand)" and prints the Issue's text
instead of posting it: a trial, or a run of a few tests, is not the night's verdict on main. A shard without a JUnit
file did not finish, which is a failure too.

A test in quarantine (sim/quarantine.txt) decides nothing: its failures stand in the JUnit file as expected ones. A scheduled
run comments on each such test's Issue how the night went and how many it has passed in a row (sim/quarantine.py).

Environment: FORGE_TOKEN (never printed); GITHUB_SERVER_URL, GITHUB_REPOSITORY, GITHUB_RUN_ID, GITHUB_SHA. Stdlib only.
"""
import argparse
import glob
import json
import os
import re
import sys
import xml.etree.ElementTree as ET
from datetime import datetime, timezone

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import called_plan  # noqa: E402
import forge_alarm  # noqa: E402
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sim"))
import quarantine  # noqa: E402

WORKFLOW = "sim-tests.yml"
CONTEXT = "nightly / sim"
TITLE = "Nightly simulator suite failed"
NAMES_MAX = 20   # failed tests named per shard; the rest are counted


def tested(runs, sha):
    """Whether a finished scheduled run of the suite tested sha."""
    return any(r.get("workflow_id") == WORKFLOW and r.get("trigger_event") == "schedule" and r.get("commit_sha") == sha
               and r.get("status") in ("success", "failure") for r in runs)


def read_shard(path):
    """(tests run, [failed tests]) of a JUnit file; None when it cannot be read (the shard was stopped while writing)."""
    try:
        cases = list(ET.parse(path).getroot().iter("testcase"))
    except (OSError, ET.ParseError):
        return None
    failed = []
    for c in cases:
        name = "%s::%s" % (c.get("classname", "").rpartition(".")[2], c.get("name", ""))
        if (c.find("failure") is not None or c.find("error") is not None) and name not in failed:
            failed.append(name)
    return sum(1 for c in cases if c.find("skipped") is None), failed


def read_results(root, count):
    """{shard: read_shard's answer}, None for a shard with no file."""
    out = {i: None for i in range(count)}
    for path in glob.glob(os.path.join(root, "**", "night-*.xml"), recursive=True):
        m = re.fullmatch(r"night-(\d+)\.xml", os.path.basename(path))
        if m and int(m.group(1)) in out:
            out[int(m.group(1))] = read_shard(path)
    return out


def read_quarantined(root, tests, results):
    """{test: how its night went (quarantine.night)} of the tests in quarantine, from every shard's JUnit file. results:
    read_results's answer. A night with no results at all started no test, so it says nothing of any."""
    seen = {test: [] for test in tests}
    missing = any(r is None for r in results.values()) and any(r is not None for r in results.values())
    for path in glob.glob(os.path.join(root, "**", "night-*.xml"), recursive=True):
        try:
            cases = list(ET.parse(path).getroot().iter("testcase"))
        except (OSError, ET.ParseError):
            continue
        for c in cases:
            test = quarantine.function("%s.py::%s" % (c.get("classname", "").rpartition(".")[2], c.get("name", "")))
            if test in seen:
                skipped = c.find("skipped")
                expected = skipped is not None and skipped.get("type") == "pytest.xfail"
                failed = expected or c.find("failure") is not None or c.find("error") is not None
                seen[test].append("failed" if failed else "skipped" if skipped is not None else "passed")
    return {test: quarantine.night(did, missing) for test, did in seen.items()}


def report_quarantined(forge, event, sha, nights, issues, run_link, now):
    """Comment on the Issue of each test in quarantine. Returns the lines to log; a run by hand only logs."""
    out = []
    for test, outcome in sorted(nights.items()):
        out.append("in quarantine: %s %s (Issue #%d)" % (test, outcome, issues[test]))
        if event == "schedule":
            path = "/issues/%d/comments" % issues[test]
            earlier = [c.get("body") or "" for c in forge.call("GET", path) or []]
            text = quarantine.comment(test, outcome, sha, earlier)
            if text:
                forge.call("POST", path, {"body": forge_alarm.body_text(text, run_link, now)})
    return out


def verdict(results, jobs):
    """(state, description, message): the commit status, and the Issue's text ("" when the run passed). It passes only
    when every job did and every shard has a file with at least one test and no failure."""
    lines, failed, unfinished, ran = [], 0, 0, 0
    for i in sorted(results):
        r = results[i]
        if r is None or r[0] == 0 and not r[1]:
            unfinished += 1
            lines.append("- Shard %d: did not finish, no test results." % i)
            continue
        ran += r[0]
        failed += len(r[1])
        if r[1]:
            more = len(r[1]) - NAMES_MAX
            lines.append("- Shard %d: %d failed" % (i, len(r[1])))
            lines += ["  - `%s`" % n.replace("`", "'") for n in r[1][:NAMES_MAX]]
            if more > 0:
                lines.append("  - and %d more" % more)
    bad_jobs = ["%s %s" % kv for kv in jobs.items() if kv[1] != "success"]
    if not lines and not bad_jobs:
        return "success", "%d tests passed in %d shards" % (ran, len(results)), ""
    what = "%d failed, %d of %d shards did not finish" % (failed, unfinished, len(results))
    if not lines:
        lines = ["- Every shard's tests passed, but a job did not: %s." % ", ".join(bad_jobs)]
        what = ", ".join(bad_jobs)
    return "failure", what, "The nightly simulator suite did not pass (%s).\n\n%s" % (
        ", ".join("%s %s" % kv for kv in jobs.items()), "\n".join(lines))


def report(forge, event, sha, run_link, state, description, message, now):
    """Post the status, then the Issue. Returns the lines to log."""
    night = event == "schedule"
    context = CONTEXT if night else CONTEXT + " (by hand)"
    forge.call("POST", "/statuses/" + sha, {"state": state, "context": context, "description": description[:140],
                                            "target_url": run_link})
    out = ["%s on %s: %s (%s)" % (context, sha[:8], state, description)]
    if message:
        message = "Commit: %s\n\n%s" % (sha, message)
        if night:
            out.append(forge.raise_alarm(TITLE, message, run_link, now))
        else:
            out += ["a run by hand opens no Issue; its text would be:", TITLE, forge_alarm.body_text(message, run_link, now)]
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("tested").add_argument("sha")
    r = sub.add_parser("report")
    r.add_argument("--results", required=True)
    r.add_argument("--shards", type=int, required=True)
    for job in ("plan", "sim"):
        r.add_argument("--" + job, required=True)
    for job in ("build", "matrix"):   # not given when the run has none (one job builds for itself, and makes no matrix)
        r.add_argument("--" + job)
    args = ap.parse_args(argv)
    if args.cmd == "tested":
        print("true" if tested(json.load(sys.stdin).get("workflow_runs", []), args.sha) else "false")
        return 0
    event = called_plan.context(os.environ)[0]
    if event not in ("schedule", "workflow_dispatch"):
        print("called by CI (%s): the pull request or push has its own verdict" % event)
        return 0
    server, repo, token, link = forge_alarm._env()
    results = read_results(args.results, args.shards)
    jobs = {job: getattr(args, job) for job in ("plan", "build", "sim", "matrix") if getattr(args, job)}
    state, description, message = verdict(results, jobs)
    issues = quarantine.load()
    forge, now = forge_alarm.Forge(server, repo, token), datetime.now(timezone.utc)
    try:
        print("\n".join(report(forge, event, os.environ["GITHUB_SHA"], link, state, description, message, now)))
        # after the verdict, which a failed comment here must not lose
        print("\n".join(report_quarantined(forge, event, os.environ["GITHUB_SHA"], read_quarantined(args.results, issues, results), issues, link, now)))
    except forge_alarm.ApiError as e:
        print("::error::%s" % e)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
