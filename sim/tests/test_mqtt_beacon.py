"""The Backend beacon on a simulated Companion (docs/MQTT.md, "Backend beacon"): a session that has heard a beacon on
`mecon/<device_id>/beacon` and then hears none for five stated periods ends as `silent`; a session that never heard one
keeps running, and a malformed payload arms nothing. The stated period is held to at least 10 s; time runs 10 times
faster than real time, so five periods of 10 s take 5 s."""
import os
import sys
import time

import pytest

sys.path.insert(0, os.path.dirname(__file__))
from test_device_interface import broker, mqtt_boot  # noqa: E402,F401  (broker is a fixture)

pytestmark = pytest.mark.timescale(10)
BEACON = '{"v":1,"period_s":10}'


def profile0(c):
    return c.cli("get mqtt.profile 0")


def test_a_beacon_that_stops_ends_the_session_as_silent(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "beacon", b)
    topic = "mecon/%s/beacon" % dev
    end = time.time() + 4
    while time.time() < end:          # a beacon every 5 virtual seconds, inside its period
        b.publish(topic, BEACON)
        time.sleep(0.5)
    assert c.cli("get mqtt.status").startswith("> connected"), c.cli("get mqtt.status")
    # No beacon from now on: five periods of 10 s are 5 s here. The session must end as silent.
    end = time.time() + 15
    while time.time() < end and "last=silent" not in profile0(c):
        time.sleep(0.3)
    assert "last=silent" in profile0(c), profile0(c)


def test_a_session_that_never_hears_a_beacon_keeps_running(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "nobeacon", b)
    b.publish("mecon/%s/beacon" % dev, '{"v":1}')         # no period: arms nothing
    b.publish("mecon/%s/beacon" % dev, "period_s=10")      # not an object: arms nothing
    time.sleep(8)                                          # 80 virtual seconds, eight periods of the shortest beacon
    assert c.cli("get mqtt.status").startswith("> connected"), c.cli("get mqtt.status")
    assert "last=silent" not in profile0(c), profile0(c)
