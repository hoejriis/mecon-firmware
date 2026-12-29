"""What a workflow called by CI (ci.yml) has to do, decided inside it (Issue #86).

On the forge a called workflow is expanded into jobs of its own, and the caller's `needs.<job>.outputs` are empty there:
in a `with:` input and in the `if:` carried down alike. So the caller cannot pass "no code changed" or "inherited" down,
and the called plan jobs work it out again from the same rules: ci/ci_paths.py for the changed files and
ci/main_inherit.py for a push to main.

A called workflow sees the caller's event, and none of the called workflows has a pull_request or push trigger of its
own, so either event means "called by CI". Any other event (a run by hand, a schedule) runs everything.

Usage: called_plan.py <event> <server_url> <repo> <sha> <base_sha>   (token in $FORGE_TOKEN)
       called_plan.py context   (EVENT=, BASE_SHA=, HEAD_SHA= and FULL_CI= lines from the job's own environment, for eval)
Prints skip=true|false (the simulator and the board builds plan no work) and mutation=true|false (the pull request's
mutation spot check runs), and the reasons on stderr.
"""
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ci_paths  # noqa: E402
import heavy_gate  # noqa: E402
import main_inherit  # noqa: E402

FAILED = ("failure", "error", "cancelled")


def decide(event, plan, inherited, unit_state, heavy=True):
    """skip and mutation for this event. plan is ci_paths.plan's dict; unit_state the newest status of this run's unit
    check (None when there is none yet: the work runs, as the caller's unit failure is counted there anyway).
    heavy False: this run's changes job withheld the heavy jobs, for no review approves the head (ci/heavy_gate.py)."""
    if event not in ("pull_request", "push"):
        return {"skip": False, "mutation": True}
    unit_failed = unit_state in FAILED
    skip = (not plan["code"]) or inherited or unit_failed or not heavy
    mutation = event == "pull_request" and plan["mutation"] and not unit_failed and heavy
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


def context(env):
    """The run's event as a called workflow can know it (Issue #86, second part).

    On the forge, `github.event_name` inside a called workflow is not the caller's event: the caller's
    `github.event_name == 'pull_request'` condition, carried into the called jobs, never held there, and a
    `case` on it matched neither pull_request nor push. So the event is read from what the job itself has:
    the ref (refs/pull/... for a pull request) and the event payload file. A name of schedule or
    workflow_dispatch is taken as it is (a run by hand or a weekly run of the workflow itself).
    Returns (event, base_sha, full_ci, raw_name)."""
    name = env.get("GITHUB_EVENT_NAME", "")
    ref = env.get("GITHUB_REF", "")
    payload = {}
    try:
        with open(env.get("GITHUB_EVENT_PATH", "")) as f:
            payload = json.load(f)
    except (OSError, ValueError):
        pass
    pr = payload.get("pull_request") if isinstance(payload, dict) else None
    pr = pr if isinstance(pr, dict) else {}
    if pr or ref.startswith("refs/pull/"):
        event = "pull_request"
    elif name in ("schedule", "workflow_dispatch"):
        event = name
    elif ref.startswith(("refs/heads/", "refs/tags/")):
        event = "push"
    else:
        event = name or "unknown"
    base = (pr.get("base") or {}).get("sha", "") if isinstance(pr.get("base"), dict) else ""
    if not re.fullmatch(r"[0-9a-f]{7,64}", base or ""):
        base = ""
    if event == "pull_request" and not base:
        # no base in the payload: the base branch's tip (the checkout fetches every branch)
        ref_name = env.get("GITHUB_BASE_REF") or (pr.get("base") or {}).get("ref") or "main"
        if re.fullmatch(r"[A-Za-z0-9._/-]+", str(ref_name)):
            try:
                base = subprocess.check_output(["git", "rev-parse", "--verify", "-q", "origin/%s^{commit}" % ref_name],
                                               text=True, stderr=subprocess.DEVNULL).strip()
            except (subprocess.CalledProcessError, OSError):
                base = ""
        if not re.fullmatch(r"[0-9a-f]{7,64}", base):
            base = ""
    labels = [l.get("name") for l in pr.get("labels") or [] if isinstance(l, dict)]
    full_ci = event == "pull_request" and pr.get("draft") is not True and "full-ci" in labels   # no draft key: ready
    return event, base, full_ci, name


def head_sha(env):
    """The pull request's head from the event payload, or nothing. A run that a review started has no pull request ref."""
    try:
        with open(env.get("GITHUB_EVENT_PATH", "")) as f:
            sha = json.load(f)["pull_request"]["head"]["sha"]
    except (OSError, ValueError, KeyError, TypeError):
        return ""
    return sha if re.fullmatch(r"[0-9a-f]{7,64}", str(sha)) else ""


def main(argv):
    if len(argv) > 1 and argv[1] == "context":
        # shell assignments, every value from a fixed set or hex-checked: `eval "$(python3 ci/called_plan.py context)"`
        event, base, full_ci, raw = context(os.environ)
        print("EVENT=%s" % (event if re.fullmatch(r"[a-z_]+", event) else "unknown"))
        print("BASE_SHA=%s" % base)
        print("HEAD_SHA=%s" % head_sha(os.environ))
        print("FULL_CI=%s" % ("true" if full_ci else "false"))
        print("context: event=%s (GITHUB_EVENT_NAME=%r, GITHUB_REF=%r) base=%s full_ci=%s" % (
            event, raw, os.environ.get("GITHUB_REF", ""), base[:8] or "none", full_ci), file=sys.stderr)
        return
    event, server_url, repo, sha, base_sha = (argv[1:6] + [""] * 5)[:5]
    token = os.environ.get("FORGE_TOKEN", "")
    plan, inherited, unit_state, notes = {"code": True, "floor": True, "mutation": True}, False, None, []
    heavy = None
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
            if event == "pull_request":
                heavy = heavy_gate.recorded(statuses, os.environ.get("GITHUB_RUN_ID", ""))
        except Exception as e:  # noqa: BLE001 - unknown: the work runs
            notes.append("unit state unknown (%s)" % type(e).__name__)
    d = decide(event, plan, inherited, unit_state, heavy is not False)
    print("%s: code=%s mutation-paths=%s inherited=%s unit=%s heavy=%s %s" % (
        event, plan["code"], plan["mutation"], inherited, unit_state, heavy, "; ".join(notes)), file=sys.stderr)
    for k in ("skip", "mutation"):
        print("%s=%s" % (k, "true" if d[k] else "false"))


if __name__ == "__main__":
    main(sys.argv)
