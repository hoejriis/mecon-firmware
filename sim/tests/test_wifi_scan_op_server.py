"""diag.wifi.scan (docs/contract/DEBUG.md section 4) on the Repeater and Room server console of a Wi-Fi build.

Both server roles list the operation in `hello` where the build has Wi-Fi, so each must be seen to answer it: on the
cable of a device in no Deployment the request is unsigned, and the answer carries the networks the last scan heard,
never a passphrase."""
import json
import time

import pytest

from sim.harness import WifiEnv

from test_device_interface_server import client  # noqa: E402  (it puts tools/ on the path)
import mecon_schema  # noqa: E402

pytestmark = pytest.mark.timescale(20)

HOME_PW = "home-passphrase-fake"
AP_PW = "neighbour-passphrase-fake"
ROLES = [("repeater_wifi", "repeater"), ("room_server_wifi", "room")]


def capabilities(i):
    caps, cursor = [], None
    while True:
        r = i.request("hello", {"cursor": cursor} if cursor is not None else None)["result"]
        caps += r["capabilities"]
        if r.get("next") is None:
            return caps
        cursor = r["next"]


@pytest.mark.parametrize("kind,role", ROLES)
def test_a_server_answers_the_scan_on_its_cable(nodes, tmp_path, kind, role):
    e = WifiEnv(str(tmp_path / (role + ".wifi")))
    e.set("sim")   # the build's compile-time default network, open
    e.set("home", HOME_PW, rssi=-30, channel=11, bssid="aa:bb:cc:00:00:01", auth=3)
    for k in range(4):
        e.set("ap-%02d" % k, AP_PW, rssi=-50 - 5 * k, channel=1 + k)
    n = nodes(kind, "ws" + role, wifi=e).start()
    time.sleep(0.8)   # 16 s of node time: the first scan has ended
    _, i = client(n)
    assert "diag.wifi.scan" in capabilities(i)
    r = i.request("diag.wifi.scan", {"from": 0})
    assert r["status"] == "ok", r
    problems = mecon_schema.check(r["result"], mecon_schema.load("diag.wifi.scan.result.json"))
    assert not problems, (problems, r)
    text = json.dumps(r)
    for s in (HOME_PW, AP_PW):
        assert s not in text, (s, text)
