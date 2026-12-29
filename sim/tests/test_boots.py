"""sim/boots.py: the roles each test boots, read from the tests' source, decide what a change to one role runs (Issue #171).
A role left out is a test that a pull request skips, so the cases here are the ways a test can boot a board."""
import os
import subprocess
import sys

import pytest

from sim import boots

KINDS = ("companion", "companion_wifi", "repeater", "repeater_eth", "room_server", "sensor")


def read(**texts):
    return boots.Boots(texts, KINDS)


def test_a_kind_named_in_the_test_or_its_default_argument():
    b = read(test_a="def test_x(nodes):\n    nodes('repeater_eth', 'r')\ndef test_y(nodes, kind='sensor'):\n    nodes(kind, 'r')\n")
    assert b.roles("test_a.py::test_x") == {"repeater"}
    assert b.roles("test_a.py::test_y") == {"sensor"}


def test_a_docstring_boots_nothing():
    b = read(test_a="def test_x():\n    'companion'\n    assert 1\n")
    assert b.roles("test_a.py::test_x") == frozenset()


def test_a_kind_named_by_a_helper_a_fixture_or_a_constant():
    b = read(test_a="""
KIND = 'sensor'
@pytest.fixture
def rig(nodes): return start(nodes)
def start(nodes): return nodes('repeater', 'r')
def test_helper(nodes): start(nodes)
def test_fixture(rig): pass
def test_constant(nodes): nodes(KIND, 'x')
def test_none(nodes): pass
""")
    assert b.roles("test_a.py::test_helper") == b.roles("test_a.py::test_fixture") == {"repeater"}
    assert b.roles("test_a.py::test_constant") == {"sensor"}
    assert b.roles("test_a.py::test_none") == frozenset()


def test_a_helper_of_another_test_file():
    b = read(test_a="def start(nodes): return deep(nodes)\ndef deep(nodes): return nodes('room_server', 'r')\n",
             test_b="from test_a import start as go\ndef test_x(nodes): go(nodes)\ndef test_y(nodes): nodes('sensor', 's')\n",
             test_c="import test_a as t\ndef test_x(nodes): t.start(nodes)\n",
             test_d="import test_c as c\ndef again(nodes): c.t.start(nodes)\ndef test_x(nodes): again(nodes)\n",
             test_e="def test_x(nodes):\n    from test_a import start\n    start(nodes)\n")
    for f in "bce":
        assert b.roles("test_%s.py::test_x" % f) == {"room_server"}, f
    assert b.roles("test_b.py::test_y") == {"sensor"}


def test_a_parameter_boots_its_own_kind_and_the_bodys():
    b = read(test_a="""
@pytest.mark.parametrize('kind', ['repeater', 'room_server'])
def test_x(nodes, kind):
    nodes(kind, 'x'); nodes('companion', 'peer')
@pytest.mark.parametrize('kind,n', [('repeater', 1), ('sensor', 2)], ids=['one', 'two'])
def test_y(nodes, kind, n): nodes(kind, 'x')
""")
    assert b.roles("test_a.py::test_x[repeater]") == {"repeater", "companion"}
    assert b.roles("test_a.py::test_x[7-room_server]") == {"room_server", "companion"}
    # an id that names no kind: every kind the parameters list
    assert b.roles("test_a.py::test_y[one]") == {"repeater", "sensor"}


def test_a_test_that_cannot_be_read_boots_every_role():
    b = read(test_a="class TestX:\n    def test_x(self, nodes): pass\n")
    assert b.roles("test_a.py::TestX::test_x") == b.roles("test_gone.py::test_x") == set(boots.ROLES)


def test_a_boot_the_reading_missed_fails():
    b = read(test_a="def test_x(nodes): nodes('sen' + 'sor', 'x')\ndef test_y(nodes): nodes('sensor', 'x')\n")
    b.check("test_a.py::test_y", "sensor")
    with pytest.raises(AssertionError, match="would not run it"):
        b.check("test_a.py::test_x", "sensor")


def test_the_nodes_fixture_checks_every_boot(request, nodes):
    # this test names no kind as one string, so the fixture must refuse the board before it starts
    with pytest.raises(AssertionError, match="would not run it"):
        nodes("sen" + "sor", "x")


def test_a_plan_selects_its_files_and_its_roles():
    b = read(test_a="def test_x(nodes): nodes('sensor', 'x')\ndef test_y(nodes): nodes('repeater', 'x')\n")
    for entries, x, y in ((["role=sensor"], True, False), (["sim/tests/test_a.py"], True, True), (["sim/tests/test_b.py"], False, False),
                          (["role=companion", "role=repeater"], False, True)):
        assert (boots.selects(entries, "test_a.py::test_x", b), boots.selects(entries, "test_a.py::test_y", b)) == (x, y), entries


def test_every_kind_belongs_to_a_role_and_an_unknown_one_is_refused():
    assert {boots.role(k) for k in boots.kinds()} == set(boots.ROLES)
    with pytest.raises(ValueError):
        boots.role("kiss_modem")


def test_pytest_runs_a_plan_in_shards_and_drops_nothing():
    root = os.path.dirname(boots.SIM)

    def collect(*args):
        r = subprocess.run([sys.executable, "-m", "pytest", "sim/tests", "--collect-only", "-q", "-p", "no:cacheprovider", *args],
                           cwd=root, capture_output=True, text=True)
        return [l for l in r.stdout.splitlines() if "::" in l]
    plan = ["--plan", "role=sensor sim/tests/test_shard.py"]
    whole = collect(*plan)
    files = {t.split("::")[0] for t in whole}
    assert {"sim/tests/test_sensor.py", "sim/tests/test_shard.py"} <= files and "sim/tests/test_wifi.py" not in files
    assert "sim/tests/test_repeater_cli.py" not in files
    parts = [collect(*plan, "--shard", "%d/2" % i) for i in (0, 1)]
    assert all(parts) and sorted(parts[0] + parts[1]) == sorted(whole)
