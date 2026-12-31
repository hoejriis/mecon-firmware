"""What the debug ring says of the BLE link, a provisioning, a configuration write, the broker session (its name lookup and
its discovery included) and an update job
(docs/contract/DEBUG.md section 5), read back with debug.list and off the debug stream on the simulated board.

The simulated BLE link has no radio, so its entries carry no raw code (null) and only the reason; the codes and their
reasons are held by the native test (test/test_debug_ring). A simulated node restarts as a new process, so what the ring
held before a reboot is read off the stream while it is still running."""
import hashlib
import json
import time

import pytest

from sim.harness import CompanionClient, MqttEnv, PairingRejected, node_log
from test_companion_mqtt import PLAIN, TLS, _tools, brokers, discovery, static, wait_status  # noqa: F401  (brokers and _tools are fixtures)
from test_debug_stream import check, debug_events, iface
from test_deployment_authority import Dev, provision_args, wrap
from test_mqtt_broker_roles import boot_wifi
from test_update_install import NEW, OLD, declare, image, job_get, offer, push, stage, start
from test_update_download import Server, offer_url, wait_state
from test_updates import Dev as UDev

import mecon_iface  # noqa: E402  (tools/, on the path once test_debug_stream is imported)
import mecon_schema  # noqa: E402

RTC = 1760000000
PIN = 246813


def ring(request):
    """Every entry of this boot, oldest first, each against the event's schema."""
    seen, frm = [], 0
    while frm is not None:
        r = request("debug.list", {"from": frm})
        assert r["status"] == "ok", r
        seen += r["result"]["entries"]
        frm = r["result"]["next"]
    for e in seen:
        problems = mecon_schema.check(dict(e, dropped=0), mecon_schema.load("event.debug.json"))
        assert not problems, (problems, e)
    return seen


def of(entries, *subs):
    """(sub/ev, own members) of the entries of these subsystems."""
    base = ("seq", "up_ms", "ts", "sub", "ev", "history", "dropped")
    return [("%s/%s" % (e["sub"], e["ev"]), {k: v for k, v in e.items() if k not in base}) for e in entries if e["sub"] in subs]


def wait_for(fn, what, timeout=10.0):
    end = time.time() + timeout
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(0.1)
    raise AssertionError("timed out waiting for " + what)


# ------------------------------------------------------------------ BLE

def ble_node(nodes, name, seed):
    n = nodes("companion_standalone", name, seed=seed, rtc=RTC).start()
    c, _ = iface(n)
    assert c.cli("set pin %d" % PIN).startswith("> pin is now")
    c.close()
    n.restart()
    return n


def test_a_pairing_a_wrong_pin_and_a_dropped_link_are_listed(nodes):
    n = ble_node(nodes, "evb", 81)
    _, i = iface(n)
    with pytest.raises(PairingRejected):
        n.connect_ble(111111)
    b = n.connect_ble(PIN)
    b.sock.close()
    got = wait_for(lambda: (lambda e: e if len(e) >= 6 else None)(of(ring(i.request), "ble")), "the six BLE entries")
    assert got == [("ble/connect", {}), ("ble/auth-failed", {"code": None, "name": "pin"}),
                   ("ble/disconnect", {"code": None, "name": "local"}),
                   ("ble/connect", {}), ("ble/authenticated", {}),
                   ("ble/disconnect", {"code": None, "name": "peer"})], got
    text = json.dumps(ring(i.request))
    assert str(PIN) not in text and "111111" not in text, "a PIN, given or set, is never in the ring"


def test_a_neighbour_that_keeps_failing_to_pair_does_not_push_the_boot_out_of_the_ring(nodes):
    n = ble_node(nodes, "evn", 82)
    _, i = iface(n)
    for _ in range(30):   # 90 events: more than the whole ring
        with pytest.raises(PairingRejected):
            n.connect_ble(111111)
    entries = ring(i.request)
    assert entries[0]["seq"] == 0 and entries[0]["ev"] == "reset", entries[:2]
    assert 12 <= len(of(entries, "ble")) < 40, len(of(entries, "ble"))


# ------------------------------------------------------------------ provisioning and configuration

def test_a_provisioning_is_listed_from_its_start_to_its_end(nodes):
    n = nodes("companion_standalone", "evp", seed=83, rtc=RTC).start()
    d = Dev(n)
    bad = provision_args(d.node_key)
    bad["deployment"]["authority_set_sig"] = bad["deployment"]["authority_set_sig"][:-8] + "AAAAAAA="
    r = d.i.request("deployment.provision", bad)
    assert r["status"] != "ok", r
    assert of(ring(d.i.request), "provision") == [
        ("provision/started", {"first": True}), ("provision/failed", {"why": r["error"]})]
    assert d.provision()["status"] == "ok"
    d.i.request("deployment.provision", provision_args(d.node_key))   # the same again, unsigned: the read-back

    def signed(op, args):
        signed.job += 1
        return d.send(wrap(d.node_key, op, args, job=signed.job, nonce=d.nonce()))
    signed.job = 10
    assert of(ring(signed), "provision")[2:] == [
        ("provision/started", {"first": True}), ("provision/completed", {"duplicate": False}),
        ("provision/started", {"first": False}), ("provision/completed", {"duplicate": True})]


def test_a_provisioning_nobody_vouches_for_is_no_attempt(nodes):
    n = ble_node(nodes, "evu", 84)
    _, i = iface(n)
    b = CompanionClient(n, sock=n.connect_ble(PIN).sock)
    b.device_query()
    b.app_start()
    bi = mecon_iface.IfaceClient(b._send, b._read_frame)
    r = bi.request("deployment.provision", provision_args(bi.request("hello")["result"]["node_key"]))
    assert r["status"] == "refused", r
    assert of(ring(i.request), "provision") == []


def test_a_configuration_write_names_its_keys_and_never_a_value(nodes):
    n = nodes("companion_standalone", "evc", seed=85, rtc=RTC).start()
    _, i = iface(n)
    r = i.request("config.apply", {"set": {"name": "value-not-to-be-seen", "wifi.profile.0.pwd": "a-secret-passphrase"}})
    assert r["status"] == "ok" and r["result"]["complete"] is True, r
    entries = ring(i.request)
    assert of(entries, "config") == [("config/write", {"key": "name", "ok": True}),
                                     ("config/write", {"key": "wifi.profile.0.pwd", "ok": True})]
    text = json.dumps(entries)
    assert "value-not-to-be-seen" not in text and "a-secret-passphrase" not in text, text
    assert i.request("config.apply", {"set": {"no.such.key": 1}})["status"] == "invalid"
    assert len(of(ring(i.request), "config")) == 2, "a refused request wrote nothing"


# ------------------------------------------------------------------ the broker session

def broker_node(nodes, tmp_path, name, commands):
    n = boot_wifi(nodes, tmp_path, name, commands)
    c, i = iface(n)
    return n, c, i


@pytest.mark.timescale(10)
def test_a_refused_login_then_a_session_and_its_loss(nodes, tmp_path, brokers):  # noqa: F811
    b = brokers("evm", "127.0.0.2", users={"dev": "right-broker-password"})
    n, c, i = broker_node(nodes, tmp_path, "evm", static(0, "127.0.0.2", PLAIN, 50, user="dev", pwd="wrong-broker-password"))
    got = wait_for(lambda: [e for e in of(ring(i.request), "mqtt", "tls") if e[0] == "mqtt/session"], "a failed session", 30)
    assert got[0][1].pop("ms") >= 0
    assert got[0] == ("mqtt/session", {"code": 5, "profile": 0, "ok": False, "name": "auth"}), got[0]
    first = of(ring(i.request), "mqtt")[0]
    assert first == ("mqtt/connect", {"profile": 0, "port": PLAIN, "tls": False, "host": "127.0.0.2"}), first
    assert "pwd" in c.cli("set mqtt.profile 0 pwd right-broker-password")
    wait_status(c, "connected")
    ok = of(ring(i.request), "mqtt")[-1]
    assert ok[1].pop("ms") >= 0
    assert ok == ("mqtt/session", {"code": 0, "profile": 0, "ok": True}), ok
    b.stop()
    drop = wait_for(lambda: [e for e in of(ring(i.request), "mqtt") if e[0] == "mqtt/drop"], "the drop", 30)
    assert drop[0][1]["name"] == "dropped" and drop[0][1]["profile"] == 0 and isinstance(drop[0][1]["code"], int), drop
    text = json.dumps(ring(i.request))
    assert "broker-password" not in text and '"dev"' not in text and "mecon-" not in text, text


@pytest.mark.timescale(10)
def test_the_tls_result_says_how_the_broker_was_verified(nodes, tmp_path, brokers):  # noqa: F811
    good = brokers("evt", "127.0.0.2", port=TLS, tls=True)
    brokers("evq", "127.0.0.3", port=PLAIN)   # speaks no TLS: a handshake there fails with the library's code
    n, c, i = broker_node(nodes, tmp_path, "evt",
                   static(0, "127.0.0.2", TLS, 50, tls=True, anchor="00" * 32) + static(1, "127.0.0.3", PLAIN, 40, tls=True))

    def results():
        return {e[1]["profile"]: e[1] for e in of(ring(i.request), "tls")}
    got = wait_for(lambda: (lambda r: r if len(r) == 2 else None)(results()), "a TLS result of each broker", 60)
    assert got[0] == {"code": None, "profile": 0, "ok": False, "verify": "anchor-mismatch"}, got
    assert got[1].pop("code") not in (None, 0), "a failed handshake has the library's own code"
    assert got[1] == {"profile": 1, "ok": False, "verify": None}, got
    names = {(e[1]["profile"], e[1]["name"]) for e in of(ring(i.request), "mqtt") if e[0] == "mqtt/session"}
    assert names == {(0, "pin"), (1, "tls")}, names
    assert "anchor" in c.cli("set mqtt.profile 0 anchor " + good.fingerprint)
    wait_status(c, "connected", 60)
    assert results()[0] == {"code": None, "profile": 0, "ok": True, "verify": "verified"}


@pytest.mark.timescale(10)
def test_an_unanchored_broker_is_not_called_verified(nodes, tmp_path, brokers):  # noqa: F811
    brokers("evw", "127.0.0.2", port=TLS, tls=True)
    n, c, i = broker_node(nodes, tmp_path, "evw", static(0, "127.0.0.2", TLS, 50, tls=True))
    wait_status(c, "connected", 60)
    assert of(ring(i.request), "tls") == [("tls/result", {"code": None, "profile": 0, "ok": True, "verify": "no-anchor"})]


@pytest.mark.timescale(10)
def test_a_session_the_device_ends_itself_says_left(nodes, tmp_path, brokers):  # noqa: F811
    brokers("evl", "127.0.0.2")
    n, c, i = broker_node(nodes, tmp_path, "evl", static(0, "127.0.0.2", PLAIN, 50))
    wait_status(c, "connected")
    assert c.cli("set mqtt.enabled off").startswith(">")
    drop = wait_for(lambda: [e for e in of(ring(i.request), "mqtt") if e[0] == "mqtt/drop"], "the end of the session")
    assert drop == [("mqtt/drop", {"code": None, "profile": 0, "name": "left"})], drop


@pytest.mark.timescale(10)
def test_the_lookup_of_a_brokers_name_is_listed_between_the_connect_and_the_session(nodes, tmp_path, brokers):  # noqa: F811
    brokers("evd", "127.0.0.2")
    n, c, i = broker_node(nodes, tmp_path, "evd", static(0, "broker.test", PLAIN, 50))
    got = wait_for(lambda: (lambda e: e if len(e) >= 3 else None)(of(ring(i.request), "mqtt", "dns")), "a failed lookup", 30)
    assert got[1][1].pop("ms") >= 0 and got[2][1].pop("ms") >= 0
    code = got[1][1].pop("code")
    assert isinstance(code, int) and code != 0, "the resolver's own code: %s" % code
    assert got[:3] == [("mqtt/connect", {"profile": 0, "port": PLAIN, "tls": False, "host": "broker.test"}),
                       ("dns/result", {"ok": False, "host": "broker.test"}),
                       ("mqtt/session", {"code": None, "profile": 0, "ok": False, "name": "dns"})], got
    MqttEnv(str(tmp_path / "evd.mqtt")).host("broker.test", "127.0.0.2")
    wait_status(c, "connected", 60)
    last = of(ring(i.request), "dns")[-1]
    assert last[1].pop("ms") >= 0
    assert last == ("dns/result", {"code": None, "ok": True, "host": "broker.test"}), last


@pytest.mark.timescale(10)
def test_an_address_needs_no_lookup(nodes, tmp_path, brokers):  # noqa: F811
    brokers("eva", "127.0.0.2")
    n, c, i = broker_node(nodes, tmp_path, "eva", static(0, "127.0.0.2", PLAIN, 50))
    wait_status(c, "connected")
    assert of(ring(i.request), "dns") == []


@pytest.mark.timescale(10)
def test_a_lookup_whose_attempt_was_given_up_is_still_listed(nodes, tmp_path):
    env = MqttEnv(str(tmp_path / "evg.mqtt"))
    n, c, i = broker_node(nodes, tmp_path, "evg", static(0, "broker.test", PLAIN, 50))
    env.pause("dns")
    env.host("broker.test", "127.0.0.2")
    wait_for(lambda: "SIMMQTT paused dns" in node_log(n), "the job to stop after its lookup", 60)
    before = len(of(ring(i.request), "dns"))   # any that failed before the name was there
    assert c.cli("set mqtt.enabled off").startswith(">")
    env.release()
    got = wait_for(lambda: of(ring(i.request), "dns")[before:], "the lookup of the attempt given up")
    assert got[0][1].pop("ms") >= 0
    assert got == [("dns/result", {"code": None, "ok": True, "host": "broker.test"})], got


@pytest.mark.timescale(100)
def test_a_browse_is_listed_when_it_finds_something_else_than_the_last_one(nodes, tmp_path):
    env = MqttEnv(str(tmp_path / "evb.mqtt"))
    n, c, i = broker_node(nodes, tmp_path, "evb", discovery(0, "alpha", "00" * 32, 50))
    nothing = ("mdns/browse", {"found": 0, "cand": 0, "site": 0, "addr": 0, "plain": 0})
    wait_for(lambda: node_log(n).count("SIMMQTT browse\n") >= 4, "four browses", 30)
    assert of(ring(i.request), "mdns") == [nothing], "the same nothing again is not written again"
    env.advertise("beta", "127.0.0.5", PLAIN)
    env.advertise("alpha", "127.0.0.6", PLAIN, secure=False)
    got = wait_for(lambda: of(ring(i.request), "mdns")[1:], "the browse that heard two brokers", 30)
    assert got == [("mdns/browse", {"found": 2, "cand": 0, "site": 1, "addr": 0, "plain": 1})], got
    env.withdraw("beta", "127.0.0.5", PLAIN)
    env.withdraw("alpha", "127.0.0.6", PLAIN, secure=False)
    assert wait_for(lambda: of(ring(i.request), "mdns")[2:], "the browse that heard none again", 30) == [nothing]


@pytest.mark.timescale(10)
def test_a_signed_subscriber_sees_a_refused_login_and_a_failed_download_and_no_secret(nodes, tmp_path, brokers):  # noqa: F811
    brokers("evs", "127.0.0.2", users={"user-not-to-be-seen": "right-broker-password"})
    query = "sig=signature-not-to-be-seen&token=token-not-to-be-seen"
    server = Server()
    server.paths["/i.bin?" + query] = (404, b"gone", True)
    try:
        n, c, i = broker_node(nodes, tmp_path, "evs", static(0, "broker.test", PLAIN, 50, user="user-not-to-be-seen",
                                                             pwd="wrong-broker-password"))
        MqttEnv(str(tmp_path / "evs.mqtt")).host("broker.test", "127.0.0.2")
        c.close()
        d = UDev(n)
        r = offer_url(d, stage(d, image(9000)), "http://127.0.0.1:%d/i.bin?%s" % (server.port, query), rid="ev-url")
        assert r["status"] == "ok", r
        job = wait_state(d, r["result"]["job"], ("failed",))
        assert job["state"] == "failed" and job["result"]["error"] == "download-status", job
        d.c.close()
        d = Dev(n)
        assert d.provision()["status"] == "ok"
        r = d.send(wrap(d.node_key, "sub.start", {"stream": "debug", "lifetime_s": 600}, job=10, nonce=d.nonce()))
        assert r["status"] == "ok", r

        def refused(e):
            return e["sub"] == "mqtt" and e["ev"] == "session" and e.get("name") == "auth"
        seen = [check(e) for e in debug_events(d.i, 30.0, until=refused)]
        if not any(e["ev"] == "failed" for e in seen):   # both are in the history; which comes last varies
            seen += [check(e) for e in debug_events(d.i, 30.0, until=lambda e: e["ev"] == "failed")]
        assert any(refused(e) and e["code"] == 5 for e in seen), seen
        assert ("update/failed", {"job": "ev-url", "why": "download-status"}) in of(seen, "update"), seen
        assert of(seen, "dns"), seen
        seen += [check(e) for e in debug_events(d.i, 1.0)]   # the rest of the history: a full queue answers busy
        r = d.send(wrap(d.node_key, "debug.list", {"from": 0}, job=11, nonce=d.nonce()))
        assert r["status"] == "ok", r
        text = json.dumps(seen) + json.dumps(r)
        for secret in ("not-to-be-seen", "broker-password", "i.bin", "mecon-"):   # mecon-<node id>: the client id
            assert secret not in text, (secret, text)
    finally:
        server.close()


# ------------------------------------------------------------------ an update job

def test_an_update_job_is_told_step_by_step_and_the_image_that_boots_says_applied(nodes):
    img = image()
    n, d = start(nodes, "evi", 86)
    r = d.i.request("sub.start", {"stream": "debug", "lifetime_s": 120})
    assert r["status"] == "ok", r
    r = offer(d, stage(d, img), rid="ev-job")
    assert r["status"] == "ok", r
    token = r["result"]["transfer_token"]
    push(d, "ev-job", token, img)
    seen = [check(e) for e in debug_events(d.i, 10.0, until=lambda x: x["ev"] == "verified")]
    assert of(seen, "update") == [("update/" + s, {"job": "ev-job"}) for s in ("received", "downloading", "verified")], seen
    assert token not in json.dumps(seen)
    assert n.wait_exit(15) == 75
    declare(n, NEW)
    n.start()
    d = UDev(n)
    assert of(ring(d.i.request), "update") == [("update/applied", {"job": "ev-job"})]


def test_an_update_that_fails_says_why(nodes):
    img = image(5000)
    n, d = start(nodes, "evf", 87)
    text = d.manifest(version=NEW, image={"size": len(img), "sha256": hashlib.sha256(b"other").hexdigest()})
    assert d.stage(text)["status"] == "ok"
    r = offer(d, hashlib.sha256(text.encode()).hexdigest(), rid="ev-bad")
    push(d, "ev-bad", r["result"]["transfer_token"], img)
    wait_for(lambda: job_get(d, "ev-bad")["state"] == "failed", "the job to fail")
    assert of(ring(d.i.request), "update") == [
        ("update/received", {"job": "ev-bad"}), ("update/downloading", {"job": "ev-bad"}),
        ("update/failed", {"job": "ev-bad", "why": "digest-mismatch"})]


def test_an_image_the_bootloader_rolled_back_is_a_failed_update(nodes):
    img = image()
    n, d = start(nodes, "evr", 88)
    r = offer(d, stage(d, img), within_s=30, rid="ev-back")
    push(d, "ev-back", r["result"]["transfer_token"], img)
    assert n.wait_exit(15) == 75
    declare(n, NEW)
    n.start()
    d = UDev(n)
    assert of(ring(d.i.request), "update") == [("update/applied", {"job": "ev-back"})]
    n.stop()
    declare(n, OLD)   # a reset before the image was marked valid: the previous one boots
    n.start()
    d = UDev(n)
    assert of(ring(d.i.request), "update") == [("update/failed", {"job": "ev-back", "why": "rolled-back"})]
