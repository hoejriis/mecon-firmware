import io
import json
import os
import sys
from datetime import datetime, timezone

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import draft_releases as dr  # noqa: E402

NOW = datetime(2026, 12, 9, 18, 0, tzinfo=timezone.utc)


def rel(tag, draft, created):
    return {"tag_name": tag, "draft": draft, "created_at": created}


def run(releases, *args):
    stdin, stdout = sys.stdin, sys.stdout
    sys.stdin = io.StringIO("".join(json.dumps(r) + "\n" for r in releases))
    sys.stdout = out = io.StringIO()
    try:
        rc = dr.main(["--now", "2026-12-09T18:00:00Z", *args])
    finally:
        sys.stdin, sys.stdout = stdin, stdout
    return rc, out.getvalue()


def test_a_draft_older_than_the_limit_is_named_and_fails():
    rc, out = run([rel("v0.4.1", True, "2026-12-07T10:00:00Z")])
    assert rc == 1 and out == "v0.4.1 has been a draft for 56 h\n"


def test_a_published_release_and_a_young_draft_pass():
    rc, out = run([rel("v0.4.2", False, "2026-12-01T10:00:00Z"), rel("v0.4.3", True, "2026-12-09T12:30:00Z")])
    assert rc == 0 and out == ""


def test_the_limit_is_exclusive_and_settable():
    six = [rel("v1", True, "2026-12-09T12:00:00Z")]
    assert run(six)[0] == 0, "exactly 6 h is not yet stale"
    assert run([rel("v1", True, "2026-12-09T11:59:00Z")])[0] == 1
    assert run(six, "--limit-h", "0") == (1, "v1 has been a draft for 6 h\n")


def test_every_stale_draft_is_named_oldest_first():
    rc, out = run([rel("v2", True, "2026-12-09T01:00:00Z"), rel("v1", True, "2026-12-08T01:00:00Z"),
                   rel("v3", False, "2026-12-01T01:00:00Z")])
    assert rc == 1 and out.splitlines() == ["v1 has been a draft for 41 h", "v2 has been a draft for 17 h"]


def test_stale_reads_offsets_and_skips_published():
    found = dr.stale([rel("a", True, "2026-12-09T19:00:00+02:00"), rel("b", False, "2000-01-01T00:00:00Z")], NOW, 6)
    assert found == [], "19:00+02:00 is 17:00Z, one hour old"
