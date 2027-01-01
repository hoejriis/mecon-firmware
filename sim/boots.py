"""Which roles each simulator test boots, read from the tests' own source (ci/sim_plan.py, Issue #171).

A change to one role's example directory cannot reach a test that never boots that role, so a pull request that changes
only role directories runs the tests that boot them. The roles are derived, not listed, so a new test needs no entry:

- the node kinds (sim/harness.py BIN) named by a string in the test, in the helpers and fixtures it uses, and in the ones
  those use, across test files that import each other;
- for a parametrized test, the kinds in its own parameters: `test_x[repeater]` boots a Repeater, not every kind in the list.

The reading errs towards too many roles. A test it cannot read counts as booting every role. The `nodes` fixture
(sim/tests/conftest.py) calls `check` at every boot, so a test that boots a role not derived for it fails, on every run."""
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


def kinds(harness=None):
    """The node kinds of sim/harness.py, read from its text (importing it needs the bench modules)."""
    if harness is None:
        harness = open(os.path.join(SIM, "harness.py"), encoding="utf-8").read()
    for node in ast.parse(harness).body:
        if isinstance(node, ast.Assign) and any(getattr(t, "id", None) == "BIN" for t in node.targets):
            return frozenset(k.value for k in node.value.keys)
    raise ValueError("no BIN in sim/harness.py")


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
        for m, text in texts.items():
            tree = ast.parse(text)
            defs, imports = {}, {}
            for x in tree.body:
                if isinstance(x, (ast.FunctionDef, ast.ClassDef)):
                    defs.setdefault(x.name, []).append(x)
                else:   # an assignment, or a block (if, try, with, for) that makes one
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
        got, seen, todo = set(strings), set(), [(module, n) for n in names]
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
                got |= s
                todo += [(m, u) for u in used]
                todo += [(t, u) for a, (t, what) in self.imports[m].items() if what is None and a in used for u in used]
        return got & self.kinds

    def _test(self, module, name):
        """(kinds the body reaches, kinds the decorators name) of a test function; None when it is not found."""
        key = (module, name)
        if key not in self.cache:
            out = None
            for fn in self.defs.get(module, {}).get(name, []):
                if isinstance(fn, ast.FunctionDef):
                    params = {a.arg for d in fn.decorator_list for c in ast.walk(d) if isinstance(c, ast.Call) and c.args
                              and isinstance(c.args[0], ast.Constant) and isinstance(c.args[0].value, str)
                              for a in fn.args.args if a.arg in re.split(r"[,\s]+", c.args[0].value)}
                    body = fn.body[1:] if _docstring(fn) is not None else fn.body
                    strings, names = _read(body + [fn.args])
                    out = (self._closure(module, strings, names - params), self._closure(module, *_read(fn.decorator_list)))
            self.cache[key] = out
        return self.cache[key]

    def roles(self, test_id):
        """The roles of "test_x.py::test_y[param]"; every role for a test that is not found."""
        file, _, name = test_id.partition("::")
        name, _, param = name.partition("[")
        found = self._test(os.path.basename(file)[:-3], name)
        if found is None:
            return frozenset(ROLES)
        body, listed = found
        own = {k for k in self.kinds if re.search(r"(^|-)" + re.escape(k) + r"(-|$)", param[:-1])}
        return frozenset(role(k) for k in body | (own or listed))

    def check(self, test_id, kind):
        """Fails when a test boots a role the plan would not have run it for."""
        got = self.roles(test_id)
        assert role(kind) in got, (
            "%s boots a %s, but sim/boots.py derives only %s for it: a pull request that changes that role would not run it. "
            "Name the kind as a string in the test or its helper" % (test_id, kind, ", ".join(sorted(got)) or "no role"))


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
