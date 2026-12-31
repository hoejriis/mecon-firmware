"""sim/mutant_gen.py: mutants generated from the guarded modules' source and anchored to function names (Issue #174)."""
import json
import os
import sys

import pytest
import yaml

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(ROOT, "sim"))
import mutant_gen as g  # noqa: E402


def names(src):
    toks = g.tokens(src)
    return [n for n, _, _ in g.functions(toks, g.pairs(toks))]


def made(src):
    """{id without its path: the changed source line} of a one-function source."""
    out = {}
    for m in g.generate("f", src):
        new = m.apply(src)
        out[m.id[3:]] = next(b.strip() for a, b in zip(src.split("\n"), new.split("\n")) if a != b)
    return out


def test_it_finds_the_functions_and_nothing_else():
    src = """
#define X(a) { a }
enum E { A = 1, B };
static const int T[] = { 1, 2 };
namespace N { namespace {
struct S : public Base { int v = 3; S() : v(1), w{2} { init(); } ~S() { } bool operator==(const S& o) const { return true; }
  int get() const override { auto f = [](int x) { return x; }; return f(1); } void decl(); };
} }
template <typename T> T big(T a = T{}) { return a; }
int A::B::run(void (*cb)(int)) noexcept { if (x) { y(); } while (z) { } return "{"[0]; }  // int no() { }
extern "C" { void c_one(void) { } }
"""
    assert names(src) == ["N::S::S", "N::S::~S", "N::S::operator==", "N::S::get", "big", "A::B::run", "c_one"]


def test_each_operator():
    assert made("void f() {\n  if (a < b && ok(a)) g(1);\n}\n") == {
        "f#negate1": "if (!(a < b && ok(a))) g(1);", "f#guard1": "if (false) g(1);",
        "f#part1": "if (ok(a)) g(1);", "f#part2": "if (a < b ) g(1);", "f#boundary1": "if (a <= b && ok(a)) g(1);",
        "f#call1": "if (a < b && ok(a)) (void)0;", "f#constant1": "if (a < b && ok(a)) g(2);"}
    assert made("bool f() {\n  return a == b ? true : c;\n}\n") == {
        "f#negate1": "return a != b ? true : c;", "f#constant1": "return a == b ? false : c;"}
    assert made("void f() {\n  o->p.q(x);\n  n = 0x0Fu;\n}\n") == {"f#call1": "(void)0;", "f#constant1": "n = 0x10u;"}


def test_each_part_of_a_condition_goes_with_the_operator_that_binds_it():
    def parts(line):
        return [v for k, v in made("void f() {\n  %s\n}\n" % line).items() if "#part" in k]
    assert parts("return a && !b(c, d) || e;") == ["return !b(c, d) || e;", "return a  || e;", "return a && !b(c, d) ;"]
    assert parts("return a || b && c;") == ["return b && c;", "return a || c;", "return a || b ;"]
    assert parts("return x || (y && z);") == ["return x || (z);", "return x || (y );", "return (y && z);", "return x ;"]
    assert parts("v = p && q ? r : s;") == ["v = q ? r : s;", "v = p  ? r : s;"]
    assert parts("T&& r = std::move(p);") == parts("auto g = [](int&& a) { };") == []


def test_what_is_left_alone():
    # a template's brackets, a case label, an octal or a float, a declaration in an if, a call whose value is used, a comment
    for body in ("v = static_cast<T>(x);", "switch (x) { case A: break; }", "f = 1.5f;", "m = 0644;", "x = g();", "return g();",
                 "char b[N];", "// g(1);", 'p = "1 < 2";'):
        assert made("void f() {\n  %s\n}\n" % body) == {}, body
    assert "f#negate1" not in made("void f() {\n  if (T* p = g()) h(p);\n}\n")


def test_code_that_only_a_board_builds_has_no_mutants():
    src = "#if defined(NRF52_PLATFORM)\nint f() { return 1; }\n#else\nint g() { return 1; }\n#endif\nint h() { return 1; }\n"
    assert [m.function for m in g.generate("f", src)] == ["g", "h"]
    assert len(g.generate("f", "#if !defined(ESP32)\nint f() { return 1; }\n#endif\n")) == 1


def test_an_edit_outside_a_function_keeps_its_ids():
    src = "int a() { return 1; }\nint b() {\n  if (x) return 2;\n  return 3;\n}\n"
    moved = "// new\nint c() { return 9; }\n" + src.replace("return 1", "return 7 + 7")
    of_b = [[m.id for m in g.generate("f", s) if m.function == "b"] for s in (src, moved)]
    assert of_b[0] == of_b[1] == ["f::b#negate1", "f::b#guard1", "f::b#constant1", "f::b#constant2"]


def test_every_module_exists_has_mutants_and_names_unit_tests():
    for path, tests in g.MODULES.items():
        rows = g.every([path])
        assert rows and len({m.id for m in rows}) == len(rows), path
        assert tests and all(os.path.isdir(os.path.join(ROOT, "test", t)) for t in tests), path
        text = g.read(path)
        assert all(m.apply(text) != text for m in rows), path


DIFF = """diff --git a/src/x.h b/src/x.h
--- a/src/x.h
+++ b/src/x.h
@@ -2,0 +3,2 @@ int a()
+one
+two
@@ -9,1 +11,0 @@
-gone
--- a/src/dead.h
+++ /dev/null
@@ -1,1 +0,0 @@
-x
"""


def test_a_change_runs_the_mutants_of_the_functions_it_touches(monkeypatch):
    assert g.changed_lines(DIFF) == {"src/x.h": {3, 4, 10, 11}}
    src = "int a() {\n  int n = 1;\n  one\n  two\n}\nint b() {\n  return 2;\n}\n//\n//\nint c()\n{ return 3; }\n"
    monkeypatch.setattr(g, "MODULES", {"src/x.h": ["t"], "src/y.h": ["t"]})
    monkeypatch.setattr(g, "read", lambda p: src)
    assert [m.function for m in g.spot(DIFF)] == ["a", "c"]
    assert g.spot(DIFF.replace("x.h", "z.h")) == []
    assert len(g.spot(DIFF, 1)) == 1
    src = src.replace("  one", "  if (x && y) g(1);")   # a condition's mutants go before the others
    assert [m.id.split("#")[1] for m in g.spot(DIFF, 4)] == ["negate1", "guard1", "part1", "part2"]
    assert len(g.spot(DIFF, 5)) == 5


def test_every_mutant_has_its_night():
    rows = [m.id for m in g.every()]
    turns = -(-len(rows) // 240)
    nights = [[m.id for m in g.night(n, 240)] for n in range(1000, 1000 + turns)]
    assert sorted(i for n in nights for i in n) == sorted(rows)
    assert all(len(n) <= 240 and {i.split("::")[0] for i in n} >= {p for p in g.MODULES if len(g.every([p])) >= turns} for n in nights)


@pytest.fixture
def tree(tmp_path, monkeypatch):
    (tmp_path / "m.h").write_bytes(b"int f() {\r\n  return 1 < 2;\r\n}\r\n")
    monkeypatch.setattr(g, "ROOT", str(tmp_path))
    monkeypatch.setattr(g, "MODULES", {"m.h": ["test_m"]})
    return tmp_path


def test_a_run_tries_each_mutant_and_restores_the_file(tree):
    clean, seen = (tree / "m.h").read_bytes(), []

    def judge(tests, timeout):
        seen.append((tree / "m.h").read_bytes())
        return "survived" if seen[-1] == clean or b"<=" in seen[-1] else "killed"
    ids = [m.id for m in g.every()]
    assert g.run(str(tree / "r"), ids, judge)
    got = {r["id"]: r["verdict"] for r in map(json.loads, (tree / "r").read_text().splitlines())}
    assert got == {"m.h::f#constant1": "killed", "m.h::f#boundary1": "survived", "m.h::f#constant2": "killed"}
    assert len(set(seen)) == 4 and (tree / "m.h").read_bytes() == clean

    def broken(tests, timeout):
        if (tree / "m.h").read_bytes() != clean:
            raise KeyboardInterrupt
        return "survived"
    with pytest.raises(KeyboardInterrupt):
        g.run(str(tree / "r"), ids, broken)
    assert (tree / "m.h").read_bytes() == clean


def test_a_run_gives_no_verdict_when_the_clean_tests_fail(tree):
    assert not g.run(str(tree / "r"), [g.every()[0].id], lambda t, s: "killed")
    assert not (tree / "r").exists()
    with pytest.raises(SystemExit, match="no such mutant"):
        g.run(str(tree / "r"), ["m.h::gone#call1"], lambda t, s: "survived")


@pytest.mark.parametrize("code,out,verdict", [
    (0, "", "survived"), (1, "[  FAILED  ] A.B", "killed"), (1, "1 failed, 3 succeeded", "killed"),
    (1, "Program received signal SIGSEGV", "killed"), (1, "error: expected ';'", "invalid"), (None, "", "timeout")])
def test_the_verdict_of_a_unit_run(monkeypatch, code, out, verdict):
    def run(cmd, timeout, **kw):
        assert cmd[-4:] == ["-f", "test_a", "-f", "test_b"]
        if code is None:
            raise g.subprocess.TimeoutExpired(cmd, timeout)
        return g.subprocess.CompletedProcess(cmd, code, out, "")
    monkeypatch.setattr(g.subprocess, "run", run)
    assert g.judge(["test_a", "test_b"], 5) == verdict


def test_the_report_counts_per_module_and_names_survivors():
    rows = [{"id": "a.h::N::f#negate1", "verdict": "killed"}, {"id": "a.h::N::f#call2", "verdict": "survived"},
            {"id": "a.h::g#call1", "verdict": "killed"}, {"id": "b.h::h#constant1", "verdict": "invalid"}]
    text = g.report(rows)
    assert "| `a.h` | 2 | 1 | 0 | 0 |" in text and "| `b.h` | 0 | 0 | 0 | 1 |" in text
    assert "| `a.h::N::f` | 1 | 1 | call2 |" in text and "a.h::g`" not in text


def test_one_survivor_more_than_recorded_fails():
    rows = [{"id": "a.h::N::f#negate%d" % n, "verdict": "survived"} for n in (3, 12)] + [{"id": "a.h::g#call1", "verdict": "killed"}]
    assert g.survivors(rows) == {"a.h::N::f negate": 2}
    text = "# why\n" + "\n".join("%s %d" % kv for kv in g.survivors(rows).items()) + "\n"
    assert g.beyond(rows, g.known(text)) == []
    assert g.beyond(rows, {"a.h::N::f negate": 1}) == ["a.h::N::f negate: 2 survived, 1 known: negate3, negate12"]
    assert len(g.beyond(rows, {"a.h::N::f call": 9})) == 1   # another operator's count does not cover it


def test_the_check_reads_the_record(tree, capsys):
    (tree / "sim").mkdir()
    (tree / g.SURVIVORS).write_text("m.h::f constant 1\n")
    r = tree / "r"
    for ids, code in ((["m.h::f#constant1"], 0), (["m.h::f#constant1", "m.h::f#constant2"], 1), ([], 1)):   # nothing run is no pass
        r.write_text("".join(json.dumps({"id": i, "verdict": "survived"}) + "\n" for i in ids))
        assert g.main(["x", "check", str(r)]) == code, capsys.readouterr().out


def test_every_recorded_survivor_names_a_function_that_has_such_mutants():
    made_ = {}
    for m in g.every():
        key = g.re.sub(r"#(\D+)\d+$", r" \1", m.id)
        made_[key] = made_.get(key, 0) + 1
    stale = {k: n for k, n in g.known(g.read(g.SURVIVORS)).items() if n > made_.get(k, 0)}
    assert not stale, "renamed or gone: move or remove these lines of %s: %s" % (g.SURVIVORS, stale)


def test_the_workflows_use_it():
    def wf(name):
        with open(os.path.join(ROOT, ".github", "workflows", name)) as f:
            return yaml.safe_load(f)
    jobs = wf("mutation.yml")["jobs"]
    step = next(s for s in jobs["list"]["steps"] if s.get("id") == "list")["run"]
    assert "mutant_gen.py spot src.diff" in step and step.index("mutant_gen.py spot") < step.index("called_plan.py \"$EVENT\"")
    assert jobs["generated"]["env"]["IDS"].count("needs.list.outputs.generated") == 1
    night = wf("mutant-report.yml")["jobs"]
    for steps in (jobs["generated"]["steps"], night["report"]["steps"]):
        assert "mutant_gen.py check" in steps[-1]["run"]
    assert night["mutants"]["strategy"]["matrix"]["part"] == [0, 1, 2, 3, 4, 5]
    assert "NR % 6 == p" in str(night["mutants"]["steps"]) and night["report"]["needs"] == "mutants"


def test_the_list_step_hands_over_the_ids_or_none(tmp_path):
    # the generated job is skipped, and asks for the short lane, on exactly the word the step prints for an empty list
    import subprocess
    wf = yaml.safe_load(open(os.path.join(ROOT, ".github", "workflows", "mutation.yml")))["jobs"]
    run = next(s for s in wf["list"]["steps"] if s.get("id") == "list")["run"]
    line = next(l for l in run.splitlines() if l.strip().startswith('echo "generated='))
    for text, want in (("", "generated=none"), ("a.cpp::F::g#negate1\nb.cpp::h#call2\n",
                                                "generated=a.cpp::F::g#negate1 b.cpp::h#call2")):
        (tmp_path / "generated.txt").write_text(text)
        out = tmp_path / "out"
        out.write_text("")
        subprocess.run(["bash", "-e", "-c", line], cwd=tmp_path, env={**os.environ, "GITHUB_OUTPUT": str(out)}, check=True)
        assert out.read_text().strip() == want
    assert wf["generated"]["if"] == "needs.list.outputs.generated != 'none'"
    assert "needs.list.outputs.generated == 'none' && 'short'" in wf["generated"]["runs-on"]
    assert not [m.id for m in g.every() if " " in m.id]
