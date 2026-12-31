"""UPDATES.md sections 5 and 6 on the server roles: a signed offer over the console with the image pushed in console lines, and
a signed offer over the broker that has the server fetch the image by HTTPS. test_update_broker_push.py has the push over
the broker, test_update_dfu.py the bootloader's serial DFU."""
import hashlib

import pytest
from test_companion_mqtt import brokers, _tools  # noqa: F401  (fixtures)
from test_deployment_authority import wrap
from test_deployment_authority_server import boot as console_boot
from test_server_mqtt import dev_of, tls_broker
from test_update_broker_push import server, signed_manifest
from test_update_download import Server
from test_update_install import NEW, OLD, declare, image, push

pytestmark = pytest.mark.timescale(10)


def attested(s, img):
    assert s.n.wait_exit(30) == 75, "activating the image reboots the device"
    declare(s.n, NEW)
    s.n.start()
    s.attach()
    up = s.i.request("hello")["result"]["update"]
    assert (up["version"], up["sha256"]) == (NEW, hashlib.sha256(img).hexdigest()), up


@pytest.mark.parametrize("kind", ["repeater", "room_server"])
def test_a_signed_offer_over_the_console_installs(nodes, kind):
    s = console_boot(nodes, kind, "uc" + kind[:2])
    declare(s.n, OLD)
    s.reboot()
    assert s.provision()["status"] == "ok"
    img = image(5000, b"console")
    text, sig = signed_manifest(s, img)
    assert s.i.request("update.manifest", {"manifest": text, "manifest_sig": sig})["status"] == "ok"
    args = {"manifest_sha256": hashlib.sha256(text.encode()).hexdigest(), "source": {"push": True}, "confirm": {"within_s": 300}}
    r = s.i.request("update.offer", args)
    assert (r["status"], r.get("error")) == ("refused", "unauthenticated"), r
    r = s.send(wrap(s.node_key, "update.offer", args, job=1))
    assert r["status"] == "ok", r
    push(s, r["result"]["job"], r["result"]["transfer_token"], img)
    attested(s, img)


@pytest.mark.parametrize("kind", ["repeater_wifi", "room_server_wifi"])
def test_a_signed_offer_over_the_broker_has_the_server_fetch_the_image(nodes, tmp_path, brokers, kind):  # noqa: F811
    b = tls_broker(brokers)
    s = server(nodes, tmp_path, b, kind, "ud" + kind[:2])
    dev = dev_of(s)
    assert s.provision()["status"] == "ok"
    img = image(20000, b"download")
    text, sig = signed_manifest(s, img)
    web = Server(tls=True)
    web.paths["/new.bin"] = (200, img, True)
    try:
        r = b.iface_request(dev, {"v": 1, "id": "m", "op": "update.manifest", "args": {"manifest": text, "manifest_sig": sig}})
        assert r["status"] == "ok", r
        args = {"manifest_sha256": hashlib.sha256(text.encode()).hexdigest(), "confirm": {"within_s": 300},
                "source": {"url": "https://127.0.0.1:%d/new.bin" % web.port}}
        r = b.iface_request(dev, wrap(s.node_key, "update.offer", args, job=1))
        assert r["status"] == "ok", r
        attested(s, img)
    finally:
        web.close()
