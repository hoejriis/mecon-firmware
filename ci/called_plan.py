"""What a workflow called by CI (ci.yml) has to do, decided inside it (Issue #86).

On the forge a called workflow is expanded into jobs of its own, and the caller's `needs.<job>.outputs` are empty there:
in a `with:` input and in the `if:` carried down alike. So the caller cannot pass "no code changed" or "inherited" down,
and the called plan jobs work it out again from the same rules: ci/ci_paths.py for the changed files and
ci/main_inherit.py for a push to main.

A called workflow sees the caller's event, and none of the called workflows has a pull_request or push trigger of its
own, so either event means "called by CI". Any other event (a run by hand, a schedule) runs everything.

Usage: called_plan.py <event> <server_url> <repo> <sha> <base_sha>   (token in $FORGE_TOKEN)
Prints skip=true|false (the simulator and the board builds plan no work) and mutation=true|false (the pull request's
mutation spot check runs), and the reasons on stderr.
"""
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ci_paths  # noqa: E402
import main_inherit  # noqa: E402

FAILED = ("failure", "error", "cancelled")


def decide(event, plan, inherited, unit_state):
    """skip and mutation for this event. plan is ci_paths.plan's dict; unit_state the newest status of this run's unit
    check (None when there is none yet: the work runs, as the caller's unit failure is counted there anyway)."""
    if event not in ("pull_request", "push"):
        return {"skip": False, "mutation": True}
    unit_failed = unit_state in FAILED
    skip = (not plan["code"]) or inherited or unit_failed
    mutation = event == "pull_request" and plan["mutation"] and not unit_failed
    return {"skip": skip, "mutation": mutation}


def unit_contexts(event):
    """The unit run's status rows: the call job (`unit`) and the called workflow's own job (`test`) both report one."""
    return ["CI / unit (%s)" % event, "CI / test (%s)" % event]


def unit_state_of(statuses, event):
    """A failure in either row is a failure; else the call job's state (None when neither row exists yet)."""
    states = [main_inherit.newest_gate_state(statuses, c) for c in unit_contexts(event)]
    failed = [s for s in states if s in FAILED]
    return failed[0] if failed else states[0] if states[0] is not None else states[1]


def changed_files(base_sha):
    """The pull request's changes from where it left its base; None when no base is found (everything runs)."""
    try:
        base = subprocess.check_output(["git", "merge-base", base_sha, "HEAD"], text=True).strip()
        out = subprocess.check_output(["git", "diff", "--name-only", "--no-renames", base, "HEAD"], text=True)
    except (subprocess.CalledProcessError, OSError):
        return None
    return [l.strip() for l in out.splitlines() if l.strip()]


def main(argv):
    event, server_url, repo, sha, base_sha = (argv[1:6] + [""] * 5)[:5]
    token = os.environ.get("FORGE_TOKEN", "")
    plan, inherited, unit_state, notes = {"code": True, "floor": True, "mutation": True}, False, None, []
    if event == "pull_request":
        changed = changed_files(base_sha) if base_sha else None
        plan = ci_paths.plan(changed or [], changed is None)
        notes.append("%s changed files" % ("no base:" if changed is None else len(changed)))
    if event == "push" and server_url != "https://github.com":
        try:
            number, head, merge_sha = main_inherit.lookup(server_url, repo, sha, token)
            state = main_inherit.gate_state(server_url, repo, head, token)
            head_tree = main_inherit.tree_of(head, number)
            push_tree = main_inherit.git("rev-parse", "HEAD^{tree}")
            inherited = main_inherit.decide(event, True, head_tree, push_tree, True, state, merge_sha == sha) == "subset"
        except Exception as e:  # noqa: BLE001 - any failure means the full set
            notes.append("no usable pull request (%s)" % type(e).__name__)
    if event in ("pull_request", "push") and server_url != "https://github.com":
        try:
            statuses = main_inherit.all_statuses(server_url, repo, sha, token)
            unit_state = unit_state_of(statuses, event)
        except Exception as e:  # noqa: BLE001 - unknown: the work runs
            notes.append("unit state unknown (%s)" % type(e).__name__)
    d = decide(event, plan, inherited, unit_state)
    print("%s: code=%s mutation-paths=%s inherited=%s unit=%s %s" % (
        event, plan["code"], plan["mutation"], inherited, unit_state, "; ".join(notes)), file=sys.stderr)
    for k in ("skip", "mutation"):
        print("%s=%s" % (k, "true" if d[k] else "false"))


if __name__ == "__main__":
    main(sys.argv)
