"""Which roles each simulator test boots, read from the tests' own source (ci/sim_plan.py, Issue #171).

A change to one role's example directory cannot reach a test that never boots that role, so a pull request that changes
only role directories runs the tests that boot them. The roles are derived, not listed, so a new test needs no entry:

- the node kinds (sim/harness.py BIN) named by a string in the test, in the helpers and fixtures it uses, and in the ones
  those use, across test files that import each other;
- for a parametrized test, the kinds in its own parameters: `test_x[repeater]` boots a Repeater, not every kind in the list.
  A module's `pytestmark` parametrizes every test in it, and is read like a decorator.

The reading errs towards too many roles. A test it cannot read counts as booting every role. The `nodes` fixture
(sim/tests/conftest.py) calls `check` at every boot, so a test that boots a role or a kind not derived for it fails, on every
run. The kinds also say which programs a plan's build needs (`programs`, Issue #257): the build takes every kind of a test,
whatever its parameter, and a planned run's `check` holds a boot to that."""
import ast
import os
import re

SIM = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.join(SIM, "tests")
ROLES = ("companion", "repeater", "room_server", "sensor")


def role(kind):
    """"companion_wifi_usb" -> "companion"."""
    for r in ROLES:
        if kind == r or kind.startswith(r + "_"):
            return r
    raise ValueError("node kind %s belongs to no role in sim/boots.py" % kind)


def _bin(harness=None):
    """The BIN dictionary of sim/harness.py as a syntax tree, read from its text (importing it needs the bench modules)."""
    if harness is None:
        harness = open(os.path.join(SIM, "harness.py"), encoding="utf-8").read()
    for node in ast.parse(harness).body:
        if isinstance(node, ast.Assign) and any(getattr(t, "id", None) == "BIN" for t in node.targets):
            return node.value
    raise ValueError("no BIN in sim/harness.py")


def kinds(harness=None):
    """The node kinds of sim/harness.py."""
    return frozenset(k.value for k in _bin(harness).keys)


def envs(harness=None):
    """{node kind: the PlatformIO environment of its program}. Raises for a program it cannot place."""
    out = {}
    d = _bin(harness)
    for k, v in zip(d.keys, d.values):
        found = re.findall(r"\.pio/build/(sim_\w+)/program['\"]", ast.unparse(v))
        if len(found) != 1:
            raise ValueError("no sim environment for node kind %s" % k.value)
        out[k.value] = found[0]
    return out


def _unread_bin(nodes):
    """Whether the trees use harness.BIN other than as BIN["<kind>"]: then the programs they start cannot be read."""
    named, literal = 0, 0
    for top in nodes:
        for x in ast.walk(top):
            named += getattr(x, "id", getattr(x, "attr", None)) == "BIN"
            if isinstance(x, ast.Subscript) and getattr(x.value, "id", getattr(x.value, "attr", None)) == "BIN":
                literal += isinstance(x.slice, ast.Constant)
    return named > literal


def _docstring(node):
    body = getattr(node, "body", None)
    if isinstance(node, (ast.FunctionDef, ast.ClassDef)) and body and isinstance(body[0], ast.Expr) \
            and isinstance(body[0].value, ast.Constant):
        return body[0].value
    return None


def _read(nodes):
    """(the string constants, the names) used in the syntax trees, docstrings left out."""
    strings, names = set(), set()
    for top in nodes:
        docs = {id(d) for d in (_docstring(x) for x in ast.walk(top)) if d is not None}
        for x in ast.walk(top):
            if isinstance(x, ast.Constant) and isinstance(x.value, str) and id(x) not in docs:
                strings.add(x.value)
            elif isinstance(x, ast.Name):
                names.add(x.id)
            elif isinstance(x, ast.Attribute):
                names.add(x.attr)
            elif isinstance(x, ast.arg):
                names.add(x.arg)   # a fixture is used by naming it as an argument
    return strings, names


class Boots:
    def __init__(self, texts, known):
        """texts: {test module name: its source}. known: the node kinds."""
        self.kinds = frozenset(known)
        self.defs, self.imports, self.modules = {}, {}, set(texts)
        self.hidden = set()   # modules with a test defined inside a block, which `defs` does not list
        for m, text in texts.items():
            tree = ast.parse(text)
            defs, imports = {}, {}
            for x in tree.body:
                if isinstance(x, (ast.FunctionDef, ast.ClassDef)):
                    defs.setdefault(x.name, []).append(x)
                else:
                    if any(isinstance(d, (ast.FunctionDef, ast.ClassDef)) and d.name.startswith(("test", "Test"))
                           for d in ast.walk(x)):
                        self.hidden.add(m)   # an assignment, or a block (if, try, with, for) that makes one
                    for t in ast.walk(x):
                        if isinstance(t, ast.Name) and isinstance(t.ctx, ast.Store):
                            defs.setdefault(t.id, []).append(x)
            for x in ast.walk(tree):
                if isinstance(x, ast.ImportFrom) and x.module and x.module.split(".")[-1] in self.modules:
                    for a in x.names:
                        imports[a.asname or a.name] = (x.module.split(".")[-1], a.name)
                elif isinstance(x, ast.Import):
                    for a in x.names:
                        if a.name.split(".")[-1] in self.modules:
                            imports[a.asname or a.name] = (a.name.split(".")[-1], None)
            self.defs[m], self.imports[m] = defs, imports
        self.cache = {}

    def _closure(self, module, strings, names):
        got, seen, todo, unread = set(strings), set(), [(module, n) for n in names], False
        whole = {t for n, (t, what) in self.imports[module].items() if what is None and n in names}
        todo += [(t, n) for t in whole for n in names]   # `import test_x as t`: t.boot is the attribute name `boot`
        while todo:
            key = todo.pop()
            if key in seen:
                continue
            seen.add(key)
            m, n = key
            target = self.imports[m].get(n)
            if target is not None:
                if target[1] is not None:
                    todo.append(target)
                continue
            for node in self.defs[m].get(n, []):
                s, used = _read([node])
                unread = unread or _unread_bin([node])
                got |= s
                todo += [(m, u) for u in used]
                todo += [(t, u) for a, (t, what) in self.imports[m].items() if what is None and a in used for u in used]
        # harness.BIN walked or indexed by a variable: every program
        return set(self.kinds) if unread else got & self.kinds

    def _test(self, module, name):
        """(kinds the body reaches, kinds the decorators name) of a test function; None when it is not found."""
        key = (module, name)
        if key not in self.cache:
            out = None
            for fn in self.defs.get(module, {}).get(name, []):
                if isinstance(fn, ast.FunctionDef):
                    marks = fn.decorator_list + self.defs[module].get("pytestmark", [])
                    params = {a.arg for d in marks for c in ast.walk(d) if isinstance(c, ast.Call) and c.args
                              and isinstance(c.args[0], ast.Constant) and isinstance(c.args[0].value, str)
                              for a in fn.args.args if a.arg in re.split(r"[,\s]+", c.args[0].value)}
                    body = fn.body[1:] if _docstring(fn) is not None else fn.body
                    strings, names = _read(body + [fn.args])
                    reached = self._closure(module, strings, names - params)
                    if _unread_bin(body):
                        reached = set(self.kinds)
                    out = (reached, self._closure(module, *_read(marks)))
            self.cache[key] = out
        return self.cache[key]

    def started(self, test_id):
        """The node kinds "test_x.py::test_y[param]" boots, or None for a test that is not found. Without a parameter: every
        kind any of its parameters can boot."""
        file, _, name = test_id.partition("::")
        name, _, param = name.partition("[")
        found = self._test(os.path.basename(file)[:-3], name)
        if found is None:
            return None
        body, listed = found
        own = {k for k in self.kinds if re.search(r"(^|-)" + re.escape(k) + r"(-|$)", param[:-1])}
        return frozenset(body | (own or listed))

    def roles(self, test_id):
        """The roles of "test_x.py::test_y[param]"; every role for a test that is not found."""
        got = self.started(test_id)
        if got is None:
            return frozenset(ROLES)
        return frozenset(role(k) for k in got)

    def check(self, test_id, kind):
        """Fails when a test boots a role the plan would not have run it for."""
        got = self.roles(test_id)
        assert role(kind) in got, (
            "%s boots a %s, but sim/boots.py derives only %s for it: a pull request that changes that role would not run it. "
            "Name the kind as a string in the test or its helper" % (test_id, kind, ", ".join(sorted(got)) or "no role"))
        if os.environ.get("SIM_PROGRAMS") in (None, "", "all"):
            return   # every program is built: there is none to miss
        # what `programs` builds for this test: every kind of the function, since an id can name another kind than the one it
        # boots (ids=["companion"] for a helper that boots companion_standalone)
        read = self.started(test_id.partition("[")[0])
        assert read is None or kind in read, (
            "%s boots a %s, but sim/boots.py derives only %s for it: a planned run would not build its program, so it would "
            "not run it. Name the kind as a string in the test or its helper" % (test_id, kind, ", ".join(sorted(read))))


def load(texts=None):
    """Boots for the repository's own tests, or for {path or name of a test file: its text}."""
    if texts is None:
        texts = {f: open(os.path.join(TESTS, f), encoding="utf-8").read() for f in sorted(os.listdir(TESTS))
                 if f.startswith("test_") and f.endswith(".py")}
    return Boots({os.path.basename(p)[:-3]: t for p, t in texts.items()}, kinds())


def selects(entries, test_id, boots):
    """Whether a plan (ci/sim_plan.py: test files and "role=<role>") runs "test_x.py::test_y[param]"."""
    file = "sim/tests/" + os.path.basename(test_id.partition("::")[0])
    return file in entries or any("role=" + r in entries for r in boots.roles(test_id))


def programs(entries, boots, env_of):
    """The sorted sim environments whose programs the tests of a plan start (env_of: `envs`), or None when that cannot be
    told: an entry or a selected test that the reading does not know."""
    files = {"sim/tests/%s.py" % m for m in boots.modules}
    if any(e not in files and e not in {"role=" + r for r in ROLES} for e in entries):
        return None
    got = set()
    for m in boots.modules:
        names = set(boots.defs[m]) | {n for n, (_, what) in boots.imports[m].items() if what is not None}
        if m in boots.hidden and selects(entries, m + ".py::test", boots):
            return None
        for name in names:
            test = "%s.py::%s" % (m, name)
            if name.startswith(("test", "Test")) and selects(entries, test, boots):   # what pytest collects
                kinds_of_test = boots.started(test)
                if kinds_of_test is None:
                    return None
                got |= kinds_of_test
    return sorted(env_of[k] for k in got)


def both(ours, theirs, boots):
    """A plan of every test that both plans select: the entries they share, and the whole file of a test that they select by
    different entries (one names its file, the other a role it boots)."""
    out = {e for e in ours if e in theirs}
    for m in boots.modules:
        for name in set(boots.defs[m]) | set(boots.imports[m]):
            test = "%s.py::%s" % (m, name)   # without its parameters: every role it can boot
            if name.lower().startswith("test") and selects(ours, test, boots) and selects(theirs, test, boots) \
                    and not selects(out, test, boots):
                out.add("sim/tests/%s.py" % m)
    return sorted(out)
