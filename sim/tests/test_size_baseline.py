"""ci/size_baseline.py and ci/size_record.py: the nightly sets the size budget's rows to the sizes it measured."""
import base64
import json
import os
import sys

import pytest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "ci"))
import size_baseline as sb  # noqa: E402
import size_check as sc  # noqa: E402
import size_record as sr  # noqa: E402

KB = 1024
TEXT = "# a note about esp 1 2\nesp      %d     %d\nnrf       %d      %d\nother  5120  1024\n" % (1000 * KB, 100 * KB, 600 * KB, 50 * KB)


def mem(env, flash, ram, platform="Espressif 32"):
    return {"env": env, "flash": [flash, 2000 * KB], "ram": [ram, 200 * KB], "platform": platform}


def night(esp=1000 * KB, esp_ram=100 * KB, nrf=600 * KB, nrf_ram=50 * KB):
    return {"esp": mem("esp", esp, esp_ram), "nrf": mem("nrf", nrf, nrf_ram, "Nordic nRF52")}


@pytest.mark.parametrize("sizes", [
    {}, {"esp": 1002 * KB}, {"esp": 998 * KB}, {"nrf": 600 * KB + 1536}, {"esp_ram": 100 * KB + 256}, {"esp_ram": 99 * KB + 1}])
def test_a_move_within_a_quarter_of_the_margin_waits(sizes):
    assert sb.rebaseline(TEXT, night(**sizes)) == (TEXT, [])


@pytest.mark.parametrize("sizes, env, row", [
    ({"esp": 1002 * KB + 1}, "esp", (1003 * KB, 100 * KB)),
    ({"esp": 997 * KB}, "esp", (997 * KB, 100 * KB)),
    ({"nrf": 600 * KB + 1537}, "nrf", (602 * KB, 50 * KB)),
    ({"esp_ram": 100 * KB + 257}, "esp", (1000 * KB, 101 * KB)),
    ({"esp_ram": 99 * KB}, "esp", (1000 * KB, 99 * KB))])
def test_a_larger_move_sets_the_row_to_the_size_rounded_up(sizes, env, row):
    text, changes = sb.rebaseline(TEXT, night(**sizes))
    assert sc.read_budget(text) == dict(sc.read_budget(TEXT), **{env: row})
    assert [c[0] for c in changes] == [env]


def test_one_moved_row_takes_the_nights_small_moves_with_it_and_leaves_the_rest_alone():
    text, changes = sb.rebaseline(TEXT, night(esp=1005 * KB, nrf=601 * KB))
    assert sc.read_budget(text) == {"esp": (1005 * KB, 100 * KB), "nrf": (601 * KB, 50 * KB), "other": (5120, 1024)}
    assert text.splitlines()[0] == TEXT.splitlines()[0] and text.splitlines()[3] == TEXT.splitlines()[3]
    assert len(changes) == 2


def test_an_incomplete_record_and_a_build_without_a_row_change_nothing():
    now = night(esp=1500 * KB)
    now["esp"]["platform"] = None
    now["new"] = mem("new", 1, 1)
    assert sb.rebaseline(TEXT, now) == (TEXT, [])


def test_the_real_file_keeps_its_notes_and_its_columns():
    with open(os.path.join(ROOT, "ci", "size-budget.txt")) as f:
        real = f.read()
    rows = sc.read_budget(real)
    text, _ = sb.rebaseline(real, {e: mem(e, f + 5 * KB, r) for e, (f, r) in rows.items()})
    assert sc.read_budget(text) == {e: (f + 5 * KB, r) for e, (f, r) in rows.items()}
    assert [l for l in text.splitlines() if l.startswith("#")] == [l for l in real.splitlines() if l.startswith("#")]
    assert len({len(l) for l in text.splitlines() if l and l[0] != "#"} - {len(l) for l in real.splitlines() if l and l[0] != "#"}) == 0


class Forge:
    def __init__(self, pulls=(), current=TEXT, refs=()):
        self.pulls, self.current, self.refs, self.writes = list(pulls), current, refs, []

    def call(self, method, path, data=None):
        if method != "GET":
            self.writes.append((method, path, data))
            return {"number": 7}
        if path.startswith("/pulls"):
            page = int(path.rsplit("=", 1)[1])
            return self.pulls[50 * (page - 1):50 * page]
        if path.startswith("/contents"):
            assert path.endswith("?ref=main")
            return {"sha": "s1", "content": base64.b64encode(self.current.encode()).decode()}
        assert path == "/git/refs"
        return [{"ref": r} for r in self.refs]


CHANGES = [("esp", "flash", 1000 * KB, 1005 * KB - 3, 2000 * KB)]


def pull(ref, number=3):
    return {"number": number, "head": {"ref": ref}}


def test_it_opens_one_pull_request_with_one_commit():
    f = Forge([pull("feat/x")])
    assert "opened pull request 7" in sb.publish(f, TEXT, "new\n", CHANGES, "https://forge.test/run/1")
    (put, ppath, commit), (post, opath, pr) = f.writes
    assert (put, ppath) == ("PUT", "/contents/ci/size-budget.txt") and (post, opath) == ("POST", "/pulls")
    assert (commit["branch"], commit["new_branch"], commit["sha"]) == ("main", sb.BRANCH, "s1")
    assert base64.b64decode(commit["content"]) == b"new\n"
    assert (pr["head"], pr["base"]) == (sb.BRANCH, "main")
    assert "| `esp` | flash | 1,024,000 B | 1,029,117 B | +5,117 B | 1,018,883 B |" in pr["body"]
    assert "https://forge.test/run/1" in pr["body"]


def test_an_open_re_baseline_is_left_alone_even_behind_a_page_of_others():
    f = Forge([pull("feat/%d" % i) for i in range(60)] + [pull(sb.BRANCH, 61)])
    assert "61" in sb.publish(f, TEXT, "new\n", CHANGES, "r") and f.writes == []


def test_a_row_changed_on_main_since_the_builds_is_not_overwritten():
    f = Forge(current=TEXT + "added 1 1\n")
    assert "nothing opened" in sb.publish(f, TEXT, "new\n", CHANGES, "r") and f.writes == []


def test_only_its_own_left_over_branch_is_deleted():
    f = Forge(refs=["refs/heads/main", "refs/heads/%s-2" % sb.BRANCH])
    sb.publish(f, TEXT, "new\n", CHANGES, "r")
    assert [w[0] for w in f.writes] == ["PUT", "POST"]
    f = Forge(refs=["refs/heads/" + sb.BRANCH])
    sb.publish(f, TEXT, "new\n", CHANGES, "r")
    assert [w[:2] for w in f.writes][0] == ("DELETE", "/branches/" + sb.BRANCH) and len(f.writes) == 3


def test_a_night_without_any_size_fails(tmp_path):
    budget = tmp_path / "b.txt"
    budget.write_text(TEXT)
    with pytest.raises(SystemExit, match="recorded no size"):
        sb.main(["x", str(budget), str(tmp_path), "--dry"])


LOG = """PLATFORM: Espressif 32 (54.3.21) > Library build
RAM:   [=         ]  10.0% (used 1 bytes from 10 bytes)
Flash: [=         ]  10.0% (used 2 bytes from 10 bytes)
PLATFORM: %s (10.8.0) > Board
RAM:   [===       ]  29.7%% (used 73,000 bytes from 1 bytes)
RAM:   [===       ]  29.7%% (used 73000 bytes from 245760 bytes)
Flash: [=====     ]  85.4%% (used 605184 bytes from 708608 bytes)
""".replace("10.0%", "10.0%%")


def test_the_record_is_the_envs_own_build_not_the_library_build_before_it(tmp_path):
    out = tmp_path / "memory" / "e" / "memory.json"
    log = tmp_path / "env.log"
    log.write_text(LOG % "Nordic nRF52")
    sr.main(["x", "e", str(log), str(out)])
    d = json.loads(out.read_text())
    assert (d["ram"], d["flash"], d["platform"]) == ([73000, 245760], [605184, 708608], "Nordic nRF52")
    assert sc.read_sizes(str(tmp_path)) == {"e": d} and sc.is_nrf52(d)


def test_a_log_without_sizes_records_none_and_the_image_is_hashed(tmp_path):
    build = tmp_path / ".pio" / "build" / "e"
    build.mkdir(parents=True)
    (build / "firmware.hex").write_bytes(b"")
    d = sr.record("e", "nothing", str(tmp_path))
    assert (d["ram"], d["flash"], d["platform"], d["image"]) == (None, None, None, "firmware.hex")
    assert d["sha256"].startswith("e3b0c44298fc1c14")


def test_the_nightly_measures_and_only_a_scheduled_run_opens_the_pull_request():
    yaml = pytest.importorskip("yaml")
    with open(os.path.join(ROOT, ".github", "workflows", "all-boards.yml")) as f:
        jobs = yaml.safe_load(f)["jobs"]
    assert any("ci/size_record.py" in s.get("run", "") for s in jobs["build"]["steps"])
    assert "needs.plan.outputs.scheduled == 'true'" in jobs["baseline"]["if"]
    assert jobs["baseline"]["permissions"] == {"contents": "write", "pull-requests": "write"}
    assert "baseline" in jobs["alarm"]["needs"]
    assert not any("write" in str(j.get("permissions", "")) for n, j in jobs.items() if n not in ("baseline", "alarm"))
