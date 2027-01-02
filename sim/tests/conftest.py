import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))

from sim import harness, quarantine  # noqa: E402
import loadinfo  # noqa: E402
from sim.ether import Ether  # noqa: E402


@pytest.fixture(scope="session", autouse=True)
def _binaries_present():
    for kind, path in harness.BIN.items():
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
    parser.addoption("--record", default=None, metavar="FILE",
                     help="write down what each test started and which operations answered ok (sim/record.py)")
    parser.addoption("--quarantine", default="run", choices=("run", "leave-out", "report"),
                     help="the tests in sim/quarantine.txt: run them as any other, leave them out, or run them and report a "
                          "failure as expected, which fails no run (the nightly)")


def _leave_out_quarantined(config, items):
    """--quarantine leave-out. After the split into shards, so a line in the list moves no other test."""
    config.sim_left_out = []
    if config.getoption("--quarantine") != "leave-out":
        return
    config.sim_left_out = [item for item in items if quarantine.function(_record_id(item)) in config.sim_quarantine]
    items[:] = [item for item in items if item not in config.sim_left_out]
    config.hook.pytest_deselected(items=config.sim_left_out)


@pytest.hookimpl(hookwrapper=True)
def pytest_collection_modifyitems(config, items):
    _keep_shard(config, items)
    yield   # pytest's own -k and -m
    _leave_out_quarantined(config, items)


def _keep_shard(config, items):
    """--shard i/n keeps this shard's tests. Every shard collects the same suite and sim/shard.py assigns each test to
    exactly one, so splitting cannot drop a test."""
    spec = config.getoption("--shard")
    if not spec:
        return
    from sim import shard
    index, count = shard.parse(spec)
    here = os.path.dirname(os.path.abspath(__file__))
    rel = {item: os.path.relpath(str(item.fspath), here) + "::" + item.nodeid.split("::", 1)[1] for item in items}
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
    config = terminalreporter.config
    for test in sorted({quarantine.function(_record_id(item)) for item in config.sim_left_out}):
        terminalreporter.write_line("left out, in quarantine: %s (Issue #%d)" % (test, config.sim_quarantine[test]))


def pytest_configure(config):
    config.sim_recorder = None
    config.sim_left_out = []
    config.sim_quarantine = quarantine.load()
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


def pytest_sessionfinish(session, exitstatus):
    if exitstatus == pytest.ExitCode.NO_TESTS_COLLECTED and session.config.sim_left_out:
        session.exitstatus = pytest.ExitCode.OK   # every planned test is in quarantine: nothing to run is no failure
    if session.config.sim_recorder:
        session.config.sim_recorder.write()


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item, call):
    outcome = yield
    rep = outcome.get_result()
    if item.config.sim_recorder:
        item.config.sim_recorder.report(_record_id(item), rep)
    issue = item.config.sim_quarantine.get(quarantine.function(_record_id(item)))
    loadinfo.annotate(rep)   # a failed test's report names the host's load (Issue #28)
    _LOAD.sample()           # and every report samples it, for the run's peak (Issue #153)
    if rep.when == "call":
        item.sim_call_failed = rep.failed
    if issue and rep.failed and item.config.getoption("--quarantine") == "report":
        rep.outcome, rep.wasxfail = "skipped", "in quarantine, Issue #%d" % issue   # shown, and read by ci/night_sim.py, as xfailed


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


@pytest.fixture
def nodes(tmp_path, request):
    """Factory for nodes; every node is stopped at test end."""
    made = []

    def make(kind, name, **kw):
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
