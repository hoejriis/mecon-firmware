import os
import sys
from types import SimpleNamespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import loadinfo  # noqa: E402


def _rep(failed):
    return SimpleNamespace(failed=failed, sections=[])


def test_load_line_reads_the_three_averages(tmp_path):
    p = tmp_path / "loadavg"
    p.write_text("22.50 18.10 9.00 3/900 12345\n")
    line = loadinfo.load_line(str(p))
    assert line.startswith("host load: 22.50 18.10 9.00 on ")


def test_load_line_is_none_without_the_file_or_with_junk(tmp_path):
    assert loadinfo.load_line(str(tmp_path / "missing")) is None
    p = tmp_path / "loadavg"
    p.write_text("1.0\n")
    assert loadinfo.load_line(str(p)) is None


def test_annotate_adds_a_section_only_to_a_failed_report(tmp_path):
    p = tmp_path / "loadavg"
    p.write_text("1.00 2.00 3.00 1/1 1\n")
    failed, passed = _rep(True), _rep(False)
    loadinfo.annotate(failed, str(p))
    loadinfo.annotate(passed, str(p))
    assert len(failed.sections) == 1 and failed.sections[0][0] == "Host load"
    assert "1.00 2.00 3.00" in failed.sections[0][1]
    assert passed.sections == []


def test_annotate_is_quiet_without_the_file(tmp_path):
    rep = _rep(True)
    loadinfo.annotate(rep, str(tmp_path / "missing"))
    assert rep.sections == []


def test_peak_keeps_the_first_the_highest_and_the_last(tmp_path):
    p = tmp_path / "loadavg"
    peak = loadinfo.Peak(str(p))
    assert peak.line() is None
    for one in ("3.00", "11.50", "7.25"):
        p.write_text(one + " 2.00 1.00 1/1 1\n")
        peak.sample()
    assert peak.line().startswith("host load: start 3.00, peak 11.50, end 7.25 on ")


def test_peak_ignores_a_missing_or_junk_file(tmp_path):
    peak = loadinfo.Peak(str(tmp_path / "missing"))
    peak.sample()
    assert peak.line() is None
    p = tmp_path / "loadavg"
    p.write_text("x y z\n")
    peak = loadinfo.Peak(str(p))
    peak.sample()
    assert peak.line() is None
