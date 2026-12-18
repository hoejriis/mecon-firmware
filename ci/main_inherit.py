"""Does a push to main inherit the full CI set from its pull request's run? (ci.yml, Issue #57)

A squash merge of a pull request that was up to date with main leaves main with exactly the tree of the pull request's
head commit. When the pull request's own `CI / gate` passed on that head, that tree was gated in full, so the push runs
only the unit tests. Anything else runs the full set:
- another tree;
- the commit is not that pull request's merge commit;
- the head's newest gate status is not success (failed, pending, or none);
- no pull request found;
- an API, network or fetch failure;
- a run by hand;
- github.com.

Usage: main_inherit.py <event> <server_url> <repo> <sha>   (token in $FORGE_TOKEN); prints inherited=true|false.
"""
import json
import os
import subprocess
import sys
import urllib.request

GATE_CONTEXT = "CI / gate (pull_request)"


def decide(event, on_forge, pr_head_tree, push_tree, api_ok, gate_state="success", merge_matches=True):
    """'subset' only for a push on the forge that is the pull request's merge commit, with the head's tree and a
    passed gate on the head; else 'full'."""
    if event != "push" or not on_forge or not api_ok or not merge_matches:
        return "full"
    if gate_state != "success":
        return "full"
    if not pr_head_tree or not push_tree or pr_head_tree != push_tree:
        return "full"
    return "subset"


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


def tree_of(commit, number):
    try:
        return git("rev-parse", commit + "^{tree}")
    except subprocess.CalledProcessError:
        # the PR's branch is usually deleted at merge; the forge keeps its head under refs/pull/<n>/head
        git("fetch", "--no-tags", "origin", "refs/pull/%s/head" % number)
        return git("rev-parse", commit + "^{tree}")


def main(argv):
    event, server_url, repo, sha = argv[1:5]
    on_forge = server_url != "https://github.com"
    result, note = "full", ""
    if event == "push" and on_forge:
        try:
            token = os.environ.get("FORGE_TOKEN", "")
            number, head, merge_sha = lookup(server_url, repo, sha, token)
            state = gate_state(server_url, repo, head, token)
            head_tree = tree_of(head, number)
            push_tree = git("rev-parse", "HEAD^{tree}")
            result = decide(event, on_forge, head_tree, push_tree, True, state, merge_sha == sha)
            note = "PR #%s head %s: gate %s, merge commit %s, tree %s: %s" % (
                number, head, state, "matches" if merge_sha == sha else "differs",
                "same" if head_tree == push_tree else "different",
                "full set inherited" if result == "subset" else "full set")
        except Exception as e:  # noqa: BLE001 - any failure means the full set
            note = "no usable pull request (%s): full set" % type(e).__name__
    print(note, file=sys.stderr)
    print("inherited=%s" % ("true" if result == "subset" else "false"))


if __name__ == "__main__":
    main(sys.argv)
