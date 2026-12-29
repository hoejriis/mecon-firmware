"""ci/nightly_plan.py: the nightly's rotation over the weekdays and its shard sizes."""
import json
import os
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import nightly_plan as np  # noqa: E402

VARIANTS = ["rv_%d" % i for i in range(14)]
ENVS = sorted(VARIANTS + ["board_%03d" % i for i in range(655)])


def test_the_seven_days_together_build_every_env():
    seen = set()
    for day in range(1, 8):
        seen |= set(np.day_envs(ENVS, VARIANTS, day))
    assert seen == set(ENVS)


def test_the_release_variants_build_every_day():
    for day in range(1, 8):
        assert set(VARIANTS) <= set(np.day_envs(ENVS, VARIANTS, day))


def test_the_others_build_on_one_day_only():
    rest = [e for e in ENVS if e not in VARIANTS]
    for e in rest:
        assert sum(e in np.day_envs(ENVS, VARIANTS, d) for d in range(1, 8)) == 1
    sizes = [len(np.day_envs(ENVS, VARIANTS, d)) - len(VARIANTS) for d in range(1, 8)]
    assert max(sizes) - min(sizes) <= 1 and sum(sizes) == len(rest)


def test_a_variant_missing_from_the_config_is_not_invented():
    assert "gone" not in np.day_envs(ENVS, VARIANTS + ["gone"], 3)


def test_no_shard_holds_more_than_the_cap_on_any_day():
    for day in range(1, 8):
        out = np.shards(np.day_envs(ENVS, VARIANTS, day), True)
        assert max(len(s["envs"].split()) for s in out) <= np.SHARD_MAX
        assert sorted(" ".join(s["envs"] for s in out).split()) == sorted(np.day_envs(ENVS, VARIANTS, day))


def test_a_full_build_is_capped_too_and_loses_no_env():
    out = np.shards(ENVS, False, 14)
    assert max(len(s["envs"].split()) for s in out) <= 14
    assert sorted(" ".join(s["envs"] for s in out).split()) == ENVS
    assert [s["id"] for s in out] == list(range(len(out)))


def test_the_plan_is_deterministic_and_independent_of_input_order():
    a = np.shards(np.day_envs(ENVS, VARIANTS, 5), True)
    assert a == np.shards(np.day_envs(list(reversed(ENVS)), VARIANTS, 5), True)
    assert a == np.shards(np.day_envs(ENVS, VARIANTS, 5), True)


def test_no_envs_is_one_empty_shard_and_the_flag_is_carried():
    assert np.shards([], True) == [{"id": 0, "envs": "", "nightly": True}]


def test_a_weekday_outside_one_to_seven_is_refused():
    for bad in (0, 8):
        try:
            np.day_envs(ENVS, VARIANTS, bad)
        except ValueError:
            continue
        raise AssertionError("weekday %d accepted" % bad)


def test_the_release_variants_file_is_read_and_all_its_variants_are_named():
    names = np.release_variants()
    assert names and len(set(names)) == len(names)


def _cfg(families):
    """A pio config for families: {platform: (envs, hybrid)}."""
    cfg = []
    for platform, (envs, hybrid) in families.items():
        for e in envs:
            items = [["platform", platform]] + ([["custom_sdkconfig", "CONFIG_X=y"]] if hybrid else [])
            cfg.append(["env:" + e, items])
    return cfg


def _estimate(cfg, envs):
    keys = {np.family(cfg, e) for e in envs}
    return sum(np.setup_min(k) for k in keys) + np.ENV_MIN * len(envs)


FAMILIES = {"nrf": (["nrf_%02d" % i for i in range(23)], False), "rp": (["rp_%02d" % i for i in range(9)], False),
            "esp-hybrid": (["hy_%02d" % i for i in range(7)], True), "stm": (["stm_%02d" % i for i in range(4)], False)}


def test_a_family_that_fits_one_shard_is_never_split_across_shards():
    cfg = _cfg(FAMILIES)
    envs = [e for f in FAMILIES.values() for e in f[0]]
    out = np.shards(envs, True, config=cfg)
    for fam in ("hy_", "stm_", "rp_"):
        assert len([s for s in out if fam in s["envs"]]) == 1, fam


def test_every_shard_is_within_the_budget_and_loses_no_env():
    cfg = _cfg(FAMILIES)
    envs = [e for f in FAMILIES.values() for e in f[0]]
    out = np.shards(envs, False, config=cfg)
    assert sorted(" ".join(s["envs"] for s in out).split()) == sorted(envs)
    for s in out:
        assert _estimate(cfg, s["envs"].split()) <= np.SHARD_BUDGET_MIN, s
        assert len(s["envs"].split()) <= np.SHARD_MAX
    assert [s["id"] for s in out] == list(range(len(out)))


def test_a_family_too_large_for_one_shard_is_split_into_as_few_as_fit():
    cfg = _cfg({"nrf": (["nrf_%02d" % i for i in range(23)], False)})
    out = np.shards(["nrf_%02d" % i for i in range(23)], False, config=cfg)
    per = (np.SHARD_BUDGET_MIN - np.SETUP_MIN) // np.ENV_MIN
    assert len(out) == -(-23 // per)


def test_a_hybrid_family_pays_the_library_rebuild_in_the_estimate():
    cfg = _cfg(FAMILIES)
    assert np.setup_min(np.family(cfg, "hy_00")) == np.HYBRID_SETUP_MIN
    assert np.setup_min(np.family(cfg, "nrf_00")) == np.SETUP_MIN


def test_the_cli_prints_the_shards(tmp_path, capsys):
    cfg = [["env:" + e, []] for e in ENVS] + [["env:native", []], ["env:idf5_x", []], ["platformio", []]]
    f = tmp_path / "c.json"
    f.write_text(json.dumps(cfg))
    assert np.main(["x", str(f), "--weekday", "2", "--nightly", "true"]) == 0
    out = json.loads(capsys.readouterr().out)
    assert out and all(s["nightly"] is True for s in out)
    assert "native" not in " ".join(s["envs"] for s in out).split()


def test_the_drift_flag_gives_one_env_per_platform_family(tmp_path, capsys):
    cfg = [["env:a1", [["platform", "p1"]]], ["env:a2", [["platform", "p1"]]], ["env:b1", [["platform", "p2"]]]]
    f = tmp_path / "c.json"
    f.write_text(json.dumps(cfg))
    assert np.main(["x", str(f), "--drift"]) == 0
    assert json.loads(capsys.readouterr().out) == [{"id": 0, "envs": "a1 b1", "nightly": False}]


def _run(sha, when, status="success", trigger="schedule"):
    return {"workflow_id": "all-boards.yml", "trigger_event": trigger, "status": status, "commit_sha": sha,
            "created": when.strftime("%Y-%m-%dT%H:%M:%SZ")}


UTC = __import__("datetime").timezone.utc
DT = __import__("datetime").datetime


def test_a_night_skips_only_the_slice_this_commit_built_on_the_same_weekday():
    now = DT(2026, 12, 30, 23, 30, tzinfo=UTC)                     # a Wednesday night
    week_ago = DT(2026, 12, 23, 23, 31, tzinfo=UTC)                # last Wednesday's night, same commit
    yesterday = DT(2026, 12, 29, 23, 31, tzinfo=UTC)               # Tuesday's slice, same commit
    assert np.slice_built([_run("a", week_ago)], "a", now)
    assert not np.slice_built([_run("a", yesterday)], "a", now), "another weekday's slice is not this one"
    assert not np.slice_built([_run("b", week_ago)], "a", now), "a run of another commit built nothing of this one"


def test_a_quiet_week_builds_every_slice_once():
    # one commit and seven quiet nights: each night builds, because no earlier night had its weekday
    start = DT(2026, 12, 28, 23, 30, tzinfo=UTC)
    runs = []
    for d in range(7):
        now = start + __import__("datetime").timedelta(days=d)
        assert not np.slice_built(runs, "a", now), d
        runs.insert(0, _run("a", now))
    assert np.slice_built(runs, "a", start + __import__("datetime").timedelta(days=7)), "the eighth night repeats the first"


def test_only_a_finished_scheduled_run_within_eight_days_counts():
    now = DT(2026, 12, 30, 23, 30, tzinfo=UTC)
    week_ago = DT(2026, 12, 23, 23, 31, tzinfo=UTC)
    assert np.slice_built([_run("a", week_ago, status="failure")], "a", now), "a red run has raised its alarm"
    assert not np.slice_built([_run("a", week_ago, status="cancelled")], "a", now)
    assert not np.slice_built([_run("a", week_ago, trigger="workflow_dispatch")], "a", now)
    assert not np.slice_built([_run("a", DT(2026, 12, 16, 23, 31, tzinfo=UTC))], "a", now), "two weeks back is too old"


def test_a_run_after_midnight_is_the_evening_s():
    # Wednesday's 23:30 run that started at 00:20 Thursday is Wednesday's slice
    assert np.night_day(DT(2026, 12, 31, 0, 20, tzinfo=UTC)) == 3
    assert np.slice_built([_run("a", DT(2026, 12, 24, 0, 20, tzinfo=UTC))], "a", DT(2026, 12, 30, 23, 30, tzinfo=UTC))
