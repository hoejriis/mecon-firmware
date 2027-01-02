"""May this run start the heavy jobs (simulator, board builds, mutation), and what does the gate say? (ci.yml, Issue #172)

On a pull request the heavy jobs run only on a head that a review approves, or on a ready pull request labelled full-ci.
Every other run (main, by hand, github.com) starts them as before. An approval starts a CI run of its own.

One run does the heavy jobs of a head (Issue #227). When another run of the head started them, this one starts nothing, whether
that run is still going, passed or failed: a failed heavy job is rerun in the run that has it. The forge starts a waiting
run as soon as a job of the earlier one fails, so a red gate alone says nothing about whether the work was done. An earlier run
does not count when it was cancelled or its unit tests failed (it left the heavy jobs undone), or when the forge cannot say.
A run started again by hand does its own work, and so does a push's run on a pull request labelled full-ci.

- `decide`, in the changes job: prints heavy=true|false and idle=true|false (a run with nothing to do). It writes the
  answer on the head as the commit status `ci/heavy`, because the called workflows cannot see the caller's outputs
  (ci/called_plan.py reads it back). If the reviews cannot be read or the answer cannot be written, the heavy jobs run.
- `verdict`, in the gate job: reads the jobs' results from stdin. Withheld heavy jobs are a red gate: a job with no work
  counts as passed. The forge posts no commit status for a run that a review started, so there the verdict is posted here, on
  the context branch protection requires.

An approval counts when it names the head commit, is official (the forge marks so the review of somebody who may approve a
merge: anyone else could otherwise start the heavy jobs), is not dismissed, and is that reviewer's newest approval or change request
on that commit.

Usage: heavy_gate.py decide | heavy_gate.py verdict < needs.json   (environment: see main)
"""
import json
import os
import re
import sys
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import main_inherit  # noqa: E402

RECORD = "ci/heavy"
UNIT = ("CI / unit (pull_request)", "CI / test (pull_request)")   # the call and the called job
STANDS = ("waiting", "blocked", "running", "success", "failure")   # states of a run whose heavy jobs are not started again
RUN = "heavy jobs run"
WAITS = "heavy jobs wait for an approval of this head (or the full-ci label)"


def approved(reviews, head):
    """Whether a reviewer's newest approval or change request on this head is an approval that was not dismissed."""
    latest = {}
    for r in reviews:
        if r.get("commit_id") != head or r.get("dismissed") or not r.get("official") or \
                r.get("state") not in ("APPROVED", "REQUEST_CHANGES"):
            continue
        who = (r.get("user") or {}).get("login")
        if who not in latest or r["id"] > latest[who][0]:
            latest[who] = (r["id"], r["state"])
    return any(state == "APPROVED" for _, state in latest.values())


def decide(event, on_forge, allowed, gate, done=False):
    """heavy and idle. allowed: True, False, or None when the reviews could not be read (the jobs run). gate: the head's
    newest gate state. done: another run of this head has the heavy jobs."""
    if not on_forge or event not in ("pull_request", "pull_request_review"):
        return {"heavy": True, "idle": False}
    if event == "pull_request_review" and (gate == "success" or allowed is False):
        return {"heavy": False, "idle": True}   # this head passed in full already, or the review approves nothing
    if done and allowed is not False:
        return {"heavy": False, "idle": True}
    return {"heavy": allowed is not False, "idle": False}


def recorded(statuses, run_id):
    """What `decide` wrote for this run: True, False, or None when there is no such record."""
    rows = [s for s in statuses if s.get("context") == RECORD and re.match(r"run %s: " % re.escape(run_id or "-"), s.get("description") or "")]
    if not rows:
        return None
    return max(rows, key=lambda s: s.get("id") or 0)["description"].endswith(RUN)


def earlier_run(statuses, run_id):
    """The id of the newest other run that recorded starting the heavy jobs on this head, or None."""
    rows = [(s.get("id") or 0, re.fullmatch(r"run (\d+): %s" % RUN, s.get("description") or "")) for s in statuses if s.get("context") == RECORD]
    return max([(i, m.group(1)) for i, m in rows if m and m.group(1) != run_id], default=(0, None))[1]


def stands(run, statuses):
    """Whether an earlier run's heavy jobs count, finished or not. run: the forge's answer about it."""
    if run.get("status") not in STANDS:
        return False
    here = [s for s in statuses if "/runs/%s/" % run.get("index_in_repo") in (s.get("target_url") or "")]
    return "failure" not in [main_inherit.newest_gate_state(here, c) for c in UNIT]


def verdict(needs, heavy, idle, code, gate):
    """(passed, why) of a run from its jobs' results. code: whether the change has work for the called workflows."""
    if idle:   # nothing ran: what the head's gate said, or the run that has the heavy jobs, stands
        return gate == "success", "this run starts nothing; what the head has is %s" % (gate or "not set")
    bad = sorted("%s=%s" % (k, v["result"]) for k, v in needs.items() if v["result"] not in ("success", "skipped"))
    if bad:
        return False, "not passed: " + ", ".join(bad)
    if needs["changes"]["result"] != "success":
        return False, "the changes job did not run"
    if not heavy and code:
        return False, WAITS
    return True, "every job that had work passed"


class Forge:
    def __init__(self, env):
        self.server, self.repo, self.token = env["SERVER_URL"], env["REPO"], env.get("FORGE_TOKEN", "")
        self.head, self.pr, self.run_id = env.get("HEAD_SHA", ""), env.get("PR", ""), env.get("GITHUB_RUN_ID", "")

    def get(self, path):
        return main_inherit.api(self.server, self.repo, path, self.token)

    def reviews(self):
        rows = []
        for page in range(1, 51):   # until an empty page: the forge may return fewer rows than asked
            part = self.get("/pulls/%s/reviews?limit=50&page=%d" % (self.pr, page))
            rows += part
            if not part:
                return rows
        raise ValueError("too many reviews")

    def ready_and_labelled(self):
        pull = self.get("/pulls/%s" % self.pr)
        return pull.get("draft") is not True and "full-ci" in [l.get("name") for l in pull.get("labels") or []]

    def gate(self):
        return main_inherit.gate_state(self.server, self.repo, self.head, self.token)

    def earlier(self, deciding=False):
        """(state, whether its heavy jobs count) of the run that has them on this head; (None, False) when there is none, or when
        a run that decides has a record already: it was started again by hand."""
        statuses = main_inherit.all_statuses(self.server, self.repo, self.head, self.token)
        run_id = earlier_run(statuses, self.run_id)
        if run_id is None or deciding and recorded(statuses, self.run_id) is not None:
            return None, False
        run = self.get("/actions/runs/" + run_id)
        print("run %s has this head's heavy jobs: %s" % (run.get("index_in_repo"), run.get("status")), file=sys.stderr)
        return run.get("status"), stands(run, statuses)

    def post(self, context, state, description, wait=time.sleep):
        body = {"context": context, "state": state, "description": description[:140],
                "target_url": "%s/%s/actions" % (self.server, self.repo)}
        for left in (2, 1, 0):
            try:
                req = urllib.request.Request("%s/api/v1/repos/%s/statuses/%s" % (self.server, self.repo, self.head),
                                             data=json.dumps(body).encode(), method="POST",
                                             headers={"Authorization": "token " + self.token, "Content-Type": "application/json"})
                with urllib.request.urlopen(req, timeout=20):
                    return
            except OSError:
                if not left:
                    raise
                wait(5)


def attempt(what, call):
    """call(), or None with a line in the log."""
    try:
        return call()
    except Exception as e:  # noqa: BLE001 - an unknown answer runs the jobs, and never passes the gate
        print("cannot read %s (%s)" % (what, type(e).__name__), file=sys.stderr)
        return None


def run_decide(env, forge):
    event, on_forge = env["EVENT"], env["SERVER_URL"] != "https://github.com"
    allowed = gate = None
    done = False
    pull = on_forge and event in ("pull_request", "pull_request_review")
    if pull:
        label = env.get("LABELLED") == "true" or attempt("the labels", forge.ready_and_labelled)
        allowed = True if label else attempt("the reviews", lambda: approved(forge.reviews(), forge.head))
        if event == "pull_request_review":
            gate = attempt("the gate", forge.gate)
        if allowed and not (label and event == "pull_request"):
            done = (attempt("the earlier run", lambda: forge.earlier(deciding=True)) or (None, False))[1]
    d = decide(event, on_forge, allowed, gate, done)
    if pull:
        try:
            forge.post(RECORD, "success", "run %s: %s" % (forge.run_id, RUN if d["heavy"] else "nothing to do" if d["idle"] else WAITS))
            if event == "pull_request_review" and not d["idle"]:
                forge.post(main_inherit.GATE_CONTEXT, "pending", "an approval started the heavy jobs")
        except Exception as e:  # noqa: BLE001 - the called workflows find no record and run
            print("cannot write the decision (%s): the heavy jobs run" % type(e).__name__, file=sys.stderr)
            d = {"heavy": True, "idle": False}
    print("%s: allowed=%s gate=%s done=%s" % (event, allowed, gate, done), file=sys.stderr)
    return d


def run_verdict(env, forge, needs):
    review = env["EVENT"] == "pull_request_review" and env["SERVER_URL"] != "https://github.com"
    idle = env.get("IDLE") == "true"
    gate = None
    if idle:   # a push's run has reset the head's gate status itself, so there the run that has the heavy jobs answers
        gate = attempt("the gate", forge.gate) if review else (attempt("the earlier run", forge.earlier) or (None,))[0]
    passed, why = verdict(needs, env.get("HEAVY") == "true", idle, env.get("CODE") != "false", gate)
    if review and not idle:
        forge.post(main_inherit.GATE_CONTEXT, "success" if passed else "failure", why)   # a failed post fails the job
    return passed, why


def main(argv):
    """Environment: EVENT, SERVER_URL, REPO, PR, HEAD_SHA, LABELLED (full-ci on a ready pull request, from the event),
    FORGE_TOKEN, GITHUB_RUN_ID; for the verdict HEAVY, IDLE and CODE, the changes job's outputs."""
    env = os.environ
    if argv[1:] == ["decide"]:
        for k, v in run_decide(env, Forge(env)).items():
            print("%s=%s" % (k, "true" if v else "false"))
        return 0
    if argv[1:] == ["verdict"]:
        needs = json.load(sys.stdin)
        for k, v in sorted(needs.items()):
            print("%-9s %s" % (k, v["result"]))
        passed, why = run_verdict(env, Forge(env), needs)
        print(("" if passed else "::error::") + why)
        return 0 if passed else 1
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
