"""sim/mutate_select.py: a change to the mutation machinery runs a small smoke set, not a mutant of every topic (#30)."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import mutate_select  # noqa: E402


def rows(topics, per=3):
    return [("m%d_%d" % (t, i), "sim/mutants/%03d.sh" % t, "src/f%d.cpp" % t, []) for t in range(topics) for i in range(per)]


def test_the_smoke_set_is_capped_and_spread():
    s = mutate_select.smoke_set(rows(134))
    assert len(s) == mutate_select.SMOKE_MAX
    assert "m0_0" in s and "m133_0" in s   # the first topic and the last
    assert all(n.endswith("_0") for n in s)   # each the first mutant of its topic


def test_few_topics_smoke_every_one():
    assert mutate_select.smoke_set(rows(3)) == {"m0_0", "m1_0", "m2_0"}


def run(monkeypatch, tmp_path, capsys, changed, all_rows):
    f = tmp_path / "changed.txt"
    f.write_text("\n".join(changed) + "\n")
    d = tmp_path / "mutants.diff"
    d.write_text("")
    monkeypatch.setattr(mutate_select, "mutants", lambda: all_rows)
    monkeypatch.setattr(sys, "argv", ["mutate_select.py", "spot", str(f), str(d)])
    mutate_select.main()
    return [l for l in capsys.readouterr().out.splitlines() if l]


def test_a_workflow_change_runs_only_the_smoke_set(monkeypatch, tmp_path, capsys):
    out = run(monkeypatch, tmp_path, capsys, [".github/workflows/mutation.yml"], rows(134))
    assert len(out) == mutate_select.SMOKE_MAX


def test_an_unrelated_change_runs_nothing(monkeypatch, tmp_path, capsys):
    assert run(monkeypatch, tmp_path, capsys, ["docs/MQTT.md"], rows(134)) == []


def test_a_source_change_still_runs_its_mutants(monkeypatch, tmp_path, capsys):
    assert run(monkeypatch, tmp_path, capsys, ["src/f5.cpp"], rows(134)) == ["m5_0", "m5_1", "m5_2"]


def select(monkeypatch, capsys, mode, all_rows):
    monkeypatch.setattr(mutate_select, "mutants", lambda: all_rows)
    monkeypatch.setattr(sys, "argv", ["mutate_select.py", mode])
    mutate_select.main()
    return [l for l in capsys.readouterr().out.splitlines() if l]


def test_guarded_is_a_non_empty_strict_subset_of_full(monkeypatch, capsys):
    monkeypatch.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    real = mutate_select.mutants()   # the repository's own mutants (sim/mutate.sh --files)
    full = select(monkeypatch, capsys, "full", real)
    guarded = select(monkeypatch, capsys, "guarded", real)
    assert guarded and set(guarded) < set(full) and len(guarded) < len(full)


def test_every_guarded_entry_names_an_existing_mutant_file_with_a_reason():
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
    assert mutate_select.GUARDED
    for name, reason in mutate_select.GUARDED.items():
        assert os.path.isfile(os.path.join(root, "sim", "mutants", name)), name
        assert reason.strip(), name


def test_guarded_picks_by_topic_file_only(monkeypatch, capsys):
    rs = [("a", "sim/mutants/160_authority.sh", "x.cpp", []), ("b", "sim/mutants/060_mqtt.sh", "y.cpp", [])]
    assert select(monkeypatch, capsys, "guarded", rs) == ["a"]


def test_the_weekly_schedule_runs_guarded_and_a_run_by_hand_runs_full():
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
    wf = open(os.path.join(root, ".github", "workflows", "mutation.yml")).read()
    assert 'if [ "$EVENT" = schedule ]; then mode=guarded; else mode=full; fi' in wf
