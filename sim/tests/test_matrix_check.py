"""ci/matrix_check.py on pages and runs made up here (Issue #201); the CI run checks docs/CONFORMANCE_MATRIX.md itself."""
import json
import os
import subprocess
import sys

import pytest

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "ci"))
import matrix_check as mc  # noqa: E402

from sim import record  # noqa: E402

TESTS = {"test_a.py": {"test_one", "test_two"}}
PAGE = """# Matrix

Checked against **v1.2.3** (2026-12-01).

## Companion

| Capability | V3 | V4 | L1 | T1 | Test |
|---|---|---|---|---|---|
| **Group** | | | | | |
| Works | ✓ 2026-11-08 a32 | fam | sim | n/a | `test_a.py::test_one` |
| Bench | ✓ 2026-11-08 a32* | — | n/a | n/a | `tools/there.py` |
| By hand | — | — | n/a | n/a | none: no simulated part |
| Absent | n/a | n/a | n/a | n/a | n/a |

## Operations no simulator test sees answered

| Operation | Roles | Why |
|---|---|---|
| `x.hard` | Companion | needs hardware |

## Evidence key

- `a32` Heltec V3: something
"""
RUN = {"test_a.py::test_one[x]": {"outcome": "passed", "kinds": ["companion_standalone"], "ops": {"companion": ["x.easy"]},
                                  "offers": {"companion": ["x.easy", "x.hard"]}},
       "test_a.py::test_two": {"outcome": "passed", "kinds": ["repeater", "room_server"], "ops": {"repeater": ["y"], "room_server": ["y"]},
                               "offers": {"repeater": ["y"], "room_server": ["y"]}}}


def page(old="", new=""):
    assert old in PAGE
    return PAGE.replace(old, new, 1) if old else PAGE


def problems(text):
    return mc.check_page(text, TESTS, lambda p: p == "tools/there.py")


def test_a_page_whose_rows_hold_has_no_problem():
    assert problems(page()) == [] and mc.check_run(page(), RUN) == []
    assert mc.counts(page()).startswith("4 rows: 1 name a simulator test, 1 only a bench script, 1 none, 1 n/a. 16 cells: 2 hardware, 1 fam, 1 sim, 3 —")


@pytest.mark.parametrize("old,new,says", [
    ("`test_a.py::test_one`", "`test_a.py::test_gone`", "does not exist"),
    ("`test_a.py::test_one`", "`test_b.py::test_one`", "does not exist"),
    ("`tools/there.py`", "`tools/gone.py`", "no script under tools/"),
    ("| `test_a.py::test_one` |", "| |", "names no test"),
    ("| `test_a.py::test_one` |", "| yes |", "names nothing"),
    ("none: no simulated part", "none", "needs its reason"),
    ("| none: no simulated part |", "| n/a |", "goes with n/a on every board"),
    ("| n/a | n/a | n/a | n/a | n/a |", "| n/a | n/a | n/a | n/a | none: why |", "goes with n/a on every board"),
    ("| sim | n/a |", "| — | n/a |", "it is `sim`"),
    ("| sim | n/a |", "| | n/a |", "it is `sim`"),
    ("By hand | —", "By hand | sim", "it is `—`"),
    ("Works | ✓ 2026-11-08 a32 | fam", "Works | sim | fam", "family has no ✓"),
    ("Works | ✓ 2026-11-08 a32", "Works | ✓ 2026-11-08 a33", "not in the evidence key"),
    ("Checked against **v1.2.3** (2026-12-01).", "", "no \"Checked against"),
])
def test_what_the_page_alone_shows(old, new, says):
    got = problems(page(old, new))
    assert any(says in b for b in got), got


def changed(tid, **what):
    run = json.loads(json.dumps(RUN))
    run[tid].update(what)
    return run


@pytest.mark.parametrize("run,says", [
    ({k: v for k, v in RUN.items() if "test_one" not in k}, "did not run"),
    (changed("test_a.py::test_one[x]", outcome="failed"), "did not pass"),
    (changed("test_a.py::test_one[x]", outcome="skipped"), "did not pass"),
    (changed("test_a.py::test_one[x]", kinds=["repeater"]), "starts no Companion"),
    (changed("test_a.py::test_two", ops={"repeater": ["y"]}), "a room_server offers `y` and no passing test"),
    (changed("test_a.py::test_two", outcome="failed"), "a repeater offers `y` and no passing test"),
    (changed("test_a.py::test_one[x]", ops={"companion": ["x.easy", "x.hard"]}), "a test saw it answered"),
    (changed("test_a.py::test_one[x]", offers={"companion": ["x.easy"]}), "does not offer it"),
    (changed("test_a.py::test_two", offers={"repeater": ["y"]}), "no room_server said what it offers"),
])
def test_what_only_a_run_shows(run, says):
    got = mc.check_run(page(), run)
    assert any(says in b for b in got), got


def test_a_rewrite_sets_only_the_cells_no_hardware_decides():
    text = page("| sim | n/a |", "| — | n/a |").replace("By hand | —", "By hand | sim")
    assert mc.rewrite(text) == PAGE
    assert "Checked against **v1.2.4** (2026-12-09)." in mc.rewrite(text, "v1.2.4", "2026-12-09")


def test_the_record_keeps_what_was_answered_ok_and_by_which_role():
    class Iface:   # stands in for tools/mecon_iface.py's clients: read_message gives back what `answers` holds
        def __init__(self, *answers):
            self.answers = list(answers)

        def send_raw(self, msg):
            pass

        def read_message(self, timeout=0):
            return self.answers.pop(0) if self.answers else None

    class module:
        IfaceClient = type("IfaceClient", (Iface,), {"send_raw": Iface.send_raw, "read_message": Iface.read_message})
        ConsoleClient = type("ConsoleClient", (Iface,), {"send_raw": Iface.send_raw, "read_message": Iface.read_message})
    rec = record.Recorder("unused")
    rec.watch(module)
    rec.begin("t")
    rec.started("companion_wifi_usb")
    c = module.IfaceClient({"id": "1", "status": "ok"}, {"id": "2", "status": "refused"}, {"id": "3", "status": "ok"},
                           {"id": "4", "status": "ok", "result": {"capabilities": ["a", "stream.b"]}}, {"id": "9", "status": "ok"})
    for m in ('{"id":"1","op":"a"}', b'{"id":"2","op":"b"}', json.dumps({"mecon_auth": 1, "body": '{"id":"3","op":"signed"}'}),
              '{"id":"4","op":"hello"}', "not json"):
        c.send_raw(m)
    while c.read_message():
        pass
    s = module.ConsoleClient({"id": "1", "status": "ok"}, {"id": "2", "status": "ok"})
    s.send_raw('{"id":"1","op":"p"}')
    s.read_message()                 # no server started yet: whose answer it is cannot be told
    rec.started("room_server_wifi")
    s.send_raw('{"id":"2","op":"q"}')
    s.read_message()
    t = rec.tests["t"]
    assert t["ops"] == {"companion": ["a", "signed", "hello"], "room_server": ["q"]} and t["offers"] == {"companion": ["a"]}, t


def test_the_command_exits_with_the_verdict():
    r = subprocess.run([sys.executable, os.path.join(ROOT, "ci", "matrix_check.py")], capture_output=True, text=True)
    assert r.returncode in (0, 1) and "rows:" in r.stdout, r.stdout + r.stderr
