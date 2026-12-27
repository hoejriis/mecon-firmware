"""The device interface over the Companion's USB frames (docs/contract/DEVICE_INTERFACE.md), on a simulated standalone
Companion, through the reference client in tools/mecon_iface.py."""
import json
import os
import re
import subprocess
import sys
import time

import pytest

from sim import harness
from sim.harness import CompanionClient

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_iface  # noqa: E402

RTC = 1792800000


def start(nodes, name="iface", seed=11):
    n = nodes("companion_standalone", name, seed=seed, rtc=RTC).start()
    return n, client(n)


def client(n):
    c = CompanionClient(n)
    c.app_start()
    return c, mecon_iface.IfaceClient(c._send, c._read_frame)


def test_a_burst_of_broken_frames_answers_incomplete_once(nodes):
    """One lost byte throws the frame reader out of step, and each misread frame looks like a new message. That is one lost
    request, so a client hears of it once; the next burst, later, is told again, and a real request still runs between."""
    n = nodes("companion_standalone", "burst", seed=19, rtc=RTC).start()
    c, i = client(n)

    def burst(first):
        for x in range(first, first + 7):
            c._send(bytes([mecon_iface.FRAME_CODE, x, 0, 3]) + b"x" * mecon_iface.FRAME_PAYLOAD)
        answers = []
        end = time.time() + 0.8
        while time.time() < end:
            m = i.read_message(0.2)
            if m is not None and m.get("error") == "incomplete":
                answers.append(m)
        return answers

    assert len(burst(1)) == 1, "seven broken frames, one answer"
    assert i.request("hello", timeout=8)["status"] == "ok", "the link still works"
    time.sleep(1.2)
    assert len(burst(21)) == 1, "a later burst is told again"



@pytest.mark.timescale(60)
def test_at_sixty_times_real_time_a_request_whose_frames_are_300_ms_apart_is_still_whole(nodes):
    """The reassembly timeout runs from a message's first frame. At 60 times real time the device's 5 s is 83 ms of the
    client's wall clock, and a loaded CI host stalled the client longer than that within one request: rf.bulk answered
    `incomplete`. The simulator gives the client the device's 5 s of real time (src/helpers/iface/IfaceFrames.h), so a
    request whose last frame leaves about 0.9 s after its first is still whole; without it, it outlasts 83 ms."""
    n, (c, i) = start(nodes, "gap60")
    env = i.envelope("clock.get", {"pad": "g" * 600})
    frames = mecon_iface.fragment(json.dumps(env).encode(), 9)
    assert len(frames) > 2
    for f in frames:
        c._send(f)
        time.sleep(0.3)
    r = i.wait_result(env["id"], timeout=10)
    assert r["status"] == "ok", r

def test_hello_reports_identity_versions_and_capabilities(nodes):
    n, (c, i) = start(nodes)
    r = i.request("hello")
    assert r["status"] == "ok", r
    h = r["result"]
    assert h["interface"] == "1.0"
    assert re.fullmatch(r"[0-9a-f]{32}", h["device_id"]), h
    assert h["node_key"] == c.pub_key.hex(), "the native key is reported beside device_id"
    assert h["role"] == "companion"
    assert h["firmware"].startswith("v1.19.0-mecon"), h
    assert h["variant"] == "sim_companion_standalone", "the build, so a manager can offer the matching image: %s" % h
    assert h["upstream"] == "v1.19.0"
    assert h["epoch"] >= 1
    assert set(h["capabilities"]) >= {"hello", "status.get"}
    # The cable's receive ring (2 KB, as a Heltec V3's) less one 176-byte frame and its 3-byte header: what a request may
    # take and still arrive whole however long the device is busy (#519).
    assert h["limits"] == {"rx_bytes": 2048 - 179}, h.get("limits")


def test_device_id_is_kept_and_epoch_counts_boots(nodes):
    n, (c, i) = start(nodes)
    first = i.request("hello")["result"]
    for k in range(2):
        n.stop()
        n.start()
        c, i = client(n)
        again = i.request("hello")["result"]
        assert again["device_id"] == first["device_id"], "device_id survives a reboot"
        assert again["epoch"] == first["epoch"] + k + 1, "epoch is incremented on every boot"


def test_status_snapshot(nodes):
    n, (c, i) = start(nodes)
    s = i.request("status.get")["result"]
    h = i.request("hello")["result"]
    assert s["device_id"] == h["device_id"] and s["epoch"] == h["epoch"]
    assert isinstance(s["uptime_s"], int) and s["uptime_s"] >= 0
    assert s["heap"] is not None and s["heap"]["free"] > 0
    assert s["contacts"] == {"count": 0, "capacity": s["contacts"]["capacity"]} and s["contacts"]["capacity"] > 0
    assert s["connectivity"] in ("ble", "wifi")
    assert s["posture"] == "normal"
    assert "battery_mv" in s, "present: a number, or null when not measurable"


def test_requests_that_must_run_nothing(nodes):
    n, (c, i) = start(nodes)
    assert i.request("no.such.op")["status"] == "unknown-op"
    assert i.request("hello", v=2)["status"] == "unsupported-version"
    assert i.request("hello", auth={"sig": "x"})["status"] == "refused", "unverifiable authority is refused, not ignored"
    i.send_raw(b'{"v":1,"id":"bad","op":"hello",}')
    assert i.wait_result("bad")["status"] == "invalid"


def test_a_request_split_over_several_frames(nodes):
    n, (c, i) = start(nodes)
    pad = "x" * 600   # > 3 frames; unknown fields are ignored
    r = i.request("hello", args={"pad": pad})
    assert r["status"] == "ok", r
    assert len(json.dumps(i.envelope("hello", {"pad": pad}))) > 3 * mecon_iface.FRAME_PAYLOAD


def test_native_frames_interleave_with_interface_traffic(nodes):
    n, (c, i) = start(nodes)
    # a native request between the frames of an interface request: both are answered, neither is confused
    env = i.envelope("hello", {"pad": "y" * 400})
    frames = mecon_iface.fragment(json.dumps(env).encode(), 9)
    c._send(frames[0])
    native = c.request(bytes([22, 3]))   # CMD_DEVICE_QUERY
    assert native[0] == 13, "the native answer comes back while the interface message is half sent"
    for f in frames[1:]:
        c._send(f)
    assert i.wait_result(env["id"])["status"] == "ok"



def test_no_event_is_built_while_a_request_is_arriving_in_frames(nodes):
    # Signing an event holds the loop off the port; on a Heltec V3 that overflowed the 1 KB receive ring and lost the
    # request being received (#519). So an event that falls due mid-request waits until the request is whole.
    n, (c, i) = start(nodes, "rxhold")
    r = i.request("sub.start", {"stream": "radio", "period_s": 5, "lifetime_s": 60})
    assert r["status"] == "ok", r
    t0 = time.time()
    while time.time() < t0 + 3:                      # the first event comes at once; the next falls due at about +5 s
        i.read_message(0.2)
    env = i.envelope("clock.get", {"pad": "z" * 600})   # a small result: a large one leaves no queue room for the event
    frames = mecon_iface.fragment(json.dumps(env).encode(), 7)
    assert len(frames) > 1
    c._send(frames[0])                               # half a request, from +3 s
    held = []
    while time.time() < t0 + 7.5:                    # past the due time, inside the 5 s reassembly timeout
        m = i.read_message(0.2)
        if m and m.get("ev") == "radio":
            held.append(m)
    assert not held, "an event was built while a request was arriving: %s" % held
    for f in frames[1:]:
        c._send(f)
    assert i.wait_result(env["id"])["status"] == "ok"
    end, got = time.time() + 4, None
    while time.time() < end and got is None:
        got = next((e for e in i.events if e.get("ev") == "radio"), None)
        m = i.read_message(0.2)
        if m and m.get("ev") == "radio":
            got = m
    assert got, "the event held back is sent once the request is whole"

# ------------------------------------------------------------------ authorization follows the CLI table, per transport

PIN = 271828


def ble_boot(nodes, name, pin):
    n = nodes("companion_standalone", name, seed=13, rtc=RTC).start()
    c = CompanionClient(n)
    c.app_start()
    assert c.cli("set pin %d" % pin).startswith("> pin is now")
    c.close()
    n.restart()
    return n


@pytest.mark.timescale(10)
def test_a_paired_ble_phone_gets_hello(nodes):
    n = ble_boot(nodes, "bp", PIN)
    b = n.connect_ble(PIN)
    b.app_start()
    r = mecon_iface.IfaceClient(b._send, b._read_frame).request("hello")
    assert r["status"] == "ok", r
    assert "limits" not in r["result"], "the receive limit is the cable's; BLE has no such ring"


@pytest.mark.timescale(10)
def test_the_default_pin_is_refused_like_its_cli_line(nodes):
    n = ble_boot(nodes, "bd", 123456)
    b = n.connect_ble(123456)
    b.app_start()
    r = mecon_iface.IfaceClient(b._send, b._read_frame).request("hello")
    assert r == {"v": 1, "id": r["id"], "status": "refused", "error": "untrusted-transport"}, r
    f = b.request(bytes([harness.CMD_RUN_CLI_COMMAND]) + b"get name")
    assert f == bytes([1, 7]), "the CLI frame is refused on the same link (ERR not permitted): the same table decides"


@pytest.mark.timescale(10)
def test_a_result_goes_only_to_the_transport_that_asked(nodes):
    n = ble_boot(nodes, "bx", PIN)
    b = n.connect_ble(PIN)
    b.app_start()
    u = CompanionClient(n)
    u.app_start()
    ib = mecon_iface.IfaceClient(b._send, b._read_frame, id_prefix="ble")
    iu = mecon_iface.IfaceClient(u._send, u._read_frame, id_prefix="usb")
    assert ib.request("hello")["status"] == "ok"
    assert iu.read_message(timeout=1.5) is None, "the USB client sees nothing of the BLE request"
    assert iu.request("status.get")["status"] == "ok"
    assert ib.read_message(timeout=1.5) is None, "and the BLE client nothing of the USB one"


# ------------------------------------------------------------------ the published fixtures and schemas

import mecon_schema  # noqa: E402

FIXTURES = os.path.join(os.path.dirname(__file__), "..", "..", "docs", "contract", "fixtures")


def fixture(name):
    with open(os.path.join(FIXTURES, name)) as f:
        return json.load(f)


def expand(req):
    s = json.dumps(req, separators=(",", ":")).replace("PAD600", "x" * 600)
    return s.encode()


def assert_case(i, case, answer):
    exp = case["expect"]
    assert answer["status"] == exp["status"], (case["name"], answer)
    assert not mecon_schema.check(answer, mecon_schema.load("result.json")), (case["name"], answer)
    if "id" in exp:
        assert answer["id"] == exp["id"], (case["name"], answer)
    if "error" in exp:
        assert answer.get("error") == exp["error"], (case["name"], answer)
    if "schema" in exp:
        problems = mecon_schema.check(answer["result"], mecon_schema.load(exp["schema"]))
        assert not problems, (case["name"], problems)


def test_every_request_fixture_against_the_device(nodes):
    n, (c, i) = start(nodes, "fx")
    import mecon_fixture
    keys = mecon_fixture.schema_keys(lambda op, args: i.request(op, args))
    for case in fixture("requests.json")["cases"]:
        if "companion" not in case.get("roles", ["companion"]) or not mecon_fixture.applicable(case, keys)[0]:
            continue
        if "raw" in case:
            i.send_raw(case["raw"].encode())
            answer = i.wait_result(case["expect"].get("id", ""))
        else:
            assert not mecon_schema.check(case["request"], mecon_schema.load("request.json")) or case["request"]["v"] != 1 \
                or "auth" in case["request"], case["name"]
            i.send_raw(expand(case["request"]))
            answer = i.wait_result(case["request"]["id"])
        assert_case(i, case, answer)


@pytest.mark.timescale(10)
def test_the_transport_fixtures(nodes):
    n = ble_boot(nodes, "fxb", 123456)
    b = n.connect_ble(123456)
    b.app_start()
    i = mecon_iface.IfaceClient(b._send, b._read_frame)
    for case in fixture("requests.json")["transport_cases"]:
        assert case["transport"] == "ble-default-pin"
        i.send_raw(expand(case["request"]))
        assert_case(i, case, i.wait_result(case["request"]["id"]))


def test_the_framing_fixture(nodes):
    fx = fixture("framing.json")
    frames = [bytes.fromhex(h) for h in fx["frames_hex"]]
    assert mecon_iface.fragment(fx["message_utf8"].encode(), fx["xid"]) == frames, "the reference client frames it so"
    n, (c, i) = start(nodes, "fxf")
    for f in reversed(frames):   # any order
        c._send(f)
    assert i.wait_result("fx-frames")["status"] == "ok"


# ------------------------------------------------------------------ settings: config.schema / get / apply

def ok_result(answer, schema):
    assert answer["status"] == "ok", answer
    problems = mecon_schema.check(answer["result"], mecon_schema.load(schema))
    assert not problems, problems
    return answer["result"]


def test_the_schema_lists_every_key_over_its_pages(nodes):
    n, (c, i) = start(nodes, "cs")
    keys, cursor = [], 0
    while cursor is not None:
        page = ok_result(i.request("config.schema", {"cursor": cursor}), "config.schema.result.json")
        keys += page["keys"]
        cursor = page["next"]
    names = [k["key"] for k in keys]
    assert len(names) == len(set(names))
    assert {"name", "tx", "wifi.profile.{n}.ssid", "wifi.profile.{n}.pwd", "mqtt.profile.{n}.host"} <= set(names)
    pwd = next(k for k in keys if k["key"] == "wifi.profile.{n}.pwd")
    assert pwd["write_only"] and pwd["index"] == [0, 9]
    assert "lat" not in names, "a key exists only where the CLI has a line for it"


def test_get_reads_the_same_values_as_the_cli(nodes):
    n, (c, i) = start(nodes, "cg")
    assert c.cli("set wifi.profile 2 ssid lab net").startswith(">")
    assert c.cli("set wifi.profile 2 pwd TopSecret-fake").startswith(">")
    v = ok_result(i.request("config.get", {"keys": ["name", "tx", "wifi.profile.2.ssid", "wifi.profile.2.pwd",
                                                    "wifi.profile.4.priority"]}), "config.get.result.json")["values"]
    assert v["name"] == c.cli("get name")[2:]
    assert v["tx"] == int(c.cli("get tx")[2:])
    assert v["wifi.profile.2.ssid"] == "lab net" and v["wifi.profile.2.pwd"] == "set"
    assert v["wifi.profile.4.priority"] is None, "an unset profile has no priority"
    assert "TopSecret" not in json.dumps(v)


def test_apply_writes_through_the_cli_and_survives_a_reboot(nodes):
    n, (c, i) = start(nodes, "ca")
    r = ok_result(i.request("config.apply", {"set": {"name": "Lab node", "wifi.profile.1.ssid": "office",
                                                     "wifi.profile.1.pwd": "pw-fake-1", "wifi.profile.1.priority": 60}}),
                  "config.apply.result.json")
    assert r["complete"] and set(r["applied"].values()) == {"ok"}
    assert "pw-fake-1" not in json.dumps(r)
    assert c.cli("get name") == "> Lab node"
    assert c.cli("get wifi.profile 1") == "> 1: office prio=60 pwd=set last=none"
    n.stop()
    n.start()
    c, i = client(n)
    v = i.request("config.get", {"keys": ["name", "wifi.profile.1.ssid", "wifi.profile.1.pwd"]})["result"]["values"]
    assert v == {"name": "Lab node", "wifi.profile.1.ssid": "office", "wifi.profile.1.pwd": "set"}


def _renames(path):
    return int(dict(kv.split("=") for kv in open(path).read().split())["rename"])


def test_a_revert_saves_the_prefs_once_and_puts_back_every_key(nodes, tmp_path):
    """A revert key by key held the main loop about 6 s for a broker profile, as an apply did before it saved once."""
    calls = str(tmp_path / "calls")
    n = nodes("companion_standalone", "rev_save", seed=12, rtc=RTC, extra=["--fs-calls", calls]).start()
    c, i = client(n)

    def revert_cost(keys):
        r = i.request("config.apply", {"set": keys, "confirm": {"within_s": 300}})
        assert r["status"] == "ok" and r["result"]["state"] == "awaiting-confirm", r
        before = _renames(calls)
        q = i.request("job.cancel", {"job": r["result"]["job"]})
        assert q["status"] == "ok", q
        return _renames(calls) - before

    assert i.request("config.apply", {"set": {"wifi.profile.1.ssid": "first", "wifi.profile.1.priority": 10}})["status"] == "ok"
    one = revert_cost({"wifi.profile.1.ssid": "other"})
    three = revert_cost({"wifi.profile.1.ssid": "other", "wifi.profile.1.priority": 60, "wifi.profile.2.ssid": "lab"})
    assert three == one, "three keys cost one save, as one key does"
    v = i.request("config.get", {"keys": ["wifi.profile.1.ssid", "wifi.profile.1.priority", "wifi.profile.2.ssid"]})["result"]["values"]
    assert v == {"wifi.profile.1.ssid": "first", "wifi.profile.1.priority": 10, "wifi.profile.2.ssid": ""}, v
    n.stop()
    n.start()
    c, i = client(n)
    assert i.request("config.get", {"keys": ["wifi.profile.1.ssid"]})["result"]["values"] == {"wifi.profile.1.ssid": "first"}, "the one save reached the flash"


def test_an_apply_saves_the_prefs_once_and_a_cut_leaves_all_or_none(nodes, tmp_path):
    """Issue #231: one prefs save per key made a broker profile take about 10 s on a V4, and a power cut kept some keys."""
    calls = str(tmp_path / "calls")
    n = nodes("companion_standalone", "one_save", seed=11, rtc=RTC, extra=["--fs-calls", calls]).start()
    c, i = client(n)
    keys = {"name": "Five keys", "wifi.profile.1.ssid": "office", "wifi.profile.1.pwd": "pw-fake-1",
            "wifi.profile.1.priority": 60, "wifi.profile.2.ssid": "lab"}
    before = _renames(calls)
    assert i.request("config.apply", {"set": {"name": "One key"}})["result"]["complete"]
    one_key = _renames(calls) - before
    assert one_key >= 1
    before = _renames(calls)
    r = i.request("config.apply", {"set": keys})
    assert r["status"] == "ok" and r["result"]["complete"], r
    assert _renames(calls) - before == one_key, "five keys cost one save, as one key does"
    n.stop()
    n.start()
    c, i = client(n)
    v = i.request("config.get", {"keys": ["name", "wifi.profile.2.ssid"]})["result"]["values"]
    assert v == {"name": "Five keys", "wifi.profile.2.ssid": "lab"}, "the one save holds every key"

    # A cut during that one save: the file holds all the old values, none of the new.
    c.close()
    n.stop()
    n.fault_before = "rename:/prefs.json.tmp"
    n.start()
    c, i = client(n)
    try:
        i.request("config.apply", {"set": {"name": "Cut", "wifi.profile.2.ssid": "cut"}}, timeout=3)
    except Exception:
        pass
    assert n.wait_exit(10) == 99, "the fault hook cut the save"
    n.fault_before = None
    n.start()
    c, i = client(n)
    v = i.request("config.get", {"keys": ["name", "wifi.profile.2.ssid"]})["result"]["values"]
    assert v == {"name": "Five keys", "wifi.profile.2.ssid": "lab"}


def test_apply_writes_nothing_when_one_key_fails_its_check(nodes):
    n, (c, i) = start(nodes, "cx")
    before = c.cli("get name")
    r = i.request("config.apply", {"set": {"name": "Changed", "tx": 99}})
    assert r["status"] == "invalid" and r["error"] == "out-of-range:tx", r
    assert c.cli("get name") == before


def test_a_retried_apply_runs_once(nodes):
    n, (c, i) = start(nodes, "cr")
    first = i.request("config.apply", {"set": {"name": "First"}}, rid="apply-1")
    assert c.cli("set name Meanwhile") == "OK"
    again = i.request("config.apply", {"set": {"name": "First"}}, rid="apply-1")
    assert again == first, "the stored result, not a second run"
    assert c.cli("get name") == "> Meanwhile"


@pytest.mark.timescale(10)
def test_settings_over_ble_follow_the_cli_table(nodes):
    n = ble_boot(nodes, "cb", PIN)
    b = n.connect_ble(PIN)
    b.app_start()
    i = mecon_iface.IfaceClient(b._send, b._read_frame)
    assert i.request("config.apply", {"set": {"name": "Blephone"}})["status"] == "ok", "a paired phone may configure"
    b.close()
    n2 = ble_boot(nodes, "cd", 123456)
    d = n2.connect_ble(123456)
    d.app_start()
    j = mecon_iface.IfaceClient(d._send, d._read_frame)
    assert j.request("config.get", {"keys": ["name"]})["status"] == "refused"
    assert j.request("config.apply", {"set": {"name": "Nope"}})["status"] == "refused"


def test_the_recorded_schema_is_what_the_firmware_answers(nodes):
    rec = fixture("config_schema.recorded.json")
    n, (c, i) = start(nodes, "rs")
    for page in rec["pages"]:
        assert i.request("config.schema", {"cursor": page["cursor"]})["result"] == page["result"], (
            "config.schema drifted from docs/contract/fixtures/config_schema.recorded.json; re-record it with the change")


def test_the_recorded_radio_steps_are_what_the_firmware_answers(nodes):
    rec = fixture("config_radio.recorded.json")
    n, (c, i) = start(nodes, "rr")
    for step in rec["steps"]:
        a = i.request("config.apply", step["apply"])
        g = i.request("config.get", {"keys": ["radio"]})
        a.pop("id"); g.pop("id")
        assert (a, g) == (step["answer"], step["then_get"]), step["apply"]


# ------------------------------------------------------------------ over MQTT

from sim import mqtt_broker  # noqa: E402
from sim.harness import MqttEnv, WifiEnv  # noqa: E402

TLS_PORT = 18883


@pytest.fixture
def broker(tmp_path):
    mqtt_broker.require_tools()
    made = []

    def make(name="b", ip="127.0.0.2", tls=True):
        cert, key, fp = mqtt_broker.make_cert(str(tmp_path), name, ip) if tls else (None, None, None)
        b = mqtt_broker.Broker(tmp_path, name, ip, TLS_PORT if tls else 18830, cert, key, None).start()
        b.fingerprint = fp
        made.append(b)
        return b
    yield make
    for b in made:
        b.stop()


def mqtt_boot(nodes, tmp_path, name, b, anchor=True):
    """A standalone Companion in Wi-Fi mode with one static broker profile; returns (node, usb client, iface client,
    device_id), once the session is up."""
    wenv = WifiEnv(str(tmp_path / (name + ".wifi")))
    wenv.set("sim")
    menv = MqttEnv(str(tmp_path / (name + ".mqtt")))
    n = nodes("companion_standalone", name, seed=17, rtc=RTC, wifi=wenv, mqtt=menv).start()
    c, i = client(n)
    device_id = i.request("hello")["result"]["device_id"]
    for cmd in ["set wifi.profile 0 ssid sim", "set mqtt.profile 0 type static", "set mqtt.profile 0 host %s" % b.ip,
                "set mqtt.profile 0 port %d" % b.port, "set mqtt.profile 0 tls on"] + \
               (["set mqtt.profile 0 anchor %s" % b.fingerprint] if anchor else []):
        assert c.cli(cmd).startswith(">"), cmd
    assert c.cli("set connectivity.mode wifi").startswith("OK")
    assert n.wait_exit(10) == 75
    n.start()
    c, i = client(n)
    end = time.time() + 40
    while time.time() < end and not c.cli("get mqtt.status").startswith("> connected"):
        time.sleep(0.3)
    assert c.cli("get mqtt.status").startswith("> connected"), c.cli("get mqtt.status")
    time.sleep(2.0)   # past the settle time after the subscription
    return n, c, i, device_id


def test_a_request_sent_the_moment_online_appears_is_answered(nodes, tmp_path, broker):
    """"online" means requests are accepted. For 1.5 s after subscribing a device ignores them, since retained ones arrive
    then, so the status waits for that to end. A request in that window would get no answer at all."""
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "mon", b)
    c.close()
    n.stop()
    end = time.time() + 40
    while time.time() < end and '"online":false' not in (b.retained_status(2) or "").replace(" ", ""):
        time.sleep(0.5)
    args = b._client_args()
    resp = subprocess.Popen(["mosquitto_sub"] + args + ["-t", "mecon/%s/resp" % dev, "-C", "1", "-W", "60"], stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL, text=True)
    status = subprocess.Popen(["mosquitto_sub"] + args + ["-t", "mecon/%s/status" % dev, "-W", "60"], stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, text=True)
    time.sleep(1.0)
    n.start()
    try:
        for line in status.stdout:
            if json.loads(line).get("online") is True:
                break
        else:
            raise AssertionError("the device never said online")
        b.publish("mecon/%s/req" % dev, json.dumps({"v": 1, "id": "early", "op": "hello"}))
        out, _ = resp.communicate(timeout=10)
        assert out.strip() and json.loads(out)["id"] == "early", "the request was dropped: %r" % out
    finally:
        status.kill()
        resp.kill()


@pytest.mark.timescale(10)
def test_hello_and_config_over_a_verified_broker(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "mq", b)
    r = b.iface_request(dev, {"v": 1, "id": "m1", "op": "hello"})
    assert r["status"] == "ok" and r["result"]["device_id"] == dev, r
    assert not mecon_schema.check(r["result"], mecon_schema.load("hello.result.json"))
    r = b.iface_request(dev, {"v": 1, "id": "m2", "op": "config.apply", "args": {"set": {"name": "ViaMqtt"}}})
    assert r["status"] == "ok" and r["result"]["complete"], r
    assert c.cli("get name") == "> ViaMqtt"
    # a verified broker may write but not change the posture class: the line is refused before anything is written
    r = b.iface_request(dev, {"v": 1, "id": "m3", "op": "config.apply",
                              "args": {"set": {"name": "NotThis", "connectivity.mode": "ble"}}})
    assert r == {"v": 1, "id": "m3", "status": "refused", "error": "refused:connectivity.mode"}, r
    assert c.cli("get name") == "> ViaMqtt"


@pytest.mark.timescale(10)
def test_status_is_published_under_device_id_only(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "st", b)
    assert b.retained_on("mecon/%s/status" % dev) is not None
    node_id = c.pub_key[:4].hex()
    assert b.retained_on("mecon/%s/status" % node_id, timeout=2) is None, "no second status topic, no second last will"


@pytest.mark.timescale(10)
def test_the_same_request_over_usb_and_mqtt_runs_once(nodes, tmp_path, broker):
    # The same id from another caller runs nothing, and the stored result stays the cable's (#476)
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "dd", b)
    first = i.request("config.apply", {"set": {"name": "Once"}}, rid="job-7")
    assert c.cli("set name Meanwhile") == "OK"
    again = b.iface_request(dev, {"v": 1, "id": "job-7", "op": "config.apply", "args": {"set": {"name": "Once"}}})
    assert again["status"] == "invalid" and again["error"] == "id-in-use", (first, again)
    assert c.cli("get name") == "> Meanwhile"
    assert i.request("config.apply", {"set": {"name": "Once"}}, rid="job-7").raw == first.raw, "the cable still gets it"


@pytest.mark.timescale(10)
def test_an_unverified_broker_is_refused(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "uv", b, anchor=False)   # TLS without an anchor: not verified
    r = b.iface_request(dev, {"v": 1, "id": "u1", "op": "hello"})
    assert r == {"v": 1, "id": "u1", "status": "refused", "error": "broker-not-verified"}, r


# ------------------------------------------------------------------ subscriptions: the health stream

def events(i, n, timeout=30.0):
    """The next n events seen by client i (results are not expected meanwhile)."""
    end = time.time() + timeout
    while len(i.events) < n and time.time() < end:
        m = i.read_message(timeout=1.0)
        if m is not None and "ev" in m:
            i.events.append(m)
    got, i.events = i.events[:n], i.events[n:]
    return got


@pytest.mark.timescale(10)
def test_health_events_follow_a_subscription_and_stop_with_it(nodes):
    n, (c, i) = start(nodes, "he")
    epoch = i.request("hello")["result"]["epoch"]
    r = i.request("sub.start", {"stream": "health", "period_s": 5, "lifetime_s": 120})
    assert r["status"] == "ok" and r["result"] == {"stream": "health", "period_s": 5, "lifetime_s": 120}, r
    got = events(i, 3)
    assert len(got) == 3, got
    for e in got:
        assert not mecon_schema.check(e, mecon_schema.load("event.json")), e
        assert not mecon_schema.check(e["data"], mecon_schema.load("event.health.json")), e
        assert e["ev"] == "health" and e["epoch"] == epoch
    assert [e["seq"] for e in got] == list(range(got[0]["seq"], got[0]["seq"] + 3)), "one sequence, no gaps"
    assert i.request("sub.stop", {"stream": "health"})["result"] == {"stream": "health", "active": False}
    i.events.clear()
    assert events(i, 1, timeout=12) == [], "no event after sub.stop"


@pytest.mark.timescale(10)
def test_a_subscription_lapses_at_its_lifetime(nodes):
    n, (c, i) = start(nodes, "hl")
    assert i.request("sub.start", {"stream": "health", "period_s": 5, "lifetime_s": 10})["status"] == "ok"
    first = events(i, 2, timeout=20)
    assert len(first) == 2
    time.sleep(2.0)   # 20 s of node time: past the lifetime
    i.events.clear()
    assert events(i, 1, timeout=12) == [], "an unrenewed subscription lapses"


@pytest.mark.timescale(10)
def test_two_transports_get_the_same_event(nodes):
    n = ble_boot(nodes, "h2", PIN)
    b = n.connect_ble(PIN)
    b.app_start()
    u = CompanionClient(n)
    u.app_start()
    ib = mecon_iface.IfaceClient(b._send, b._read_frame, id_prefix="ble")
    iu = mecon_iface.IfaceClient(u._send, u._read_frame, id_prefix="usb")
    assert iu.request("sub.start", {"stream": "health", "period_s": 5, "lifetime_s": 120})["status"] == "ok"
    assert ib.request("sub.start", {"stream": "health", "period_s": 5, "lifetime_s": 120})["status"] == "ok"
    eu, eb = events(iu, 4), events(ib, 4)
    common = {(e["epoch"], e["seq"]) for e in eu} & {(e["epoch"], e["seq"]) for e in eb}
    assert len(common) >= 2, (eu, eb)
    for key in common:
        a = next(e for e in eu if (e["epoch"], e["seq"]) == key)
        z = next(e for e in eb if (e["epoch"], e["seq"]) == key)
        assert a == z, "one event, the same bytes on both transports, so a Backend can drop the second copy"


@pytest.mark.timescale(10)
def test_health_events_over_mqtt(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "hm", b)
    r = b.iface_request(dev, {"v": 1, "id": "s1", "op": "sub.start", "args": {"stream": "health", "period_s": 5, "lifetime_s": 120}})
    assert r["status"] == "ok", r
    got = b.next_message("mecon/%s/ev/health" % dev, timeout=15, count=2)
    assert len(got) == 2, got
    assert got[1]["seq"] == got[0]["seq"] + 1
    assert not mecon_schema.check(got[0]["data"], mecon_schema.load("event.health.json"))


@pytest.mark.timescale(10)
def test_logs_are_refused_over_a_verified_mqtt_session_but_not_to_the_cable(nodes, tmp_path, broker):
    """The logs stream is class posture, like `get audit`: the table gives a TLS-verified broker session reads and
    writes but not posture, so the same sub.start that health gets is refused, and the cable gets it."""
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "lgm", b)
    r = b.iface_request(dev, {"v": 1, "id": "l1", "op": "sub.start", "args": {"stream": "logs", "lifetime_s": 120}})
    assert r["status"] == "refused", r
    r = b.iface_request(dev, {"v": 1, "id": "l2", "op": "sub.start", "args": {"stream": "health", "period_s": 5}})
    assert r["status"] == "ok", r
    r = i.request("sub.start", {"stream": "logs", "lifetime_s": 120})
    assert r["status"] == "ok", r


# ------------------------------------------------------------------ get device.id: how a Backend learns device_id
# for a device upgraded in place, over the CLI paths it already has


def test_get_device_id_on_the_cli_matches_hello(nodes):
    n, (c, i) = start(nodes, "did")
    h = i.request("hello")["result"]
    assert c.cli("get device.id").split(" ")[:2] == [">", h["device_id"]]   # the signature: test_device_id_binding.py


@pytest.mark.timescale(10)
def test_get_device_id_over_the_legacy_cli_topic(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "didm", b)
    r = b.cli_request(c.pub_key[:4].hex(), "get device.id")
    assert r is not None and r["status"] == "ok" and r["reply"].split(" ")[:2] == [">", dev], r



# ------------------------------------------------------------------ the connectivity stream (TELEMETRY.md)

def next_event(i, stream, timeout):
    end = time.time() + timeout
    while time.time() < end:
        m = i.read_message(1.0)
        if m and m.get("ev") == stream:
            return m
    return None


@pytest.mark.timescale(10)
def test_connectivity_reports_the_links_and_each_change_at_once(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "conn", b)
    assert "stream.connectivity" in i.request("hello")["result"]["capabilities"]
    r = i.request("sub.start", {"stream": "connectivity", "period_s": 3600, "lifetime_s": 600})
    assert r["status"] == "ok", r
    e = next_event(i, "connectivity", 20)
    assert e is not None, "no first event"
    d = e["data"]
    assert not mecon_schema.check(d, mecon_schema.load("event.connectivity.json")), d
    assert d["mode"] == "wifi"
    assert d["wifi"]["state"] == "connected" and d["wifi"]["ssid"] == "sim" and d["wifi"]["ip"], d
    w = d["wifi"]
    assert w["next_try_s"] is None and w["backoff_why"] is None and w["last_fail_profile"] is None, w   # not in backoff
    assert w["last_scan"]["ok"] is True and w["last_scan"]["heard"] >= 1, w
    assert {"profile": 0, "rssi_dbm": w["last_scan"]["profiles"][0]["rssi_dbm"]} in w["last_scan"]["profiles"], w
    assert d["mqtt"]["state"] == "connected" and d["mqtt"]["tls"] == "verified", d
    assert d["mqtt"]["broker"] == "%s:%d" % (b.ip, b.port) and d["mqtt"]["reconnects"] == 0, d
    assert "pwd" not in json.dumps(d), "no password, ever"
    # The broker goes away: the next event comes with the change, not an hour later.
    b.stop()
    e = next_event(i, "connectivity", 30)
    assert e is not None, "no event on the change"
    assert e["data"]["mqtt"]["state"] != "connected", e
    # It comes back: one reconnect, reported with the change.
    b.start()
    back = None
    end = time.time() + 90
    while time.time() < end and back is None:
        e = next_event(i, "connectivity", 5)
        if e and e["data"]["mqtt"]["state"] == "connected":
            back = e
    assert back is not None, "the session never came back"
    assert back["data"]["mqtt"]["reconnects"] == 1, back


@pytest.mark.timescale(10)
def test_a_job_event_raised_inside_a_broker_request_leaves_the_request_whole(nodes, tmp_path, broker):
    """The job's event goes out while its request is being answered, and the client library's one buffer holds the request:
    the answer must still name the request and carry its job."""
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "jev", b)
    r = b.iface_request(dev, {"v": 1, "id": "tentative-job-1", "op": "config.apply", "args": {"set": {"tx": 5}, "confirm": {"within_s": 60}}})
    assert r is not None, "no answer"
    assert r["id"] == "tentative-job-1" and r["status"] == "ok" and r["result"]["state"] == "awaiting-confirm", r
    assert r["result"]["job"] == "tentative-job-1", r


def test_a_result_that_does_not_fit_is_refused_under_its_own_id(nodes):
    """Requests a client gave up on, answered together: first boot takes long enough for a client to send many hellos. A
    refusal with an empty id read as the answer to whatever the client was waiting for by then (v4test, every first boot)."""
    n, (c, i) = start(nodes, "qfull", 23)
    for k in range(8):
        i.send_raw(b'{"v":1,"id":"h%d","op":"hello"}' % k)
    i.send_raw(b'{"v":1,"id":"ap","op":"config.apply","args":{"set":{"tx":10}}}')
    got = []
    end = time.time() + 4
    while time.time() < end:
        m = i.read_message(0.3)
        if m is not None and "ev" not in m:
            got.append(m)
    refused = [m for m in got if m["status"] == "busy" and m.get("error") == "queue-full"]
    assert refused, "nothing was refused, so this proves nothing: %s" % [m["status"] for m in got]
    assert all(m["id"] for m in refused), refused
    ids = [m["id"] for m in got]
    assert len(ids) == len(set(ids)) and set(ids) <= {"h%d" % k for k in range(8)} | {"ap"}, "at most one answer each: %s" % ids
    # With the 8 slots full even the refusal has no room, so a request can go unanswered (DEVICE_INTERFACE.md section 2).
    r = i.request("hello", rid=refused[0]["id"], timeout=5)
    assert r["status"] == "ok" and r["result"]["node_key"], "the same id gets the result: %s" % r
    # The device caches a result before queueing it, whichever way the push goes, so this holds for a refused apply too.
    assert i.request("config.get", {"keys": ["tx"]})["result"]["values"]["tx"] in (10, "10"), "it ran"
    assert i.request("config.apply", {"set": {"tx": 11}})["status"] == "ok"
    ap = i.request("config.apply", {"set": {"tx": 10}}, rid="ap", timeout=5)
    assert ap["status"] == "ok", "the same id gets its result: %s" % ap
    assert i.request("config.get", {"keys": ["tx"]})["result"]["values"]["tx"] in (11, "11"), "and it does not run twice"
