"""Channel-mode replies at a slow radio setting (#81): a manager's request on the management channel is a flood, and so is every
reply frame; the repeaters in range send each frame again after a random delay of up to 5 airtimes x txdelay. At SF10/BW125 a full
frame is ~1.7 s on the air, so those copies run past LORA_FRAME_GAP_MS and close to LORA_CH_SETTLE_MS, and a reply frame can meet
a repeater's copy of the one before it (or the first frame a late copy of the request) at the manager's radio."""
import time

import pytest

import test_lora_management as tlm
from test_deployment_authority import wrap
from test_lora_management import CH, on_channel, target

SLOW = "869.525,125,10,5"   # `set radio freq,bw,sf,cr`: the 10% band, BW 125 kHz, SF10, CR 4/5 (the private bench's setting)
N = 10
CLEAR_US = 12e6             # quiet air before a request, in broker time: past the ~8 s a reply's repeats last
WAIT_S = 90.0               # wall seconds a request waits for its reply (about 15 s on an idle host)
BUDGET_S = 1800.0           # wall seconds for the whole run (about 140 on an idle host): a wedged run fails inside the job limit
TRIES = 3                   # a request that never reached the target is sent again, as a manager does on a timeout


@pytest.mark.lockstep()
def test_every_channel_reply_arrives_whole_at_sf10_with_repeaters_in_range(ether, nodes, monkeypatch):
    # The helpers of test_lora_management set each node's radio from its module-level FAST: here that is the slow setting, for the
    # manager, the target and both repeaters. The tx delay stays at its default (0.5).
    monkeypatch.setattr(tlm, "FAST", SLOW)
    d, m = on_channel(nodes, ether, "repeater", "cl")
    for i in range(2):
        target(nodes, ether, "repeater", "clr%d" % i, seed=55 + i)
    names = ["mgrcl", "cl", "clr0", "clr1"]   # every node in range of every other
    for i, a in enumerate(names):
        for b in names[i + 1:]:
            ether.set_link(a, b)
    whole, missing, lost, sizes = 0, [], [], set()
    t0 = time.monotonic()
    for k in range(N):
        for attempt in range(TRIES):
            assert time.monotonic() - t0 < BUDGET_S, "over the wall budget at request %d try %d: the simulator is stuck" % (k, attempt)
            assert ether.wait_until_us(ether.now_us() + CLEAR_US, timeout=120.0)
            since = len(ether.tx_log)
            # the event subscription lasts lifetime_s of node time: renew it for each request
            assert m.i.request("sub.start", {"stream": "rf", "lifetime_s": 300})["status"] == "ok"
            r = m.send(d.node_key, wrap(d.node_key, "status.get", job=None, rid="cl%d" % k), slot=CH, timeout=WAIT_S)
            st = m.i.request("status.get")
            rf = st.get("result", {}).get("rf") or {"status": st}
            print("request", k, "try", attempt, "reply", "whole" if r else "NONE",
                  {x: rf.get(x) for x in ("replies", "completed", "incomplete")}, "last_incomplete", rf.get("last_incomplete"))
            # the target's own frames on the air for this request, and whether the manager's radio took each: tells a request
            # that never reached the target (no frames) from reply frames lost on the way back
            mine = [t for t in ether.tx_log[since:] if t.src == "cl"]
            print("   target sent %d frame(s) (lengths %s), the manager received %s" % (
                len(mine), [t.length for t in mine], ["mgrcl" in t.delivered_to for t in mine]))
            if mine or (r is not None and r.get("id") == "cl%d" % k):
                break
            lost.append((k, attempt))   # the request never arrived whole, so no reply went: sent again (Issue #136)
        # the reply to this request, whole: what it answers does not matter here, only that every frame of it arrived
        if r is not None and r.get("id") == "cl%d" % k:
            whole += 1
            sizes.add(len(r.raw))
        else:
            missing.append(k)   # a reply went out and did not arrive whole, or the request never got through in TRIES
    print("target lora", d.i.request("status.get")["result"].get("lora"), "reply bytes", sorted(sizes))
    print("manager heard (frame idx, time) of the last reply", m.i.request("lora.trace")["result"]["heard"][:12])
    # Without the channel waits none of the ten arrives whole. With them, but with stock's fixed 4 s limit on a busy
    # channel, a repeater still forced a late copy of the request onto the target's first reply frame (one in ten): at SF10
    # the limit scales with the airtime of the longest packet (Dispatcher::getCADFailMaxDuration).
    assert not missing, "%d of %d channel replies whole; no whole reply for requests %s (lost and sent again: %s)" % (
        whole, N, missing, lost)
