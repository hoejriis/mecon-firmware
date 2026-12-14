"""#821: a planned reboot ends the broker session with a DISCONNECT, so the broker publishes no last will.
Every planned path ends in board.reboot(), which first runs the hook MqttController::begin() sets (MeshCore.h,
MainBoard::runBeforeReboot). An unplanned stop (a killed process) must still leave the will to the broker."""
import json
import os
import re
import sys
import time

import pytest

sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import harness  # noqa: E402
from test_deployment_authority import broker, mqtt_boot  # noqa: E402,F401  (broker is a fixture)


def session_ends_cleanly(b):
    log = b.log()
    ids = set(re.findall(r"New client connected from \S+ as (mecon-\S+) ", log))
    assert len(ids) == 1, log   # the device's one client id
    me = ids.pop()
    # The broker writes its log on its own time: on a loaded host the line can come a moment after the device's process
    # has exited. Wait for it; a device that sent no DISCONNECT never gets the line and still fails here.
    end = time.time() + 5
    while "Client %s disconnected." % me not in log and time.time() < end:
        time.sleep(0.2)
        log = b.log()
    assert "Client %s disconnected." % me in log, "a clean DISCONNECT: %s" % log
    assert "Client %s closed its connection" % me not in log, log
    assert "Client %s has exceeded timeout" % me not in log, log
    return log


def still_online(b):
    assert json.loads(b.retained_status(5))["online"] is True, "the retained status was not replaced by a will"


def planned(d, how):
    if how == "device.reboot":
        assert d.i.request("device.reboot")["status"] == "ok"
    elif how == "device.reset":
        assert d.i.request("device.reset", {"scope": "radio"})["status"] == "ok"
    elif how == "native-reboot":   # CMD_REBOOT, the app's own reboot (MyMesh), not the interface's
        d.c.request_reboot()
    else:                           # the CLI line "reboot" over the companion frame
        d.c._send(bytes([harness.CMD_RUN_CLI_COMMAND]) + b"reboot")
    assert d.n.wait_exit(15) == 75


@pytest.mark.timescale(10)
@pytest.mark.parametrize("how", ["device.reboot", "device.reset", "native-reboot", "cli-reboot"])
def test_a_planned_reboot_sends_a_disconnect_and_no_will(nodes, tmp_path, broker, how):
    b = broker()
    d, _ = mqtt_boot(nodes, tmp_path, "dbr" + how[:3] + how[-2:], b)
    still_online(b)
    planned(d, how)
    session_ends_cleanly(b)
    still_online(b)   # no {"online":false} will replaced the retained status


@pytest.mark.timescale(10)
def test_an_unplanned_stop_still_leaves_the_will(nodes, tmp_path, broker):
    b = broker()
    d, _ = mqtt_boot(nodes, tmp_path, "dbrkill", b)
    d.n.stop()   # a killed process: no reboot path runs
    end = time.time() + 15
    while time.time() < end and json.loads(b.retained_status(5))["online"]:
        time.sleep(0.3)
    assert json.loads(b.retained_status(5))["online"] is False, "an unplanned end must leave the will"
