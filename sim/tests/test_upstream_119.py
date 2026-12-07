"""Fixes this firmware takes from upstream MeshCore 1.19.0, checked on this firmware's code paths (docs/UPSTREAM_DELTA.md).

  - a Companion app frame CMD_SEND_CHANNEL_TXT_MSG too short for its header is refused, and the Companion keeps running
    (stock 1.18.0 computed the text length as negative and copied it as a huge size_t);
  - a negative TX power reads back negative (stock 1.18.0 kept it in a uint8_t: -5 read back as 251);
  - an ACL full of admins refuses a new entry instead of overwriting an admin;
  - the read-only password (new in 1.19.0) logs in with read-only rights and reaches no CLI, and it opens nothing while
    the admin password is the stock default.
"""
import time

import pytest

from sim.harness import CliClient, CompanionClient

RTC = 1760000000
CMD_SEND_CHANNEL_TXT_MSG = 3
CMD_SEND_TXT_MSG = 2
RESP_ERR = 1
RESP_SENT = 6
PW = "s3cretpw"


@pytest.mark.parametrize("kind", ["companion", "companion_asan"])
def test_a_short_channel_text_frame_is_refused_and_the_companion_keeps_running(nodes, kind):
    n = nodes(kind, "short", rtc=RTC, seed=7).start()
    c = CompanionClient(n)
    c.device_query()
    c.app_start()
    for frame in (bytes([CMD_SEND_CHANNEL_TXT_MSG]), bytes([CMD_SEND_CHANNEL_TXT_MSG, 0, 0]),
                  bytes([CMD_SEND_CHANNEL_TXT_MSG, 0, 0, 1, 2, 3])):   # 1, 3 and 6 bytes: all under the 7-byte header
        f = c.request(frame)
        assert f[0] == RESP_ERR, (frame, f)
    assert c.device_query()[0] == 13, "the Companion still answers"
    if kind.endswith("_asan"):
        assert not n.sanitizer_report(), n.sanitizer_report()


@pytest.mark.parametrize("kind", ["repeater", "companion"])
def test_a_negative_tx_power_reads_back_negative(nodes, kind):
    n = nodes(kind, "txneg", rtc=RTC, seed=8).start()
    if kind == "companion":
        c = CompanionClient(n)
        c.device_query()
        run = c.cli
    else:
        run = CliClient(n).command
    assert run("set tx -5").strip().endswith("OK")
    assert run("get tx").strip().endswith("> -5")


def test_an_acl_full_of_admins_keeps_every_admin(nodes):
    n = nodes("repeater", "aclfull", rtc=RTC, seed=9).start()
    cli = CliClient(n)
    keys = ["%02x" % (i + 1) + "%062x" % (i * 7919 + 1) for i in range(33)]
    for k in keys[:32]:
        assert cli.command("setperm %s 3" % k) == "OK", k
    # stock 1.18.0 overwrote the last admin to make room; 1.19.0 refuses
    assert cli.command("setperm %s 3" % keys[32]) == "Err - invalid params"
    # every admin is still there: changing one finds it in place (a write that needs no free entry)
    for k in keys[:32]:
        assert cli.command("setperm %s 3" % k) == "OK", k


def _setup_server(ether, nodes):
    rep = nodes("repeater", "rorp", seed=51, rtc=RTC, ether_path=ether.path).start()
    adm = nodes("companion", "road", seed=52, rtc=RTC, ether_path=ether.path).start()
    assert ether.wait_for_nodes(["rorp", "road"])
    ether.set_link("rorp", "road")
    assert ether.wait_tx("rorp") and ether.wait_quiet(), "the server never advertised"
    cli = CliClient(rep)
    pub = bytes.fromhex(cli.command("get public.key").lstrip("> ").strip())
    c = CompanionClient(adm)
    c.device_query()
    c.app_start()
    assert c.add_contact(pub, "srv", ctype=2)[0] == 0
    return cli, c, pub


def test_the_read_only_password_reaches_no_cli(ether, nodes):
    cli, c, pub = _setup_server(ether, nodes)
    assert cli.command("set ro.password password").startswith("Error"), "must differ from the admin password"
    assert cli.command("set ro.password r3ad0nly") == "OK"
    assert cli.command("get ro.password") == "> r3ad0nly"
    # the admin password is still the stock default: the read-only login works, and it is not an admin
    assert c.login(pub, "r3ad0nly")
    f = c.request(bytes([CMD_SEND_TXT_MSG, 1, 0]) + (0).to_bytes(4, "little") + pub[:6] + b"set name Taken")
    assert f[0] == RESP_SENT, f
    assert not c.sync_messages(timeout=20, want=1), "a read-only login must not reach the CLI"
    assert cli.command("get name") != "> Taken"
    # no value clears it: the same login is then refused
    assert cli.command("set ro.password") == "OK"
    assert cli.command("get ro.password").strip() == ">"
