import functools
import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))

from sim import boots, harness  # noqa: E402
import loadinfo  # noqa: E402
from sim.ether import Ether  # noqa: E402


def _wanted(programs, built):
    """The programs of harness.BIN this run needs. built: $SIM_PROGRAMS, set by a planned run in CI, which builds only the
    programs its tests start (ci/sim_plan.py --programs): "all" or unset, "none", or "sim_<a> sim_<b> ..."."""
    return {kind: path for kind, path in programs.items() if (built or "all") == "all" or "sim_" + kind in built.split()}


@pytest.fixture(scope="session", autouse=True)
def _binaries_present():
    for kind, path in _wanted(harness.BIN, os.environ.get("SIM_PROGRAMS")).items():
        if not os.path.exists(path):
            pytest.fail("missing %s; build it first: pio run -e sim_%s" % (path, kind))


def _scale(request):
    """@pytest.mark.timescale(N) runs a test's broker and nodes N times faster than real time. Used by tests that
    wait on a node's first transmission after a boot: the duty-cycle window is seeded at the limit then, so the
    first packet waits for airtime to age out (up to one 30 s bin)."""
    m = request.node.get_closest_marker("timescale")
    return float(m.args[0]) if m else 1.0


def _lockstep(request):
    """@pytest.mark.lockstep(quantum_us=1000, start_after=0) runs the `ether` fixture and every node from `nodes` on
    lock-step virtual time (docs/SIMULATION.md): the broker owns the clock and advances it only when every node has
    finished its quantum. For LoRa-only tests: the serial port, Wi-Fi, MQTT and BLE stay on the wall clock. Returns
    None without the marker, else (quantum_us, start_after)."""
    m = request.node.get_closest_marker("lockstep")
    if not m:
        return None
    return int(m.kwargs.get("quantum_us", 1000)), int(m.kwargs.get("start_after", 0))


def pytest_addoption(parser):
    parser.addoption("--shard", default=None, metavar="INDEX/COUNT",
                     help="run one shard of the suite, split by test on measured times (sim/shard.py)")
    parser.addoption("--plan", default=None, metavar="ENTRIES",
                     help="run a plan of ci/sim_plan.py: test files and role=<role>, separated by spaces")
    parser.addoption("--record", default=None, metavar="FILE",
                     help="write down what each test started and which operations answered ok (sim/record.py)")


def _rel(item):
    """The item's id relative to sim/tests: "test_x.py::test_y[param]"."""
    return os.path.relpath(str(item.fspath), os.path.dirname(os.path.abspath(__file__))) + "::" + item.nodeid.split("::", 1)[1]


def _keep_planned(config, items):
    """--plan keeps the tests a pull request's plan names (ci/sim_plan.py)."""
    entries = set((config.getoption("--plan") or "").split())
    if not entries:
        return
    known = boots.load()
    keep = [item for item in items if boots.selects(entries, _rel(item), known)]
    config.hook.pytest_deselected(items=[item for item in items if item not in set(keep)])
    items[:] = keep


def pytest_collection_modifyitems(config, items):
    """--plan first, then --shard i/n of what it left. --shard i/n keeps this shard's tests. Every shard collects the same suite and sim/shard.py assigns each test to
    exactly one, so splitting cannot drop a test."""
    _keep_planned(config, items)
    spec = config.getoption("--shard")
    if not spec:
        return
    from sim import shard
    index, count = shard.parse(spec)
    rel = {item: _rel(item) for item in items}
    keep = set(shard.assign(sorted(rel.values()), count, shard.load_times())[0][index])
    deselected = [item for item in items if rel[item] not in keep]
    items[:] = [item for item in items if rel[item] in keep]
    config.hook.pytest_deselected(items=deselected)


_LOAD = loadinfo.Peak()


def pytest_sessionstart(session):
    _LOAD.sample()


def pytest_terminal_summary(terminalreporter):
    """Every run ends with the host load it ran under, so a pass counts as one under load or not (Issue #153)."""
    _LOAD.sample()
    line = _LOAD.line()
    if line:
        terminalreporter.write_line(line)


def pytest_configure(config):
    config.sim_recorder = None
    if config.getoption("--record"):
        sys.path.insert(0, os.path.join(harness.REPO, "tools"))
        import mecon_iface
        from sim import record
        config.sim_recorder = rec = record.Recorder(config.getoption("--record"))
        rec.watch(mecon_iface)
        start = harness.Node.start
        harness.Node.start = lambda node, *a, **k: (rec.started(node.kind), start(node, *a, **k))[1]
    config.addinivalue_line("markers", "timescale(n): run the broker and nodes n times faster than real time")
    config.addinivalue_line("markers", "lockstep(quantum_us=1000, start_after=0): lock-step virtual time, broker-driven")


def _record_id(item):
    return os.path.basename(str(item.fspath)) + "::" + item.nodeid.split("::", 1)[1]


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_protocol(item):
    rec = item.config.sim_recorder
    if rec:
        rec.begin(_record_id(item))
    yield
    if rec:
        rec.end()


def pytest_sessionfinish(session):
    if session.config.sim_recorder:
        session.config.sim_recorder.write()


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item, call):
    outcome = yield
    rep = outcome.get_result()
    if item.config.sim_recorder:
        item.config.sim_recorder.report(_record_id(item), rep)
    loadinfo.annotate(rep)   # a failed test's report names the host's load (Issue #28)
    _LOAD.sample()           # and every report samples it, for the run's peak (Issue #153)
    if rep.when == "call":
        item.sim_call_failed = rep.failed


def _ether_log(e, last=40):
    """The broker's last transmissions, one per line: who sent what when, and who heard, lost or never got it."""
    with e.lock:
        txs = list(e.tx_log)[-last:]
    return "\n".join("  %-8s t=%.6fs toa=%dus len=%d type=%d route=%d heard=%s delivered=%s lost=%s"
                     % (t.src, t.start_us / 1e6, t.toa_us, t.length, (t.data[0] >> 2) & 0x0F, t.data[0] & 0x03,
                        t.heard_by, t.delivered_to, t.lost) for t in txs if t.data)


@pytest.fixture
def ether(tmp_path, request):
    ls = _lockstep(request)
    if ls:
        e = Ether(str(tmp_path / "ether.sock"), seed=7, lockstep=True, start_after=ls[1]).start()
    else:
        e = Ether(str(tmp_path / "ether.sock"), seed=7, time_scale=_scale(request)).start()
    yield e
    if getattr(request.node, "sim_call_failed", False):
        # the evidence for a failed radio test: what was on the air (shown under "Captured stdout teardown")
        print("ETHER LOG at broker time %.6f s (%s), last %d of %d transmissions:\n%s"
              % (e.now_us() / 1e6, "lock-step" if e.lockstep else "real time", min(40, len(e.tx_log)), len(e.tx_log),
                 _ether_log(e)))
    e.stop()
    assert not e.errors, e.errors


@functools.lru_cache(maxsize=1)
def _boots():
    return boots.load()


@pytest.fixture
def nodes(tmp_path, request):
    """Factory for nodes; every node is stopped at test end."""
    made = []

    def make(kind, name, **kw):
        _boots().check(_rel(request.node), kind)   # the plan would run this test for this role
        kw.setdefault("time_scale", _scale(request))
        ls = _lockstep(request)
        if ls:
            kw.setdefault("lockstep", True)
            kw.setdefault("quantum_us", ls[0])
        n = harness.Node(kind, name, tmp_path, **kw)
        made.append(n)
        return n

    yield make
    for n in made:
        n.stop()
