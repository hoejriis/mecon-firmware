"""The hang breadcrumb (src/helpers/HangCrumb.h) on a boot that was not a watchdog reset.

The simulated board has no watchdog and no reset reason, so a hang cannot be made here: what a watchdog reset leaves, and
its capture at the next boot, is held by the native unit test (test/test_hang_crumb) and by the hardware read. What is
checked here, through the real application, is the other half: a normal boot reports no `last_hang` anywhere (`status.get`,
the runtime stream's boot event), and `get mecon.lasthang` says `none`."""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from test_telemetry_streams import check, collect, companion  # noqa: E402


def test_a_normal_boot_reports_no_last_hang(nodes):
    n, c, i = companion(nodes, "lh1")
    assert c.cli("get mecon.lasthang") == "> none"
    assert "last_hang" not in i.request("status.get")["result"]
    assert i.request("sub.start", {"stream": "runtime", "period_s": 60, "lifetime_s": 60})["status"] == "ok"
    evs = collect(i, "runtime", 3.0)
    assert len(evs) == 2, evs                       # the snapshot, then the boot event
    for e in evs:
        assert "last_hang" not in check(e, "runtime"), e
