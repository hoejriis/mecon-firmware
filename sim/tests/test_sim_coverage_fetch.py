"""Fetching the nightly's coverage map for a pull request's plan (ci/sim_coverage_fetch.py, Issue #191). Every case but a
good, recent map gives no map, and with no map the plan runs as it did before there was one."""
import datetime
import json
import os
import sys
import urllib.error

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "ci"))
import sim_coverage_fetch as F  # noqa: E402

NOW = datetime.datetime(2026, 12, 29, 12, 0, tzinfo=datetime.timezone.utc)
GOOD = {"sha": "0123456789abcdef", "made_at": "2026-12-29T02:40:00Z", "tests": ["sim/tests/test_a.py"],
        "without_data": [], "map": {"src/A.cpp": ["sim/tests/test_a.py"]}}


def served(body):
    return lambda url, token: body if isinstance(body, bytes) else json.dumps(body).encode()


def test_a_recent_map_is_used_and_named():
    doc, why = F.fetch("https://forge", "o/r", "", now=NOW, get=served(GOOD))
    assert doc == GOOD and why == "map from 01234567 made 2026-12-29T02:40:00Z"


def test_the_map_is_read_from_its_own_branch():
    asked = []
    F.fetch("https://forge/", "o/r", "t", now=NOW, get=lambda url, token: asked.append((url, token)) or json.dumps(GOOD).encode())
    assert asked == [("https://forge/api/v1/repos/o/r/raw/sim-coverage-map.json?ref=ci%2Fsim-coverage-map", "t")]


def test_no_branch_or_file_an_api_error_or_bad_json_is_no_map():
    def missing(url, token):
        raise urllib.error.HTTPError(url, 404, "Not Found", {}, None)

    def down(url, token):
        raise OSError("connection refused")

    for get in (missing, down, served(b"{not json")):
        doc, why = F.fetch("https://forge", "o/r", "", now=NOW, get=get)
        assert doc is None and why.startswith("no map"), why


def test_a_stale_map_is_no_map():
    old = dict(GOOD, made_at="2026-12-21T02:40:00Z")
    assert F.fetch("https://forge", "o/r", "", now=NOW, get=served(old)) == (None, "made 2026-12-21T02:40:00Z, more than 7 days ago")
    edge = dict(GOOD, made_at="2026-12-22T12:00:00Z")   # exactly seven days: still used
    assert F.fetch("https://forge", "o/r", "", now=NOW, get=served(edge))[0] == edge


def test_a_map_without_its_parts_or_its_time_is_no_map():
    for bad in ([], {"map": {}}, dict(GOOD, map={}), dict(GOOD, tests=None), dict(GOOD, made_at=""),
                dict(GOOD, made_at="2026-12-29T02:40:00"), dict(GOOD, made_at="2027-01-05T00:00:00Z")):
        doc, why = F.fetch("https://forge", "o/r", "", now=NOW, get=served(bad))
        assert doc is None, (bad, why)


def test_the_command_prints_an_empty_map_line_when_there_is_none(tmp_path, capsys, monkeypatch):
    monkeypatch.setattr(F, "fetch", lambda *a, **k: (None, "no map (HTTPError)"))
    assert F.main(["x", "https://forge", "o/r", str(tmp_path / "m.json")]) == 0
    assert capsys.readouterr().out == "map=\n" and not (tmp_path / "m.json").exists()
    monkeypatch.setattr(F, "fetch", lambda *a, **k: (GOOD, "map from x"))
    F.main(["x", "https://forge", "o/r", str(tmp_path / "m.json")])
    assert capsys.readouterr().out == "map=%s\n" % (tmp_path / "m.json")
    assert json.load(open(tmp_path / "m.json")) == GOOD
