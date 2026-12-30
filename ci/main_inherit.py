"""Does a push to main inherit the full CI set from its pull request's run? (ci.yml, pr-build-check.yml; Issue #57, #170)

A squash merge of a pull request that was up to date with main leaves main with exactly the tree of the pull request's
head commit. When the pull request's own `CI / gate` passed on that head, that tree was gated in full, so the push runs
only the gate subset: the unit tests (no simulator shard, no board build, no mutant). Anything else runs the full set:
- another tree (main moved under the pull request since it branched, so nothing has tested the two together);
- the commit is not that pull request's merge commit;
- the head's newest gate status is not success (failed, pending, or none);
- main's previous commit has no passed gate of its own (failed, cancelled, still running, or none; Issue #211): a job that
  failed there must run again on main, whatever this change's pull request built, or main turns green without it;
- no pull request found;
- an API, network or fetch failure;
- a run by hand;
- github.com.

Usage: main_inherit.py <event> <server_url> <repo> <sha>   (token in $FORGE_TOKEN); prints inherited=true|false.
For a push the decision and its reason go to stderr and, as one line, to the run summary ($GITHUB_STEP_SUMMARY).
"""
import json
import os
import subprocess
import sys
import urllib.request

GATE_CONTEXT = "CI / gate (pull_request)"
MAIN_GATE_CONTEXT = "CI / gate (push)"


def explain(event, on_forge, pr_head_tree, push_tree, api_ok, gate_state="success", merge_matches=True,
            parent_state="success"):
    """(decision, why). 'subset' only for a push on the forge that is the pull request's merge commit, with the head's
    tree, a passed gate on the head and a passed gate on main's previous commit; else 'full'."""
    if event != "push":
        return "full", "not a push"
    if not on_forge:
        return "full", "not on the forge"
    if not api_ok:
        return "full", "the pull request could not be read"
    if not merge_matches:
        return "full", "the commit is not the pull request's merge commit"
    if gate_state != "success":
        return "full", "the gate on the pull request's head is %s, not success" % (gate_state or "missing")
    if parent_state != "success":
        return "full", "the gate on main's previous commit is %s, not success" % (parent_state or "missing")
    if not pr_head_tree or not push_tree:
        return "full", "a tree could not be read"
    if pr_head_tree != push_tree:
        return "full", "main moved under the pull request: this tree is not the one its run tested"
    return "subset", "the pull request's run passed on this exact tree, and main's previous gate passed"


def decide(*args, **kwargs):
    """'subset' or 'full' (see explain)."""
    return explain(*args, **kwargs)[0]


def newest_gate_state(statuses, context=GATE_CONTEXT):
    """The state of the newest status row for the gate context, or None when there is none."""
    rows = [s for s in statuses if s.get("context") == context]
    if not rows:
        return None
    newest = max(rows, key=lambda s: (s.get("updated_at") or s.get("created_at") or "", s.get("id") or 0))
    return newest.get("status") or newest.get("state")


def git(*args):
    return subprocess.check_output(("git",) + args, text=True).strip()


def api(server_url, repo, path, token):
    req = urllib.request.Request("%s/api/v1/repos/%s%s" % (server_url, repo, path),
                                 headers={"Authorization": "token " + token})
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.load(r)


def lookup(server_url, repo, sha, token):
    """The pull request a commit came from: its number, head sha and merge commit sha. Raises on any failure."""
    pull = api(server_url, repo, "/commits/%s/pull" % sha, token)
    return pull["number"], pull["head"]["sha"], pull.get("merge_commit_sha")


def all_statuses(server_url, repo, sha, token):
    """Every status row of a commit: they come out of id order, 50 to a page. Raises on any failure."""
    rows = []
    for page in range(1, 21):
        part = api(server_url, repo, "/commits/%s/statuses?limit=50&page=%d" % (sha, page), token)
        rows += part
        if len(part) < 50:
            break
    return rows


def gate_state(server_url, repo, head, token):
    """The head's newest gate status (success, failure, pending, ...) or None. Raises on any failure."""
    return newest_gate_state(all_statuses(server_url, repo, head, token))


def parent_gate_state(server_url, repo, token):
    """The newest gate status of the main run of the commit before this push, or None. Raises on any failure."""
    parent = git("rev-parse", "HEAD^1")
    return newest_gate_state(all_statuses(server_url, repo, parent, token), MAIN_GATE_CONTEXT)


def tree_of(commit, number):
    try:
        return git("rev-parse", commit + "^{tree}")
    except subprocess.CalledProcessError:
        # the PR's branch is usually deleted at merge; the forge keeps its head under refs/pull/<n>/head
        git("fetch", "--no-tags", "origin", "refs/pull/%s/head" % number)
        return git("rev-parse", commit + "^{tree}")


def evaluate(event, server_url, repo, sha, token):
    """(inherited, note) for this run: the one decision ci.yml, pr-build-check.yml and the called workflows' plans
    (ci/called_plan.py) share. The note is empty when the run is not a push."""
    if event != "push":
        return False, ""
    result, why, pull, reading = "full", "not on the forge", "", "pull request"
    if server_url != "https://github.com":
        try:
            number, head, merge_sha = lookup(server_url, repo, sha, token)
            state = gate_state(server_url, repo, head, token)
            head_tree = tree_of(head, number)
            push_tree = git("rev-parse", "HEAD^{tree}")
            pull = " (pull request %s, head %s)" % (number, head[:8])
            reading = "previous main run"
            parent = parent_gate_state(server_url, repo, token)
            result, why = explain(event, True, head_tree, push_tree, True, state, merge_sha == sha, parent)
        except Exception as e:  # noqa: BLE001 - any failure means the full set
            result, why = "full", "no usable %s: %s" % (reading, type(e).__name__)
    return result == "subset", "Main run: **%s**, because %s%s." % (
        "gate subset" if result == "subset" else "full set", why, pull)


def report(line, path):
    """The decision in the job's log and, when there is one, in the run summary. A summary that cannot be written
    never changes the decision."""
    print(line, file=sys.stderr)
    if path:
        try:
            with open(path, "a") as f:
                f.write(line + "\n")
        except OSError as e:
            print("no run summary (%s)" % type(e).__name__, file=sys.stderr)


def main(argv):
    event, server_url, repo, sha = argv[1:5]
    inherited, note = evaluate(event, server_url, repo, sha, os.environ.get("FORGE_TOKEN", ""))
    if note:
        report(note, os.environ.get("GITHUB_STEP_SUMMARY"))
    print("inherited=%s" % ("true" if inherited else "false"))


if __name__ == "__main__":
    main(sys.argv)
