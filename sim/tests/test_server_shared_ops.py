"""Operations a Repeater and a Room server share with the Companion, answered `ok` on both servers with their result schema.
Their rules are tested in the operation's own file, on a Companion; here the server consoles run them (Issue #201)."""
import pytest
from test_deployment_authority_server import boot
from test_device_ops import shaped
from test_mgmt_channel_server import put
from test_server_mqtt import boot as wifi_boot, schema_keys
from test_update_install import image
from test_update_lora import manifest_for, parts_of
from test_updates import Dev

SERVERS = ["repeater_wifi", "room_server_wifi"]
pytestmark = pytest.mark.parametrize("kind", SERVERS)


def ok(d, op, args=None, timeout=10):
    r = d.i.request(op, args, timeout=timeout)
    assert r["status"] == "ok", (op, r)
    return shaped(op, r["result"])


def test_the_server_keeps_its_jobs(nodes, kind):
    d = boot(nodes, kind, "sj" + kind[:2])
    assert "tx" in schema_keys(d)
    tx = d.i.request("config.get", {"keys": ["tx"]})["result"]["values"]["tx"]
    change = {"set": {"tx": tx - 1}, "confirm": {"within_s": 60}}
    job = d.i.request("config.apply", change)["result"]["job"]
    assert ok(d, "job.cancel", {"job": job})["state"] == "reverted"
    ok(d, "job.ack", {"job": job})
    assert d.i.request("config.get", {"keys": ["tx"]})["result"]["values"]["tx"] == tx, "the cancelled change is undone"


def test_the_server_keeps_its_network_profiles(nodes, tmp_path, kind):
    d = wifi_boot(nodes, tmp_path, kind, "sn" + kind[:2], [])   # Wi-Fi profile 0 is the simulated access point; no broker
    for cmd in ("set wifi.profile 2 ssid lab", "set mqtt.profile 1 type static", "set mqtt.profile 1 host broker.test",
                "set mqtt.profile 1 tls on"):
        assert d.cli.command(cmd).startswith(">"), cmd
    fp = "ab" * 32
    assert ok(d, "mqtt.profile.anchor", {"profile": 1, "fingerprint": fp})["sha256"] == fp
    assert "anchor=unset" not in d.cli.command("get mqtt.profile 1")
    ok(d, "net.profile.clear", {"kind": "wifi", "profile": 2})
    assert "lab" not in d.cli.command("get wifi.profile 2")
    assert ok(d, "net.restart") == {"wifi": True, "mqtt": True}


def test_the_server_removes_its_management_channel(nodes, kind):
    d = boot(nodes, kind, "sc" + kind[:2])
    assert put(d, "ops", bytes(range(16)))["status"] == "ok"
    assert d.i.request("channel.get", {"slot": 0})["status"] == "ok"
    ok(d, "channel.remove", {"slot": 0})
    assert d.i.request("channel.get", {"slot": 0})["status"] != "ok", "the one slot is empty again"


def test_the_server_sets_a_password_and_audits_it(nodes, kind):
    d = boot(nodes, kind, "sp" + kind[:2])
    ok(d, "password.set", {"which": "admin", "password": "n3wpass"})
    assert "n3wpass" not in str(ok(d, "audit.list"))
    assert ok(d, "debug.list")["entries"]


def test_the_server_takes_a_manifest_in_parts(nodes, kind):
    d = boot(nodes, kind, "sm" + kind[:2])
    u = Dev.__new__(Dev)
    u.i, u.hello = d.i, d.i.request("hello")["result"]
    parts = parts_of(manifest_for(u, image(2000), variant="sim_" + kind))
    for p in parts:
        r = d.i.request("update.manifest.part", p)
        assert r["status"] == "ok", r
    assert ok(d, "update.status")["staged"][0]["sha256"] == parts[0]["sha256"]
