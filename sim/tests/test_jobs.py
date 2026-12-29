"""The job operations of the device interface (docs/contract/OPERATIONS.md section 3) on the Companion and the Repeater
and Room server console: job.get, job.list, job.ack, job.cancel and job.confirm, and the `jobs` member of the status
snapshot. Nothing in this build creates a job yet, so these check the empty table, the answers for an unknown job, the
reboot, and who may call what once a device is enrolled. The table itself is test/test_jobs and test/test_job_service.
Simulated boards."""
import os
import sys
import time

import pytest

sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import mecon_iface  # noqa: E402
import mecon_schema  # noqa: E402
from test_deployment_authority import boot as dep_boot, wrap  # noqa: E402
from test_device_interface import PIN, ble_boot, start as companion_start, client as companion_client  # noqa: E402
from test_device_interface_server import start as server_start, client as server_client  # noqa: E402

JOB_OPS = ["job.get", "job.list", "job.ack", "job.cancel", "job.confirm"]


def ok(answer, schema):
    assert answer["status"] == "ok", answer
    problems = mecon_schema.check(answer["result"], mecon_schema.load(schema))
    assert not problems, problems
    return answer["result"]


def all_capabilities(i):
    """hello's capability list, every page (DEVICE_INTERFACE.md: cursor in, next out)."""
    caps, cursor = [], None
    for _ in range(8):
        # every page, the first and each later one, passes the published hello schema
        r = ok(i.request("hello") if cursor is None else i.request("hello", {"cursor": cursor}), "hello.result.json")
        if cursor is None:
            assert "hello" in r["capabilities"], r["capabilities"]   # the first page lists hello itself
        caps += r["capabilities"]
        cursor = r.get("next")
        if cursor is None:
            return caps
    raise AssertionError("hello still had a next page after 8")


def check_empty(i):
    assert set(all_capabilities(i)) >= set(JOB_OPS)
    assert ok(i.request("status.get"), "status.get.result.json")["jobs"] == {"open": 0, "owed": 0}
    assert ok(i.request("job.list"), "job.list.result.json") == {"jobs": [], "open": 0, "owed": 0}
    for op in JOB_OPS[:1] + JOB_OPS[2:]:
        r = i.request(op, {"job": "nobody"})
        assert r["status"] == "invalid" and r["error"] == "unknown-job", (op, r)
        r = i.request(op, {})
        assert r["status"] == "invalid" and r["error"] == "bad-args", (op, r)


def test_the_companion_answers_an_empty_table_and_keeps_it_over_a_reboot(nodes):
    n, (c, i) = companion_start(nodes, "jobs")
    check_empty(i)
    n.stop()
    n.start()
    c, i = companion_client(n)
    check_empty(i)


@pytest.mark.parametrize("kind", ["repeater", "room_server"])
def test_the_console_answers_an_empty_table_and_keeps_it_over_a_reboot(nodes, kind):
    n, (cli, i) = server_start(nodes, kind, "jobs" + kind)
    check_empty(i)
    n.stop()
    n.start()
    cli, i = server_client(n)
    check_empty(i)


def test_once_enrolled_an_unsigned_caller_may_read_jobs_but_not_release_or_change_them(nodes):
    d = dep_boot(nodes, "jobauth")
    assert d.provision()["status"] == "ok"
    assert d.i.request("job.list")["status"] == "ok"
    assert d.i.request("job.get", {"job": "x"})["error"] == "unknown-job", "a read reaches the table"
    for op in ["job.ack", "job.cancel", "job.confirm"]:
        r = d.i.request(op, {"job": "x"})
        assert r["status"] == "refused" and r["error"] == "unauthenticated", (op, r)
    # signed: the reads are plain (no job id), the rest are jobs like any write
    r = d.send(wrap(d.node_key, "job.list", job=None))
    assert r["status"] == "ok" and r["result"]["open"] == 0, r
    r = d.send(wrap(d.node_key, "job.ack", {"job": "x"}, job=None))
    assert r["status"] == "refused" and r["error"] == "unauthenticated", "a release without a job id is not replay-safe"
    r = d.send(wrap(d.node_key, "job.ack", {"job": "x"}, job=1))
    assert r["status"] == "invalid" and r["error"] == "unknown-job", r


# ------------------------------------------------------------------ commit-or-revert (OPERATIONS.md section 3.4)

def ble(n):
    b = n.connect_ble(PIN)
    b.app_start()
    return b, mecon_iface.IfaceClient(b._send, b._read_frame)


def tx_of(i):
    return ok(i.request("config.get", {"keys": ["tx"]}), "config.get.result.json")["values"]["tx"]


@pytest.mark.timescale(10)
def test_a_paired_phone_must_ask_to_confirm_and_a_confirmed_change_stays(nodes):
    n = ble_boot(nodes, "cf", PIN)
    b, i = ble(n)
    before = tx_of(i)
    r = i.request("config.apply", {"set": {"tx": before - 1}})
    assert r["status"] == "invalid" and r["error"] == "confirm-required", r
    assert tx_of(i) == before, "nothing written"
    r = i.request("config.apply", {"set": {"tx": before - 1}, "confirm": {"within_s": 60}})
    assert r["status"] == "ok" and r["result"]["state"] == "awaiting-confirm", r
    job = r["result"]["job"]
    assert tx_of(i) == before - 1, "applied at once, tentatively"
    assert ok(i.request("status.get"), "status.get.result.json")["jobs"] == {"open": 1, "owed": 0}
    g = ok(i.request("job.get", {"job": job}), "job.get.result.json")
    assert g["state"] == "awaiting-confirm" and 0 < g["confirm_left_s"] <= 60, g
    r = i.request("job.confirm", {"job": job})
    assert r["status"] == "ok" and r["result"]["state"] == "confirmed", r
    assert tx_of(i) == before - 1
    assert ok(i.request("status.get"), "status.get.result.json")["jobs"] == {"open": 0, "owed": 1}


@pytest.mark.timescale(10)
def test_an_unconfirmed_change_reverts_at_its_deadline(nodes):
    n = ble_boot(nodes, "dl", PIN)
    b, i = ble(n)
    before = tx_of(i)
    r = i.request("config.apply", {"set": {"tx": before - 2}, "confirm": {"within_s": 30}})
    job = r["result"]["job"]
    deadline = time.time() + 30
    state = None
    while time.time() < deadline:   # 30 device seconds at timescale 10
        state = i.request("job.get", {"job": job})["result"]["state"]
        if state != "awaiting-confirm":
            break
        time.sleep(0.5)
    assert state == "reverted", state
    assert tx_of(i) == before


@pytest.mark.timescale(10)
def test_a_cancel_reverts_and_a_reboot_while_pending_reverts_at_boot(nodes):
    n = ble_boot(nodes, "cx", PIN)
    b, i = ble(n)
    before = tx_of(i)
    job = i.request("config.apply", {"set": {"tx": before - 3}, "confirm": {}})["result"]["job"]
    r = i.request("job.cancel", {"job": job})
    assert r["status"] == "ok" and r["result"]["state"] == "reverted", r
    assert tx_of(i) == before
    job = i.request("config.apply", {"set": {"tx": before - 4}, "confirm": {}})["result"]["job"]
    b.close()
    n.restart()   # the change took effect in the boot before: this is the second boot while it is pending
    b, i = ble(n)
    assert tx_of(i) == before, "reverted at boot, before anyone could use the device"
    g = ok(i.request("job.get", {"job": job}), "job.get.result.json")
    assert g["state"] == "reverted" and g["owed"] is True, g


def delays(i):
    keys = ["rxdelay", "txdelay", "direct.txdelay"]
    return ok(i.request("config.get", {"keys": keys}), "config.get.result.json")["values"]


@pytest.mark.timescale(10)
def test_a_revert_puts_back_a_decimal_as_the_device_printed_it(nodes):
    # 0.2 is stored as a float and read back as "0.1999999", nine characters. A revert must put that back too: on v3test a
    # group of three reverted two and left direct.txdelay changed, the job failed (2026-11-14).
    n = ble_boot(nodes, "rvd", PIN)
    b, i = ble(n)
    job = i.request("config.apply", {"set": {"rxdelay": "0", "txdelay": "0.5", "direct.txdelay": "0.2"},
                                     "confirm": {}})["result"]["job"]
    assert i.request("job.confirm", {"job": job})["result"]["state"] == "confirmed"
    before = delays(i)
    assert len(before["direct.txdelay"]) > 8, before   # the case that matters: longer than a request may send
    job = i.request("config.apply", {"set": {"rxdelay": "1", "txdelay": "0.7", "direct.txdelay": "0.7"},
                                     "confirm": {}})["result"]["job"]
    r = i.request("job.cancel", {"job": job})
    assert r["status"] == "ok" and r["result"]["state"] == "reverted", r
    after = delays(i)   # the CLI prints a float truncated, not rounded: a value read and set again can drop its last digit
    assert all(abs(float(after[k]) - float(before[k])) < 1e-6 for k in before), (before, after)


def test_a_signed_caller_on_the_cable_is_not_the_cable(nodes):
    d = dep_boot(nodes, "sgn")
    assert d.provision()["status"] == "ok"
    r = d.send(wrap(d.node_key, "config.apply", {"set": {"tx": 10}}, job=1))
    assert r["status"] == "invalid" and r["error"] == "confirm-required", r
    r = d.send(wrap(d.node_key, "config.apply", {"set": {"tx": 10}, "confirm": {}}, job=2))
    assert r["status"] == "ok" and r["result"]["state"] == "awaiting-confirm", r
    job = r["result"]["job"]
    assert job.startswith("#") and job.endswith(":2"), "a signed job is named by its issuer and job id"
    r = d.send(wrap(d.node_key, "job.confirm", {"job": job}, job=3))
    assert r["status"] == "ok" and r["result"]["state"] == "confirmed", r
    r = d.i.request("config.apply", {"set": {"tx": 11}})
    assert r["status"] == "refused" and r["error"] == "unauthenticated", "an enrolled device takes no unsigned write"


@pytest.mark.parametrize("kind", ["repeater", "room_server"])
def test_the_console_reverts_an_unconfirmed_tx_at_boot(nodes, kind):
    n, (cli, i) = server_start(nodes, kind, "cr" + kind)
    before = tx_of(i)
    r = i.request("config.apply", {"set": {"tx": before - 1}})
    assert r["status"] == "ok" and r["result"]["complete"] is True, "the console is the cable"
    r = i.request("config.apply", {"set": {"tx": before - 2}, "confirm": {}})
    assert r["status"] == "ok" and r["result"]["state"] == "awaiting-confirm", r
    job = r["result"]["job"]
    n.stop()
    n.start()
    cli, i = server_client(n)
    assert tx_of(i) == before - 1
    assert ok(i.request("job.get", {"job": job}), "job.get.result.json")["state"] == "reverted"


def job_events(i, timeout=10.0):
    """The job events client i has seen so far, waiting up to timeout for at least one more message."""
    end = time.time() + timeout
    while time.time() < end:
        m = i.read_message(timeout=0.5)
        if m is not None and m.get("ev") == "job":
            i.events.append(m)
        elif m is None and any(e.get("ev") == "job" for e in i.events):
            break
    got = [e for e in i.events if e.get("ev") == "job"]
    i.events = [e for e in i.events if e.get("ev") != "job"]
    return got


@pytest.mark.timescale(10)
def test_every_transport_that_may_read_hears_a_job_change(nodes):
    n = ble_boot(nodes, "je", PIN)
    usb = companion_client(n)[1]
    assert usb.request("hello")["status"] == "ok"   # the cable has spoken, so it may read
    b, i = ble(n)
    before = tx_of(i)
    job = i.request("config.apply", {"set": {"tx": before - 1}, "confirm": {}})["result"]["job"]
    i.request("job.confirm", {"job": job})
    for client in (i, usb):
        evs = job_events(client)
        states = [e["data"]["state"] for e in evs if e["data"]["job"] == job]
        assert states == ["accepted", "awaiting-confirm", "confirmed"], states
        assert all(e["data"]["op"] == "config.apply" for e in evs)
        seqs = [e["seq"] for e in evs]
        assert seqs == sorted(seqs) and len(set(seqs)) == len(seqs), seqs
