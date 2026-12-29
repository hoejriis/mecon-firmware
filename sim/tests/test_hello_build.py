"""hello says which build runs and on which board (docs/contract/DEVICE_INTERFACE.md section 4): the commit, the SHA-256 of
the application in flash and, over the cable only, the board's hardware address. The simulator's image is its own program
file until an update installs one. The three are on the last page of the capability list, so that they push no capability off the
first."""
import hashlib
import json
import re

import pytest
from sim import harness
from test_server_mqtt import boot as mqtt_console, brokers, dev_of, tls_broker, up, verified  # noqa: F401  (brokers is a fixture)
from test_deployment_authority import boot as companion_boot
from test_deployment_authority_server import boot as console_boot
from test_device_interface import broker, mecon_schema, mqtt_boot  # noqa: F401  (broker is a fixture)
from test_device_interface import start as companion
from test_device_interface_server import start as console
from test_lora_management import enrolled, wrap
from test_update_dfu import dfu_board
from test_update_install import image, install

MAC = "02:4d:45:43:4f:4e"   # the simulated board's (src/helpers/iface/HelloBuild.h)


def file_sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def names_its_commit(h):
    """Twelve characters, and the commit the version's own -g suffix names. Not compared with the checkout's HEAD: the
    programs may have been built before the last commit."""
    built = re.search(r"g([0-9a-f]{7,})", h["firmware"])
    return bool(re.fullmatch(r"[0-9a-f]{12}", h["commit"])) and (not built or h["commit"].startswith(built.group(1)[:12]))


def pages(ask, **args):
    """Every page of a hello. `ask(args)` sends one request and returns its answer."""
    got, cursor = [], None
    while True:
        r = ask(dict(args) if cursor is None else dict(args, cursor=cursor))
        assert r and r["status"] == "ok", r
        h = r["result"]
        assert not mecon_schema.check(h, mecon_schema.load("hello.result.json")), h
        got.append(h)
        if "next" not in h:
            return got
        assert h["next"] > (cursor or 0), "the pages move on: %s" % h
        assert not {"commit", "image_sha256", "mac"} & set(h), "only the last page has them: %s" % h
        cursor = h["next"]


def last(i):
    return pages(lambda args: i.request("hello", args))[-1]


def last_over(b, dev):
    n = iter(range(20))
    return pages(lambda args: b.iface_request(dev, {"v": 1, "id": "hb%d" % next(n), "op": "hello", "args": args}))[-1]


@pytest.mark.parametrize("kind", ["companion_standalone", "repeater", "room_server"])
def test_hello_names_the_commit_the_running_image_and_the_board(nodes, kind):
    n, (_, i) = companion(nodes, "hb") if kind == "companion_standalone" else console(nodes, kind, "hb")
    h = last(i)
    assert names_its_commit(h), h
    assert h["image_sha256"] == file_sha(harness.BIN[kind]), "the simulator's own image file"
    assert h["mac"] == MAC, h


def test_the_image_hash_follows_an_update_and_equals_the_manifests(nodes):
    img = image()
    n, d, job = install(nodes, "hbu", 171, img)
    h = last(d.i)
    assert h["image_sha256"] == hashlib.sha256(img).hexdigest(), h
    assert h["image_sha256"] == h["update"]["sha256"], "the attestation names the same image"


def test_a_board_whose_bootloader_installs_reports_its_application_but_attests_no_hash(nodes):
    # The manifest there names the package, so the application's hash must never pass for it.
    n, d = dfu_board(nodes, "hbd", 172)
    h = last(d.i)
    assert h["image_sha256"] == file_sha(harness.BIN["companion_standalone"])
    assert d.i.request("update.status")["result"]["running"]["sha256"] is None


def test_a_broker_gets_the_build_but_not_the_boards_address(nodes, tmp_path, broker):
    b = broker()
    n, c, i, dev = mqtt_boot(nodes, tmp_path, "hbm", b)
    assert last(i)["mac"] == MAC, "the same device, asked over its cable"
    h = last_over(b, dev)
    assert names_its_commit(h) and h["image_sha256"] == file_sha(harness.BIN["companion_standalone"]), h
    assert "mac" not in h, h


def test_a_repeaters_broker_gets_the_build_but_not_the_boards_address(nodes, tmp_path, brokers):  # noqa: F811
    b = tls_broker(brokers)
    s = mqtt_console(nodes, tmp_path, "repeater_wifi", "hbr", verified(b))
    up(s)
    dev = dev_of(s)
    h = last_over(b, dev)
    assert names_its_commit(h) and h["image_sha256"] == file_sha(harness.BIN["repeater_wifi"]), h
    assert "mac" not in h, h


@pytest.mark.parametrize("kind", ["companion_standalone", "repeater"])
def test_hello_over_lora_leaves_all_three_out(ether, nodes, kind):
    d, m = enrolled(nodes, ether, kind, "hbl")
    n = iter(range(20))
    h = pages(lambda args: m.send(d.node_key, wrap(d.node_key, "hello", args, job=None, rid="hb%d" % next(n))))[-1]
    assert not {"commit", "image_sha256", "mac"} & set(h), h


@pytest.mark.parametrize("kind", ["companion_standalone", "repeater", "repeater_wifi", "room_server_wifi"])
def test_the_build_never_takes_a_page_past_the_result_limit(nodes, kind):
    d = companion_boot(nodes, "hbp") if kind == "companion_standalone" else console_boot(nodes, kind, "hbp")
    full = None
    for enrolled_ in (False, True):
        if enrolled_:
            assert d.provision()["status"] == "ok"
        for args in ({}, {"nonce": "n" * 32}):
            got = pages(lambda a: d.i.request("hello", a), **args)
            caps = [c for h in got for c in h["capabilities"]]
            full = full or caps
            assert caps == full and len(set(caps)) == len(caps), "every page together is the list, each name once"
            assert names_its_commit(got[-1]) and got[-1]["mac"] == MAC and len(got[-1]["image_sha256"]) == 64, got[-1]
            room = (1350 if kind == "companion_standalone" else 1150) if enrolled_ else 1500
            # From every place in the list, so that some last page ends right below the budget whatever the version's length is.
            for at in range(len(full)):
                r = d.i.request("hello", dict(args, cursor=at) if at else args)
                assert r["status"] == "ok", (at, r)
                # the budget holds up to the page's own tail: next, and the console's limits
                h = {k: v for k, v in r["result"].items() if k not in ("next", "limits")}
                assert len(json.dumps(h, separators=(",", ":"))) <= room + 2, (at, h)
