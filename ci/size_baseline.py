"""The nightly's re-baseline of ci/size-budget.txt (.github/workflows/all-boards.yml, job baseline).

A row is a build's size when it was last measured; ci/size_check.py adds the family's margin. This script compares the rows
with the sizes a night's builds recorded. When one has moved by more than a quarter of its margin, it opens one pull
request that sets every row the night measured to its size, rounded up to a whole KB. A smaller move waits: each row of
that pull request builds a board. While a re-baseline pull request is open it opens no second one and leaves that one
alone, so a review of it stands.

Usage: size_baseline.py <size-budget.txt> <directory with memory.json files> [--dry]
Environment: as ci/forge_alarm.py, whose API client it uses. The token needs contents: write and pull-requests: write.
"""
import base64
import re
import subprocess
import sys

import forge_alarm
import size_check

BRANCH = "ci/size-baseline"
PATH = "ci/size-budget.txt"
KB = 1024


def round_up(n):
    return (n + KB - 1) // KB * KB


def rebaseline(text, now):
    """(new text, [(env, kind, old row, measured, part size)] for the rows that change), or (text, []) when no size moved."""
    rows = size_check.read_budget(text)
    new, changes, moved = {}, [], False
    for env in sorted(set(rows) & set(now)):
        d = now[env]
        if not d.get("platform") or not d.get("flash") or not d.get("ram"):
            continue   # not a full record of a build
        new[env] = [round_up(d["flash"][0]), round_up(d["ram"][0])]
        for i, kind in enumerate(("flash", "ram")):
            quarter = size_check.margin(d)[i] // 4
            if d[kind][0] - rows[env][i] > quarter or rows[env][i] - new[env][i] > quarter:
                moved = True
            if new[env][i] != rows[env][i]:
                changes.append((env, kind, rows[env][i], d[kind][0], d[kind][1]))
    if not moved:
        return text, []
    out = []
    for line in text.splitlines(True):
        m = re.match(r"(\S+)(\s+)(\d+)(\s+)(\d+)(.*)$", line, re.S)
        if m and m.group(1) in new:
            flash, ram = (str(n) for n in new[m.group(1)])
            line = (m.group(1) + m.group(2) + flash.rjust(len(m.group(3))) + m.group(4) + ram.rjust(len(m.group(5))) + m.group(6))
        out.append(line)
    return "".join(out), changes


def body(changes, run_link):
    lines = ["The nightly measured these builds, and at least one size had moved by more than a quarter of its margin.",
             "Each row is set to the measured size, rounded up to a whole KB. Nothing else changes.", "",
             "| Build | | Row before | Measured | Change | Free |", "|---|---|---|---|---|---|"]
    for env, kind, old, size, part in changes:
        lines.append("| `%s` | %s | %s B | %s B | %s B | %s B |" % (env, kind, *("{:,}".format(n) for n in (old, size)),
                                                                  "{:+,}".format(size - old), "{:,}".format(part - size)))
    return "\n".join(lines + ["", "Measured by: " + run_link])


def push_branch(old_text, new_text, title):
    """Commits the new budget on main's current tip and pushes it as BRANCH, with the checkout's own credentials. The
    forge's contents API answers HTTP 500 to the workflow's token (Issue #261); a push with that token works. Returns
    why nothing was pushed, or None: main's file is read again from the fetched tip, so a row changed on main meanwhile
    is never reverted, and a tip that already holds the new rows needs no commit."""
    def git(*args, **kw):
        return subprocess.run(["git", "-c", "user.name=size baseline", "-c", "user.email=size-baseline@noreply.invalid",
                               *args], check=True, **kw)
    git("fetch", "--no-tags", "--depth=1", "origin", "main")
    tip = git("show", "FETCH_HEAD:" + PATH, capture_output=True, text=True).stdout
    if tip == new_text:
        return "main already holds these rows: nothing opened"
    if tip != old_text:
        return "main's %s changed after these builds started: nothing opened, the next nightly measures again" % PATH
    git("checkout", "-q", "-B", BRANCH, "FETCH_HEAD")
    with open(PATH, "w") as f:
        f.write(new_text)
    git("commit", "-q", "-m", title, "--", PATH)
    git("push", "--force", "origin", "HEAD:refs/heads/" + BRANCH)
    return None


def publish(forge, old_text, new_text, changes, run_link, push=push_branch):
    """Opens the pull request. Returns what it did, as text."""
    page = 1
    while True:
        pulls = forge.call("GET", "/pulls?state=open&limit=50&page=%d" % page) or []
        for p in pulls:
            if p["head"]["ref"] == BRANCH:
                return "a re-baseline is already open: pull request %d" % p["number"]
        if not pulls:
            break
        page += 1
    current = forge.call("GET", "/contents/%s?ref=main" % PATH)
    if base64.b64decode(current["content"]).decode() != old_text:
        return "main's %s changed after these builds started: nothing opened, the next nightly measures again" % PATH
    if any(r["ref"] == "refs/heads/" + BRANCH for r in forge.call("GET", "/git/refs") or []):
        forge.call("DELETE", "/branches/" + BRANCH)   # left by a closed pull request: only this script writes to it
    title = "CI: size budget rows set to the nightly's measured sizes"
    skipped = push(old_text, new_text, title)
    if skipped:
        return skipped
    pr = forge.call("POST", "/pulls", {"title": title, "head": BRANCH, "base": "main", "body": body(changes, run_link)})
    return "opened pull request %d (%d rows)" % (pr["number"], len({c[0] for c in changes}))


def main(argv):
    with open(argv[1]) as f:
        text = f.read()
    now = size_check.read_sizes(argv[2])
    if not now:
        raise SystemExit("no memory.json below %s: the night's builds recorded no size" % argv[2])
    new_text, changes = rebaseline(text, now)
    print("%d builds measured, %d of them with a row" % (len(now), len(set(now) & set(size_check.read_budget(text)))))
    if not changes:
        print("no size moved by more than a quarter of its margin")
        return
    server, repo, token, link = forge_alarm._env() if "--dry" not in argv else ("", "", "", "(dry run)")
    print(body(changes, link))
    if "--dry" not in argv:
        print(publish(forge_alarm.Forge(server, repo, token), text, new_text, changes, link))


if __name__ == "__main__":
    main(sys.argv)
