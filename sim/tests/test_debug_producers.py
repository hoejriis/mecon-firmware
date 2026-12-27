"""The debug events of the connectivity and update code (docs/contract/DEBUG.md section 5): the broker connect and its
CONNACK refusal, a failed lookup, a refused TCP connect, and an update step that fails with the HTTP status. Each is read
over the debug stream, and every event is searched for the secrets of section 2: a broker password, user name and client
id, and the query of a signed update URL."""
import json
import os
import sys
import time

import pytest

from sim import mqtt_broker
from sim.harness import MqttEnv, WifiEnv
from test_debug_stream import RTC, check, debug_events, iface
from test_deployment_authority import Dev, wrap
from test_update_download import Server, boot_wifi, offer_url, wait_state  # noqa: F401
from test_update_install import image, stage

pytestmark = pytest.mark.timescale(20)

PWD = "pw-marker-s3cret-dbg"
USER = "alice-marker-dbg"
QUERY = "sig=SIGNED-QUERY-marker-9f3a&token=TOKEN-marker-77"


@pytest.fixture(autouse=True)
def _tools():
    mqtt_broker.require_tools()


@pytest.fixture
def brokers(tmp_path):
    made = []

    def make(name, ip, port=18830, users=None):
        b = mqtt_broker.Broker(tmp_path, name, ip, port, None, None, users).start()
        made.append(b)
        return b
    yield make
    for b in made:
        b.stop()


def no_secret(texts, extra=()):
    for t in texts:
        for s in (PWD, USER, "SIGNED-QUERY", "TOKEN-marker", "mecon-") + tuple(extra):
            assert s not in t, (s, t)


def wait_for(i, pred, seconds=15.0):
    out = [check(e) for e in debug_events(i, seconds, until=lambda d: pred(d))]
    assert any(pred(d) for d in out), out
    return out


def mqtt_node(nodes, tmp_path, name, cmds, seed):
    wenv = WifiEnv(str(tmp_path / (name + ".wifi")))
    wenv.set("sim")
    menv = MqttEnv(str(tmp_path / (name + ".mqtt")))
    n = nodes("companion_standalone", name, seed=seed, rtc=RTC, wifi=wenv, mqtt=menv).start()
    c, _ = iface(n)
    assert "ssid is now" in c.cli("set wifi.profile 0 ssid sim")
    for cmd in cmds:
        assert c.cli(cmd).startswith(">"), cmd
    assert c.cli("set connectivity.mode wifi").startswith("OK")
    assert n.wait_exit(10) == 75
    n.start()
    return n


def static(host, port, user=None, pwd=None):
    cmds = ["set mqtt.profile 0 type static", "set mqtt.profile 0 host %s" % host, "set mqtt.profile 0 port %d" % port,
            "set mqtt.profile 0 tls off"]
    if user:
        cmds += ["set mqtt.profile 0 user %s" % user, "set mqtt.profile 0 pwd %s" % pwd]
    return cmds


def test_a_signed_subscriber_sees_the_broker_refuse_the_credentials(nodes, tmp_path, brokers):
    b = brokers("auth", "127.0.0.2", users={USER: PWD})
    n = mqtt_node(nodes, tmp_path, "dpa", static(b.ip, b.port, USER, "a-wrong-password-fake"), 41)
    d = Dev(n)
    assert d.provision()["status"] == "ok"
    r = d.send(wrap(d.node_key, "sub.start", {"stream": "debug", "lifetime_s": 120}, job=10, nonce=d.nonce()))
    assert r["status"] == "ok", r
    refused = lambda x: x["sub"] == "mqtt" and x["ev"] == "session" and x["ok"] is False  # noqa: E731
    evs = wait_for(d.i, refused)
    mine = [x for x in evs if x["sub"] in ("mqtt", "dns", "tls")]
    conn = [x for x in mine if x["ev"] == "connect"]
    assert conn and conn[0]["host"] == b.ip and conn[0]["port"] == b.port and conn[0]["tls"] is False and conn[0]["profile"] == 0, mine
    sess = [x for x in mine if refused(x)]
    assert sess[0]["code"] in (4, 5) and sess[0]["profile"] == 0 and sess[0]["ms"] >= 0, sess[0]   # CONNACK: bad credentials or not authorised
    assert min(x["seq"] for x in conn) < sess[0]["seq"]
    assert not [x for x in mine if x["sub"] == "tls"], "a plain connection has no TLS result"
    # the boot-before and this-boot entries of debug.list hold none of the secrets either
    r = d.send(wrap(d.node_key, "debug.list", {"from": 0}, job=11, nonce=d.nonce()))
    assert r["status"] == "ok", r
    no_secret([json.dumps(e) for e in evs] + [json.dumps(r)], extra=(d.c.pub_key[:4].hex(),))


def test_a_failed_lookup_and_a_refused_connect_are_reported_with_their_steps(nodes, tmp_path):
    n = mqtt_node(nodes, tmp_path, "dpd", static("nowhere.test", 18830), 43)   # a name nobody resolves
    c, i = iface(n)
    assert i.request("sub.start", {"stream": "debug", "lifetime_s": 120})["status"] == "ok"
    evs = wait_for(i, lambda x: x["sub"] == "dns" and x["ok"] is False)
    dns = [x for x in evs if x["sub"] == "dns"][0]
    assert dns["ev"] == "result" and dns["host"] == "nowhere.test" and dns["ms"] >= 0 and "code" in dns, dns
    sess = wait_for(i, lambda x: x["sub"] == "mqtt" and x["ev"] == "session" and x["ok"] is False)
    s = [x for x in sess if x["sub"] == "mqtt" and x["ev"] == "session"][0]
    assert s["code"] is None, "the attempt ended before the MQTT CONNECT: no code"
    # a literal address and a port nobody listens on: the TCP connect is refused, and the session says so
    assert c.cli("set mqtt.profile 0 port 1").startswith(">")   # the port first: the host edit starts the attempt
    assert c.cli("set mqtt.profile 0 host 127.0.0.9").startswith(">")
    seen = wait_for(i, lambda x: x["sub"] == "mqtt" and x["ev"] == "connect" and x["host"] == "127.0.0.9")
    conn = [x for x in seen if x["sub"] == "mqtt" and x["ev"] == "connect" and x["host"] == "127.0.0.9"][0]
    assert conn["port"] == 1 and not conn.get("history"), conn
    after = wait_for(i, lambda x: x["sub"] == "mqtt" and x["ev"] == "session" and x["seq"] > conn["seq"])
    s2 = [x for x in after if x["sub"] == "mqtt" and x["ev"] == "session" and x["seq"] > conn["seq"]][0]
    assert s2["ok"] is False and s2["code"] is None, s2


def test_an_update_step_fails_with_its_status_and_the_url_query_never_appears(nodes, tmp_path):
    server = Server()
    try:
        img = image(9000, b"dbgstep")
        server.paths["/i.bin?" + QUERY] = (404, b"gone", True)
        n, d, _ = boot_wifi(nodes, tmp_path, "dpu", 47)
        assert d.i.request("sub.start", {"stream": "debug", "lifetime_s": 120})["status"] == "ok"
        r = offer_url(d, stage(d, img), "http://127.0.0.1:%d/i.bin?%s" % (server.port, QUERY), rid="dbg-1")
        assert r["status"] == "ok", r
        g = wait_state(d, r["result"]["job"], ("failed",))
        assert g["result"]["error"] == "download-status", g
        evs = wait_for(d.i, lambda x: x["sub"] == "update" and x["ok"] is False)
        steps = [x for x in evs if x["sub"] == "update"]
        assert [x["step"] for x in steps if x["ok"]] == ["accepted"], steps
        bad = [x for x in steps if not x["ok"]][0]
        assert bad["ev"] == "step" and bad["job"] == "dbg-1" and bad["step"] == "download-status" and bad["code"] == 404, bad
        listed = d.i.request("debug.list", {"from": 0})
        assert listed["status"] == "ok", listed
        no_secret([json.dumps(e) for e in evs] + [json.dumps(listed)])
    finally:
        server.close()
