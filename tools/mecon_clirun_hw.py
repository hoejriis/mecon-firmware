#!/usr/bin/env python3
"""cli.run on a real Companion over its USB frames (docs/contract/OPERATIONS.md, "A console line, signed"), with the public
test keys.

    python3 tools/mecon_clirun_hw.py /dev/ttyUSB0

The board must start with no Deployment record. It is provisioned with the test Deployment, then:
- an unsigned cli.run is refused before and after provisioning;
- a signed line sets the name and the airtime factor, and `get` reads each back;
- an unknown line is reported as one;
- the secret class, a destructive line and a reboot are refused, and the board still answers;
- a line longer than the console takes is invalid;
- a replayed line and an older job run nothing;
- the cli.run record (its last 4 lines) names the refusals and holds no secret argument.

The name and airtime factor are put back by signed lines, and a signed deployment.reset unenrols the board, which ends with
no record. Test keys only (test/fixtures/deployment_authority_public_v1.json); never use on a real fleet.
"""
import base64
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "sim"))
import ed25519_ref        # noqa: E402  (pure Python RFC 8032; checked against the vectors by the sim suite)
import mecon_iface        # noqa: E402
from mecon_iface_hw import serial_transport   # noqa: E402

V = json.load(open(os.path.join(ROOT, "test", "fixtures", "deployment_authority_public_v1.json")))
DEP = V["deployment_id"]
INST_A = V["instance_ids"]["a"]
SEED_A = bytes.fromhex(V["keys"]["instance a"]["seed_hex"])
SET1 = V["authority_set_rev1"]
SECRET_ARG = "ab" * 64   # a made-up key: refused, and never echoed or recorded

results = []


def check(name, ok, detail=""):
    results.append(ok)
    print("%s %s %s" % ("PASS" if ok else "FAIL", name, detail if not ok else ""))


def wrap(node_key, op, args, job):
    body = {"v": 1, "id": "hw-%s-%s" % (job, op), "op": op, "args": args, "issuer": INST_A, "deployment_id": DEP,
            "authority_revision": 1, "issued_at": 1790001100, "target_public_key": node_key, "job_id": job}
    text = json.dumps(body, separators=(",", ":"))
    sig = ed25519_ref.sign(SEED_A, b"MECON-DEVMSG-v1\x00iface\x00" + text.encode())
    return {"mecon_auth": 1, "issuer": INST_A, "sig": base64.b64encode(sig).decode(), "body": text}


def connect(port):
    send, read, close = serial_transport(port)
    end = time.time() + 90
    while time.time() < end:
        send(bytes([1, 3]) + bytes(6) + b"hwtest")
        f = read(2.0)
        while f is not None and f[:1] != b"\x05":
            f = read(0.5)
        if f is not None:
            return mecon_iface.IfaceClient(send, read), close
    sys.exit("the board never answered CMD_APP_START")


def send(i, w):
    i.send_raw(json.dumps(w, separators=(",", ":")).encode())
    return i.wait_result(json.loads(w["body"])["id"], 10)


def capabilities(i):
    caps, cursor = [], None
    for _ in range(10):
        r = i.request("hello", {"cursor": cursor} if cursor is not None else None)["result"]
        caps += r.get("capabilities", [])
        cursor = r.get("next")
        if cursor is None:
            return caps
    return caps


def main():
    port = sys.argv[1]
    i, close = connect(port)
    hello = i.request("hello")["result"]
    nk = hello["node_key"]
    st = i.request("status.get")["result"]
    if "deployment" in st:
        close()
        sys.exit("the board holds a Deployment record: this check needs a board with none, and does not remove one")
    check("cli.run is in hello's capabilities", "cli.run" in capabilities(i))

    r = i.request("cli.run", {"line": "set name Unsigned"})
    check("unsigned cli.run refused before provisioning", r.get("error") == "signature-required", r)

    r = i.request("deployment.provision", {"deployment": {
        "contract_version": 1, "deployment_id": DEP, "deployment_name": "HW test", "node_public_key": nk,
        "provision_revision": 1, "dak": V["keys"]["dak epoch 1"]["public_key"], "authority_epoch": 1,
        "authority_set": SET1["authority_set"], "authority_set_sig": SET1["sig"]}})
    check("unsigned first provisioning over USB", r["status"] == "ok", r)

    job = [0]

    def run(line):
        job[0] += 1
        return send(i, wrap(nk, "cli.run", {"line": line}, job[0]))

    def reply(line):
        r = run(line)
        return r.get("result", {}).get("reply") if r.get("status") == "ok" else None

    r = i.request("cli.run", {"line": "set name Unsigned"})
    check("unsigned cli.run refused once enrolled", r.get("error") == "unauthenticated", r)

    old_name, old_af = reply("get name"), reply("get af")
    check("signed get name and get af read", bool(old_name) and bool(old_af), (old_name, old_af))

    r = run("set name ViaCliRun")
    res = r.get("result", {})
    check("signed set name ran as a write", r["status"] == "ok" and res.get("status") == "ran"
          and res.get("class") == "write", r)
    check("get name reads it back", reply("get name") == "> ViaCliRun")
    check("config.get sees the same name", i.request("config.get", {"keys": ["name"]})
          .get("result", {}).get("values", {}).get("name") == "ViaCliRun")
    r = run("set af 9")
    check("signed set af ran", (r.get("result", {}).get("reply") or "").startswith("OK"), r)
    check("get af reads it back", reply("get af") == "> 9.0")

    r = run("frobnicate now")
    check("an unknown line is reported", r.get("result", {}).get("status") == "unknown-command", r)

    r = run("get prv.key")
    check("get prv.key refused as secret-class", r.get("error") == "secret-class" and "result" not in r, r)
    r = run("set prv.key " + SECRET_ARG)
    check("set prv.key refused as secret-class", r.get("error") == "secret-class", r)
    check("the refusal does not echo the argument", SECRET_ARG not in json.dumps(r))
    a = i.request("audit.list", {"kind": "cli.run"})   # the record keeps the last 4 lines
    lines = a.get("result", {}).get("lines", [])
    check("the cli.run record lists the last lines", a.get("status") == "ok" and len(lines) == 4, a)
    check("the record holds no secret argument", SECRET_ARG not in json.dumps(a))
    check("the record names both secret-class refusals",
          len([x for x in lines if x.get("outcome") == "secret-class"]) == 2, lines)
    r = run("poweroff")
    check("poweroff refused as not-permitted", r.get("error") == "not-permitted", r)
    r = run("reboot")
    check("reboot refused (device.reboot does that)", r.get("error") == "reboots", r)
    check("the board still answers", i.request("hello")["status"] == "ok")
    r = run("set name " + "x" * 160)
    check("an overlong line is invalid", r.get("status") == "invalid", r)

    job[0] += 1
    w = wrap(nk, "cli.run", {"line": "set name First"}, job[0])
    check("a signed line runs", send(i, w).get("status") == "ok")
    check("a newer line runs", run("set name Second").get("status") == "ok")
    again = send(i, w)
    check("the same signed bytes are refused as replay", again.get("error") == "replay", again)
    old = send(i, wrap(nk, "cli.run", {"line": "set name Older"}, 1))
    check("an older job is refused as replay", old.get("error") == "replay", old)
    check("neither ran", reply("get name") == "> Second")

    if old_name:
        check("the name is put back", run("set name " + old_name[2:]).get("status") == "ok"
              and reply("get name") == old_name)
    if old_af:
        check("the airtime factor is put back", run("set af " + old_af[2:]).get("status") == "ok"
              and reply("get af") == old_af)

    job[0] += 1
    rs = send(i, wrap(nk, "deployment.reset", {}, job[0]))
    check("signed deployment.reset over USB", rs["status"] == "ok", rs)
    check("no record afterwards", "deployment" not in i.request("status.get")["result"])
    close()
    print("%d of %d passed" % (sum(results), len(results)))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
