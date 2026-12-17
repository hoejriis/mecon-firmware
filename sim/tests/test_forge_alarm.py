"""ci/forge_alarm.py: the find-or-create decision, the body, the never-started age check and the token (no network)."""
import os
import sys
from datetime import datetime, timedelta, timezone

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "ci"))
import forge_alarm as fa  # noqa: E402

NOW = datetime(2026, 12, 17, 6, 0, tzinfo=timezone.utc)
URL = "https://forge.example/o/r/actions/runs/42"
TITLE = "Nightly All boards failed"


def iso(hours_ago):
    return (NOW - timedelta(hours=hours_ago)).isoformat()


def test_exact_title_comments():
    d = fa.decide([{"number": 3, "title": "other"}, {"number": 7, "title": TITLE}], TITLE, "m", URL, NOW)
    assert d[:2] == ("comment", 7)


def test_prefix_only_match_creates():
    d = fa.decide([{"number": 7, "title": TITLE + " again"}, {"number": 8, "title": "Nightly All boards"}], TITLE, "m", URL, NOW)
    assert d[:2] == ("create", TITLE)


def test_no_issues_creates_and_a_pull_request_is_not_an_issue():
    assert fa.decide([], TITLE, "m", URL, NOW)[0] == "create"
    assert fa.decide([{"number": 5, "title": TITLE, "pull_request": {"merged": False}}], TITLE, "m", URL, NOW)[0] == "create"


def test_body_has_run_url_message_and_clock_time():
    body = fa.decide([], TITLE, "build failed", URL, NOW)[2]
    assert URL in body and "build failed" in body and "2026-12-17 06:00 UTC" in body
    assert fa.run_url("https://forge.example/", "o/r", 42) == URL


def test_nightly_age_edge():
    ok = [{"trigger_event": "schedule", "started": iso(25.9)}]
    late = [{"trigger_event": "schedule", "started": iso(26.1)}]
    assert fa.nightly_late(ok, NOW)[0] is False
    assert fa.nightly_late(late, NOW)[0] is True


def test_nightly_uses_newest_scheduled_run_and_ignores_pull_requests():
    runs = [{"trigger_event": "pull_request", "started": iso(1)}, {"trigger_event": "schedule", "started": iso(30)},
            {"trigger_event": "schedule", "created": iso(10)}]
    assert fa.nightly_late(runs, NOW)[0] is False
    assert fa.nightly_late([runs[0]], NOW)[0] is True
    assert fa.nightly_late([], NOW)[0] is True


def test_release_lines_feed_the_draft_check():
    rel = [{"tag_name": "v1", "draft": True, "created_at": iso(7)}, {"tag_name": "v2", "draft": True, "created_at": iso(5)},
           {"tag_name": "v3", "draft": False, "created_at": iso(50)}]
    import json
    st = fa.draft_releases.stale([json.loads(l) for l in fa.release_lines(rel)], NOW, fa.DRAFT_LIMIT_H)
    assert st == [("v1", 7)]


class FakeForge(fa.Forge):
    def __init__(self, issues, releases, runs):
        super().__init__("https://forge.example", "o/r", "SECRET-TOKEN-VALUE")
        self.sent, self.data = [], {"issues": issues, "releases": releases, "runs": runs}

    def call(self, method, path, data=None):
        if method == "POST":
            self.sent.append((path, data))
            return {}
        if path.startswith("/issues"):
            return self.data["issues"]
        if path.startswith("/releases"):
            return self.data["releases"]
        return {"workflow_runs": self.data["runs"]}


def test_watch_raises_both_alarms_and_creates_or_comments():
    f = FakeForge([{"number": 9, "title": fa.DRAFT_TITLE}], [{"tag_name": "v1", "draft": True, "created_at": iso(9)}],
                  [{"trigger_event": "schedule", "started": iso(40)}])
    out = fa.watch(f, URL, NOW)
    assert len(out) == 2
    assert f.sent[0][0] == "/issues/9/comments" and f.sent[1][0] == "/issues"
    assert f.sent[1][1]["title"] == fa.NIGHTLY_TITLE and URL in f.sent[1][1]["body"]


def test_watch_quiet_when_all_is_well():
    f = FakeForge([], [], [{"trigger_event": "schedule", "started": iso(3)}])
    assert fa.watch(f, URL, NOW) == [] and f.sent == []


def test_token_never_printed(monkeypatch, capsys):
    monkeypatch.setenv("FORGE_TOKEN", "SECRET-TOKEN-VALUE")
    monkeypatch.setenv("GITHUB_SERVER_URL", "https://forge.example")
    monkeypatch.setenv("GITHUB_REPOSITORY", "o/r")
    monkeypatch.setenv("GITHUB_RUN_ID", "42")
    ok = FakeForge([], [], [])
    monkeypatch.setattr(fa, "Forge", lambda *a: ok)
    assert fa.main(["alarm", "--title", TITLE, "--message", "m"]) == 0
    assert fa.main(["watch"]) == 0

    class Bad(FakeForge):
        def call(self, *a, **k):
            raise fa.ApiError("GET /issues: HTTP 403")
    monkeypatch.setattr(fa, "Forge", lambda *a: Bad([], [], []))
    assert fa.main(["watch"]) == 1                      # an API error is red, not silent
    out = capsys.readouterr()
    assert "SECRET-TOKEN-VALUE" not in out.out + out.err


def test_another_workflows_scheduled_run_does_not_count_as_the_nightly():
    from datetime import datetime, timezone
    now = datetime(2026, 12, 17, 12, 0, tzinfo=timezone.utc)
    runs = [{"trigger_event": "schedule", "workflow_id": "forge-watch.yml", "started": "2026-12-17T11:00:00Z"},
            {"trigger_event": "schedule", "workflow_id": "all-boards.yml", "started": "2026-12-15T19:00:00Z"}]
    late, _ = fa.nightly_late(runs, now)
    assert late
