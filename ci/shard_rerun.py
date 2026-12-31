"""The gate reads each simulator shard's newest attempt (ci.yml, Issue #177).

One failed shard can be rerun alone on the forge. The forge then updates that shard but neither the result of the calling
`sim` job nor the gate: both keep saying what the first attempt said. This filter stands before the gate's verdict. It takes
the jobs' results on stdin and prints them, with `sim` turned from failure to success when the newest attempt of every
shard of this run passed, and the check of their records after them.

- A shard's name carries the number of shards ("sim (4 of 6)", sim-tests.yml). A shard cancelled before it started leaves no
  task, and without the number nothing would show that it is missing. The forge's task list adds the matrix values to the
  name: "sim (4 of 6) (map[id:4 of:6])".
- A full run (more than one shard, and not of a pull request's list: those say "list:true" in the matrix values) also needs its `matrix` job (Issue #201), passed after the newest attempt of every shard:
  it checks what the shards recorded, and its failure too shows only as a failed `sim`.
- The attempts come from the forge's task list, not from the commit statuses: a run that a review started posts none.
- A shard that is still running, was cancelled or skipped, or cannot be read leaves `sim` failed. So does any error.
- Only `sim` is read again. Any other failed job reds the gate as before.

Usage: shard_rerun.py < needs.json   (environment: GITHUB_SERVER_URL, GITHUB_REPOSITORY, GITHUB_RUN_NUMBER, FORGE_TOKEN)
"""
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import main_inherit  # noqa: E402

JOB = "sim"
SHARD = re.compile(r"sim \((\d+) of (\d+)\)(?: \(map\[([^\]]*)\]\))?")
MATRIX = "matrix"
NO_MATRIX = "none in a list's run"
PAGES = 60   # 50 tasks to a page, newest first: several days of runs


def newest_attempts(pages, run_number):
    """({shard: status of its newest attempt}, number of shards, status of the `matrix` job) of a run, from the task list's
    pages, newest task first. The `matrix` job counts only when it is newer than every shard's attempts, so None after a
    rerun shard until it is rerun too. Reads no further than the page that completes the set."""
    newest, total, matrix, of_list = {}, 0, None, True
    for tasks in pages:
        for t in sorted(tasks, key=lambda t: -t["id"]):
            if t.get("run_number") != run_number:
                continue
            if t.get("name") == MATRIX and not newest:
                matrix = matrix or t.get("status")
            m = SHARD.fullmatch(t.get("name") or "")
            if m:
                total = max(total, int(m.group(2)))
                of_list = of_list and "list:true" in (m.group(3) or "").split()
                newest.setdefault(int(m.group(1)), t.get("status"))
        if total and len(newest) >= total:
            break
    return newest, total, NO_MATRIX if newest and of_list else matrix


def all_passed(newest, total, matrix):
    return total > 0 and all(newest.get(i) == "success" for i in range(total)) and (total == 1 or matrix in ("success", NO_MATRIX))


def task_pages(server, repo, token):
    for page in range(1, PAGES + 1):
        tasks = main_inherit.api(server, repo, "/actions/tasks?limit=50&page=%d" % page, token)["workflow_runs"]
        if not tasks:
            return
        yield tasks


def reread(needs, env):
    """needs, with a failed `sim` turned to success when every shard's newest attempt passed; and the line to log."""
    if needs.get(JOB, {}).get("result") != "failure" or env.get("GITHUB_SERVER_URL") == "https://github.com":
        return needs, ""
    try:
        pages = task_pages(env["GITHUB_SERVER_URL"], env["GITHUB_REPOSITORY"], env.get("FORGE_TOKEN", ""))
        newest, total, matrix = newest_attempts(pages, int(env["GITHUB_RUN_NUMBER"]))
    except Exception as e:  # noqa: BLE001 - an unknown answer never passes the gate
        return needs, "sim failed; the shards' newest attempts cannot be read (%s)" % type(e).__name__
    said = ", ".join("%d %s" % (i, newest.get(i, "has no attempt")) for i in range(total)) or "none found"
    if total > 1:
        said += "; matrix after them: %s" % (matrix or "no attempt")
    if not all_passed(newest, total, matrix):
        return needs, "sim failed; newest attempt of each shard: " + said
    return {**needs, JOB: {**needs[JOB], "result": "success"}}, "sim failed at first; every shard's newest attempt passed: " + said


def main():
    needs, line = reread(json.load(sys.stdin), os.environ)
    if line:
        print(line, file=sys.stderr)
    print(json.dumps(needs))


if __name__ == "__main__":
    main()
