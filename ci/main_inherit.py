"""Does a push to main inherit the full CI set from its pull request's run? (ci.yml, Issue #57)

A squash merge of a pull request that was up to date with main leaves main with exactly the tree of the pull request's
head commit. The pull request's own run already gated that tree, so the push runs only the unit tests. Anything else
(another tree, no pull request found, an API or network failure, a run by hand, github.com) runs the full set.

Usage: main_inherit.py <event> <server_url> <repo> <sha>   (token in $FORGE_TOKEN); prints inherited=true|false.
"""
import json
import os
import subprocess
import sys
import urllib.request


def decide(event, on_forge, pr_head_tree, push_tree, api_ok):
    """'subset' only for a push on the forge whose tree equals the pull request's head tree; else 'full'."""
    if event != "push" or not on_forge or not api_ok:
        return "full"
    if not pr_head_tree or not push_tree or pr_head_tree != push_tree:
        return "full"
    return "subset"


def git(*args):
    return subprocess.check_output(("git",) + args, text=True).strip()


def lookup(server_url, repo, sha, token):
    """The pull request a commit came from: its number and head sha. Raises on any failure."""
    req = urllib.request.Request("%s/api/v1/repos/%s/commits/%s/pull" % (server_url, repo, sha),
                                 headers={"Authorization": "token " + token})
    with urllib.request.urlopen(req, timeout=20) as r:
        pull = json.load(r)
    return pull["number"], pull["head"]["sha"]


def main(argv):
    event, server_url, repo, sha = argv[1:5]
    on_forge = server_url != "https://github.com"
    result, note = "full", ""
    if event == "push" and on_forge:
        try:
            number, head = lookup(server_url, repo, sha, os.environ.get("FORGE_TOKEN", ""))
            try:
                head_tree = git("rev-parse", head + "^{tree}")
            except subprocess.CalledProcessError:
                # the PR's branch is usually deleted at merge; the forge keeps its head under refs/pull/<n>/head
                git("fetch", "--no-tags", "origin", "refs/pull/%s/head" % number)
                head_tree = git("rev-parse", head + "^{tree}")
            push_tree = git("rev-parse", "HEAD^{tree}")
            if decide(event, on_forge, head_tree, push_tree, True) == "subset":
                result = "subset"
                note = "full set inherited from PR #%s (head %s, same tree)" % (number, head)
            else:
                note = "PR #%s has a different tree: full set" % number
        except Exception as e:  # noqa: BLE001 - any failure means the full set
            note = "no usable pull request (%s): full set" % type(e).__name__
    print(note, file=sys.stderr)
    print("inherited=%s" % ("true" if result == "subset" else "false"))


if __name__ == "__main__":
    main(sys.argv)
