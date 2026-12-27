// Decision logic of the MQTT controller (src/helpers/mqtt/MqttCore.*), driven by a fake network that behaves like the
// platform layer does: a browse takes 200 ms and reports the responders the test defines, a connect ends at once in
// success or in the failure the test chose, and a session drops when the test says so. No real time, no platform.
#include <gtest/gtest.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "helpers/mqtt/MqttCore.h"

namespace {

const uint32_t A1 = 0x0A000001, A2 = 0x0A000002, A3 = 0x0A000003;

struct Resp { uint32_t addr; uint16_t port; bool secure; std::string site; };

struct Rig {
  MqttProfiles prof;
  MqttTiming t;
  MqttCore core;
  uint32_t now;
  std::vector<uint8_t> connects;      // profile of every Connect action, in order
  std::vector<uint32_t> cand_addrs;   // address of the candidate of every Connect to a discovery profile
  int browses = 0, disconnects = 0, probes = 0;
  bool echo = true;   // the broker returns every probe (#804)
  std::vector<Resp> responders;
  std::function<MqttFail(uint8_t, uint32_t)> outcome = [](uint8_t, uint32_t) { return MqttFail::None; };
  bool browse_running = false; uint32_t browse_end = 0, browse_start = 0;
  bool linked = true;

  explicit Rig(uint32_t start = 1000) : now(start) {}

  void stat(uint8_t i, const char* host, uint8_t prio, bool tls = true) {
    MqttProfile& q = prof.p[i];
    q.kind = MqttProfile::Static; strcpy(q.host, host); q.prio = prio; q.tls = tls ? 1 : 0;
  }
  void anchor(uint8_t i) { memset(prof.p[i].anchor, 'a', 64); prof.p[i].anchor[64] = 0; }   // a pinned fingerprint
  void disc(uint8_t i, const char* site, uint8_t prio) {
    MqttProfile& q = prof.p[i];
    q.kind = MqttProfile::Discovery; strcpy(q.site, site); q.prio = prio;
    memset(q.anchor, 'a', 64); q.anchor[64] = 0;
  }
  void start() { core.configure(&prof, t); core.setLink(now, linked); core.begin(now); core.setLink(now, linked); }
  uint8_t cur() { return core.current(); }
  int connectsTo(uint8_t p) { int n = 0; for (uint8_t c : connects) n += c == p; return n; }

  void act(MqttAction a) {
    switch (a.kind) {
      case MqttAction::Browse: browses++; browse_running = true; browse_start = now; browse_end = now + 200; break;
      case MqttAction::Connect: {
        connects.push_back(a.profile);
        uint32_t addr = 0;
        if (a.cand != MqttCore::NONE) { MqttCandidate c; ASSERT_TRUE(core.candidate(a.cand, c)); addr = c.addr; cand_addrs.push_back(addr); }
        MqttFail f = outcome(a.profile, addr);
        if (f == MqttFail::None) core.onConnected(now, true);
        else core.onConnectFailed(now, f);
        break;
      }
      case MqttAction::Disconnect: disconnects++; break;
      case MqttAction::Probe: probes++; if (echo) core.onProbeEcho(); break;
      default: break;
    }
  }
  void tick() {   // advance 100 ms
    now += 100;
    if (browse_running && (int32_t)(now - browse_end) >= 0) {
      browse_running = false;
      for (auto& r : responders) core.browseObserve(r.addr, r.port, r.secure, r.site.c_str());
      core.browseDone(now);
    }
    act(core.poll(now));
  }
  void run(uint32_t ms) { for (uint32_t e = now + ms; (int32_t)(now - e) < 0;) tick(); }
  void runUntilConnected(uint32_t max_ms = 30000) { for (uint32_t e = now + max_ms; core.state() != MqttState::Connected && (int32_t)(now - e) < 0;) tick(); }
};

}  // namespace

// ------------------------------------------------------------------ selection

TEST(MqttCore, TheHighestPriorityProfileWins) {
  Rig r;
  r.stat(0, "low", 10); r.stat(1, "high", 90); r.stat(2, "mid", 50);
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_EQ((std::vector<uint8_t>{1}), r.connects);   // no detour through the others
}

TEST(MqttCore, EqualPrioritiesGoToTheLowerProfileNumber) {
  Rig r;
  r.stat(0, "a", 50); r.stat(1, "b", 50); r.stat(2, "c", 50);
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(0, r.cur());
}

// ------------------------------------------------------------------ the Deployment's broker roles (#218)

static void tiers(Rig& r, std::vector<uint8_t> t) { r.core.setTiers(t.data(), (uint8_t)t.size()); }
const uint8_t LOCAL = 0, PRIMARY = 1, SECONDARY = 2, NOROLE = MqttCore::TIER_NONE;

TEST(MqttCore, TheRolesOrderTheBrokersBeforeAnyPriority) {
  Rig r;
  r.stat(0, "unroled", 90); r.stat(1, "primary", 10); r.stat(2, "secondary", 50); r.stat(3, "local", 5);
  tiers(r, {NOROLE, PRIMARY, SECONDARY, LOCAL});
  r.outcome = [](uint8_t p, uint32_t) { return p == 0 ? MqttFail::None : MqttFail::Tcp; };   // only the unroled one works
  r.start();
  r.runUntilConnected();
  EXPECT_EQ((std::vector<uint8_t>{3, 1, 2, 0}), r.connects) << "local, primary, secondary, then the profile with no role";
}

TEST(MqttCore, PriorityStillDecidesWithinARole) {
  Rig r;
  r.stat(0, "p-low", 20); r.stat(1, "p-high", 80);
  tiers(r, {PRIMARY, PRIMARY});
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
}

TEST(MqttCore, NoLocalPriorityLiftsAProfileAboveASignedRole) {
  Rig r;
  r.stat(0, "unroled", 255); r.stat(1, "secondary", 1);
  tiers(r, {NOROLE, SECONDARY});
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur()) << "the highest possible priority on a profile with no role still loses to a role";
}

TEST(MqttCore, TiersSetBeforeTheControllerStartsAreKept) {
  Rig r;   // the device interface pushes the roles at boot, before the controller configures the core
  r.stat(0, "unroled", 90); r.stat(1, "primary", 10);
  tiers(r, {NOROLE, PRIMARY});
  r.start();   // configure() and begin()
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
}

TEST(MqttCore, WithNoRolesThePrioritiesDecideAsBefore) {
  Rig r;
  r.stat(0, "low", 10); r.stat(1, "high", 90);
  tiers(r, {NOROLE, NOROLE});
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
}

TEST(MqttCore, ARoleGivenWhileConnectedMovesTheSessionAfterTheHoldDown) {
  Rig r;
  r.stat(0, "unroled", 90); r.stat(1, "primary-to-be", 10);
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(0, r.cur());
  tiers(r, {NOROLE, PRIMARY});   // a provisioning names profile 1 primary
  r.run(r.t.hold_down_ms + r.t.rescan_ms + 5000);
  EXPECT_EQ(1, r.cur()) << "the signed role is the better profile, so the usual return-to-better rule moves there";
}

TEST(MqttCore, AnIncompleteProfileIsNeverUsed) {
  Rig r;
  r.prof.p[0].kind = MqttProfile::Static; r.prof.p[0].prio = 99;   // no host
  r.prof.p[1].kind = MqttProfile::Discovery; r.prof.p[1].prio = 98; strcpy(r.prof.p[1].site, "x");   // no anchor
  r.stat(2, "ok", 10);
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(2, r.cur());
}

TEST(MqttCore, NothingConfiguredDoesNothing) {
  Rig r;
  r.start();
  r.run(10000);
  EXPECT_EQ(MqttState::Idle, r.core.state());
  EXPECT_TRUE(r.connects.empty());
  EXPECT_EQ(0, r.browses);
}

// ------------------------------------------------------------------ failover

TEST(MqttCore, AFailedConnectFallsBackToTheNextProfile) {
  Rig r;
  r.stat(0, "main", 90); r.stat(1, "backup", 50);
  r.outcome = [](uint8_t p, uint32_t) { return p == 0 ? MqttFail::Tcp : MqttFail::None; };
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_EQ((std::vector<uint8_t>{0, 1}), r.connects);
  EXPECT_EQ(MqttFail::Tcp, r.core.lastFail(0));
}

TEST(MqttCore, EveryFailureKindFallsBack) {
  const MqttFail kinds[] = {MqttFail::Dns, MqttFail::Tcp, MqttFail::Tls, MqttFail::Pin, MqttFail::Auth, MqttFail::Timeout};
  for (MqttFail k : kinds) {
    Rig r;
    r.stat(0, "main", 90); r.stat(1, "backup", 50);
    r.outcome = [k](uint8_t p, uint32_t) { return p == 0 ? k : MqttFail::None; };
    r.start();
    r.runUntilConnected();
    EXPECT_EQ(1, r.cur()) << (int)k;
    EXPECT_EQ(k, r.core.lastFail(0));
  }
}

TEST(MqttCore, AFailedProfileIsNotHammered) {
  Rig r;
  r.stat(0, "main", 90);
  r.outcome = [](uint8_t, uint32_t) { return MqttFail::Tcp; };
  r.start();
  r.run(14000);
  EXPECT_EQ(1u, r.connects.size());    // 15 s cooldown after the first failure
  r.run(2000);
  EXPECT_EQ(2u, r.connects.size());
  r.run(29000);
  EXPECT_EQ(2u, r.connects.size());    // the second failure doubled it to 30 s
  r.run(2000);
  EXPECT_EQ(3u, r.connects.size());
  EXPECT_EQ(MqttState::Backoff, r.core.state());
}

TEST(MqttCore, TheFailureCooldownIsCapped) {
  Rig r;
  r.t.fail_cooldown_max_ms = 40000;
  r.stat(0, "main", 90);
  r.outcome = [](uint8_t, uint32_t) { return MqttFail::Tcp; };
  r.start();
  r.run(15000 + 30000 + 40000 + 1000);   // 15, 30, then capped at 40
  size_t n = r.connects.size();
  r.run(39000);
  EXPECT_EQ(n, r.connects.size());
  r.run(2000);
  EXPECT_EQ(n + 1, r.connects.size());
}

TEST(MqttCore, RefusedCredentialsEscalateAndAreNotRetriedEveryMinute) {
  Rig r;
  r.stat(0, "main", 90);
  r.outcome = [](uint8_t, uint32_t) { return MqttFail::Auth; };
  r.start();
  r.run(119000);
  EXPECT_EQ(1u, r.connects.size());
  r.run(2000);
  EXPECT_EQ(2u, r.connects.size());
  r.run(239000);
  EXPECT_EQ(2u, r.connects.size());    // doubled to 240 s
  r.run(2000);
  EXPECT_EQ(3u, r.connects.size());
}

TEST(MqttCore, ASessionThatDropsFallsBackAtOnce) {
  Rig r;
  r.stat(0, "main", 90); r.stat(1, "backup", 50);
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(0, r.cur());
  r.run(40000);                         // a good session
  r.core.onSessionLost(r.now, MqttFail::Dropped);
  r.run(300);
  EXPECT_EQ(1, r.cur());                // main is cooling for the retry time
  EXPECT_EQ(MqttFail::Dropped, r.core.lastFail(0));
}

TEST(MqttCore, TheOnlyProfileIsRetriedSoonAfterAGoodSessionDropped) {
  Rig r;
  r.stat(0, "main", 90);
  r.start();
  r.runUntilConnected();
  r.run(40000);
  r.core.onSessionLost(r.now, MqttFail::Dropped);
  r.run(4000);
  EXPECT_EQ(1u, r.connects.size());
  r.run(2000);
  EXPECT_EQ(2u, r.connects.size());     // after 5 s, not after the 15 s a failure costs
}

TEST(MqttCore, ASessionThatDiesYoungCountsAsAFailure) {
  Rig r;
  r.stat(0, "main", 90);
  r.start();
  r.runUntilConnected();
  r.run(1000);
  r.core.onSessionLost(r.now, MqttFail::Dropped);   // after 1 s: not a good session
  uint32_t n = r.connects.size();
  r.run(14000);
  EXPECT_EQ(n, r.connects.size());                  // waits the failure cooldown, not the 5 s retry
  r.run(2000);
  EXPECT_EQ(n + 1, r.connects.size());
}

// ------------------------------------------------------------------ return to a better profile

TEST(MqttCore, ReturnsToTheBetterProfileOnlyAfterTheHoldDownAndOnlyOnce) {
  Rig r;
  r.stat(0, "main", 90); r.stat(1, "backup", 50);
  bool main_up = false;
  r.outcome = [&](uint8_t p, uint32_t) { return (p == 0 && !main_up) ? MqttFail::Tcp : MqttFail::None; };
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(1, r.cur());
  uint32_t on_backup = r.now;
  main_up = true;
  while (r.now - on_backup < 59000) r.tick();
  EXPECT_EQ(1, r.cur());                       // the session is not yet a hold-down old
  EXPECT_EQ(1, r.connectsTo(1));
  while (r.now - on_backup < 62000) r.tick();
  EXPECT_EQ(0, r.cur());
  r.run(300000);
  EXPECT_EQ(0, r.cur());
  EXPECT_EQ(1, r.connectsTo(1));               // backup once
  EXPECT_EQ(2, r.connectsTo(0));               // main: the failed first try, the return
  EXPECT_EQ(1, r.disconnects);
}

TEST(MqttCore, AFlappingBetterProfileCostsAtMostOneInterruptionPerHoldDown) {
  Rig r;
  r.stat(0, "main", 90); r.stat(1, "backup", 50);
  bool main_up = false;
  r.outcome = [&](uint8_t p, uint32_t) { return (p == 0 && !main_up) ? MqttFail::Tcp : MqttFail::None; };
  r.start();
  r.runUntilConnected();
  uint32_t t0 = r.now;
  for (int k = 0; k < 20; k++) {               // main comes and goes every 10 s for 200 s
    main_up = (k % 2) == 0;
    r.run(10000);
    if (r.core.state() == MqttState::Connected && r.cur() == 0) r.core.onSessionLost(r.now, MqttFail::Dropped);
  }
  EXPECT_LE(r.disconnects, (int)((r.now - t0) / 60000) + 1);
}

TEST(MqttCore, TheHoldDownIsNotAppliedToTheFirstConnect) {
  Rig r;
  r.stat(0, "main", 90);
  r.start();
  r.run(300);
  EXPECT_EQ(MqttState::Connected, r.core.state());
}

// ------------------------------------------------------------------ edits

TEST(MqttCore, EditingTheProfileInUseReconnectsAtOnce) {
  Rig r;
  r.stat(0, "main", 90);
  r.start();
  r.runUntilConnected();
  r.core.profileChanged(r.now, 0, true);
  r.run(300);
  EXPECT_EQ(1, r.disconnects);
  EXPECT_EQ(2, r.connectsTo(0));
}

// The platform layer abandons an attempt (the posture now forbids the profile): no penalty, so the next choice is
// immediate and the profile is not cooling when the posture is lowered again.
TEST(MqttCore, ACancelledAttemptCostsTheProfileNothing) {
  Rig r;
  r.stat(0, "a.example", 90);
  r.stat(1, "b.example", 50);
  r.start();
  MqttAction a = r.core.poll(r.now);
  ASSERT_EQ(MqttAction::Connect, a.kind);
  ASSERT_EQ(0, a.profile);
  ASSERT_EQ(MqttState::Connecting, r.core.state());
  r.core.onConnectCancelled();
  EXPECT_EQ(MqttState::Idle, r.core.state());
  EXPECT_EQ(MqttCore::NONE, r.cur());
  EXPECT_EQ(MqttFail::None, r.core.lastFail(0));
  a = r.core.poll(r.now);                       // not cooling: the same profile is chosen again at once
  ASSERT_EQ(MqttAction::Connect, a.kind);
  EXPECT_EQ(0, a.profile);
}

TEST(MqttCore, CancellingWhenNothingIsConnectingChangesNothing) {
  Rig r;
  r.stat(0, "a.example", 90);
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(MqttState::Connected, r.core.state());
  r.core.onConnectCancelled();
  EXPECT_EQ(MqttState::Connected, r.core.state());
  EXPECT_EQ(0, r.cur());
}

TEST(MqttCore, AnEditForgetsTheCooldown) {
  Rig r;
  r.stat(0, "main", 90);
  r.outcome = [](uint8_t, uint32_t) { return MqttFail::Auth; };
  r.start();
  r.run(1000);
  ASSERT_EQ(1u, r.connects.size());
  r.core.profileChanged(r.now, 0, true);
  r.run(500);
  EXPECT_EQ(2u, r.connects.size());              // not after 120 s
}

TEST(MqttCore, EditingAPriorityAboveTheCurrentSwitchesAtOnce) {
  Rig r;
  r.stat(0, "a", 10); r.stat(1, "b", 50);
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(1, r.cur());
  r.run(2000);                           // far younger than the hold-down
  r.prof.p[0].prio = 90;
  r.core.profileChanged(r.now, 0, false);
  r.run(1000);
  EXPECT_EQ(0, r.cur());                 // the owner's edit does not wait for a hold-down
  EXPECT_EQ(1, r.disconnects);
}

// ------------------------------------------------------------------ link

TEST(MqttCore, AnEndedLinkEndsTheSessionWithoutPenaltyAndTheNextLinkReconnects) {
  Rig r;
  r.stat(0, "main", 90); r.stat(1, "backup", 50);
  r.start();
  r.runUntilConnected();
  r.core.setLink(r.now, false);
  r.tick();
  EXPECT_EQ(MqttState::NoLink, r.core.state());
  EXPECT_EQ(1, r.disconnects);
  r.run(5000);
  EXPECT_EQ(1u, r.connects.size());
  r.core.setLink(r.now, true);
  r.run(500);
  EXPECT_EQ(MqttState::Connected, r.core.state());
  EXPECT_EQ(0, r.cur());                         // the same profile: the link, not the broker, was at fault
  EXPECT_EQ(MqttFail::None, r.core.lastFail(0));
}

TEST(MqttCore, StopEndsEverything) {
  Rig r;
  r.stat(0, "main", 90);
  r.start();
  r.runUntilConnected();
  r.core.stop();
  r.run(1000);
  EXPECT_EQ(MqttState::Off, r.core.state());
  EXPECT_EQ(1u, r.connects.size());
}

// ------------------------------------------------------------------ discovery

TEST(MqttCore, AMatchingResponderIsPreferredToALowerStaticProfile) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(0, r.cur());
  EXPECT_EQ((std::vector<uint8_t>{0}), r.connects);   // the browse came first: no connect to the backup
  EXPECT_EQ((std::vector<uint32_t>{A1}), r.cand_addrs);
}

TEST(MqttCore, WithoutAResponderTheStaticProfileIsUsedAfterTheBrowse) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_EQ(1, r.browses);
}

TEST(MqttCore, AResponderWithAnotherSiteIdIsIgnored) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.responders = {{A1, 8883, true, "beta"}, {A2, 8883, true, ""}, {A3, 8883, true, "alph"}};
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_TRUE(r.cand_addrs.empty());
}

TEST(MqttCore, AResponderOfferingPlainMqttIsNeverACandidate) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.responders = {{A1, 1883, false, "alpha"}};
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_TRUE(r.cand_addrs.empty());
  EXPECT_EQ(MqttFail::Plain, r.core.lastFail(0));
}

TEST(MqttCore, ARogueCandidateThatFailsTheCertificateCheckDoesNotShutOutTheRealBroker) {
  Rig r;
  r.disc(0, "alpha", 90);
  r.responders = {{A1, 8883, true, "alpha"}, {A2, 8883, true, "alpha"}};   // A1 is the rogue
  r.outcome = [](uint8_t, uint32_t a) { return a == A1 ? MqttFail::Pin : MqttFail::None; };
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(MqttState::Connected, r.core.state());
  EXPECT_EQ((std::vector<uint32_t>{A1, A2}), r.cand_addrs);
}

TEST(MqttCore, ARogueCandidateIsNotRetriedForAWhile) {
  Rig r;
  r.disc(0, "alpha", 90);
  r.responders = {{A1, 8883, true, "alpha"}};
  r.outcome = [](uint8_t, uint32_t) { return MqttFail::Pin; };
  r.start();
  r.run(299000);
  EXPECT_EQ(1u, r.connects.size());
  r.run(62000);
  EXPECT_EQ(2u, r.connects.size());
  EXPECT_EQ(MqttFail::Pin, r.core.lastFail(0));
}

TEST(MqttCore, ThereIsNoBrowsingOnTheBestProfile) {
  Rig r;
  r.stat(0, "main", 90); r.disc(1, "alpha", 50);
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  r.run(600000);
  EXPECT_EQ(0, r.cur());
  EXPECT_EQ(0, r.browses);
}

TEST(MqttCore, ThereIsNoBrowsingOnTheBestDiscoveryProfile) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  r.run(600000);
  EXPECT_EQ(0, r.cur());
  EXPECT_EQ(1, r.browses);                // the one before the first connect
}

TEST(MqttCore, BrowsingContinuesWhileOnALowerProfile) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.start();
  r.run(300000);
  EXPECT_EQ(1, r.cur());
  EXPECT_GE(r.browses, 5);
  EXPECT_LE(r.browses, 6);                // one every 60 s
}

TEST(MqttCore, ABetterResponderIsTakenOnlyAfterItHasBeenSeenForTheHoldDown) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(1, r.cur());
  r.responders = {{A1, 8883, true, "alpha"}};
  uint32_t t0 = r.now;
  while (r.now - t0 < 140000 && r.connectsTo(0) == 0) r.tick();     // seen at the next browse (<= 60 s), then 60 s more
  EXPECT_EQ(0, r.cur());
  EXPECT_GE(r.now - t0, 115000u);              // seen from ~61 s on, plus the hold-down
  EXPECT_LE(r.now - t0, 125000u);
  EXPECT_EQ(1, r.connectsTo(1));
  r.run(300000);
  EXPECT_EQ(0, r.cur());
  EXPECT_EQ(1, r.disconnects);
}

TEST(MqttCore, AMissedBrowseRestartsTheHoldDownOfAResponder) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.start();
  r.runUntilConnected();
  r.responders = {{A1, 8883, true, "alpha"}};
  r.run(70000);                           // seen at ~60 s, hold-down running
  ASSERT_EQ(1, r.cur());
  r.responders.clear();
  r.run(60000);                           // the next browse misses it
  r.responders = {{A1, 8883, true, "alpha"}};
  uint32_t t1 = r.now;
  r.run(30000);
  EXPECT_EQ(1, r.cur());                  // it would be 60 s old by now had the miss not restarted the clock
  (void)t1;
}

TEST(MqttCore, ABrowseThatNeverReportsIsAbandoned) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.start();
  r.tick();
  ASSERT_EQ(1, r.browses);
  r.browse_running = false;               // the platform never answers
  r.run(11000);
  EXPECT_FALSE(r.core.browsing());
  EXPECT_EQ(1, r.cur());                  // the static profile was used after the timeout
}

TEST(MqttCore, ACandidateIsForgottenWhenItsProfileIsEdited) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(0, r.cur());
  r.responders.clear();
  strcpy(r.prof.p[0].site, "beta");
  r.core.profileChanged(r.now, 0, true);
  r.run(20000);
  EXPECT_EQ(1, r.cur());
}

// ------------------------------------------------------------------ a responder that vanishes (Issue #683)

TEST(MqttCore, AConnectedDiscoverySessionSurvivesABrowseThatMissesItsResponder) {
  Rig r;
  r.disc(0, "never", 99);                 // keeps the device browsing while it is on the lower profile
  r.disc(1, "alpha", 70); r.stat(2, "backup", 10);
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(1, r.cur());
  const int seen = r.browses;
  r.responders.clear();                   // mDNS loses the answer (or the responder left): the session is not touched
  r.run(130000);
  ASSERT_GE(r.browses, seen + 2);         // two browses missed it
  EXPECT_EQ(MqttState::Connected, r.core.state());
  EXPECT_EQ(1, r.cur());
  EXPECT_EQ(0, r.disconnects);
  EXPECT_EQ((std::vector<uint8_t>{1}), r.connects);
  EXPECT_EQ(MqttFail::None, r.core.lastFail(1));
}

TEST(MqttCore, AVanishedResponderIsNoLongerACandidateForANewConnect) {
  Rig r;
  r.t.rescan_ms = 600000;                 // no browse between the drop and the return check below
  r.disc(0, "never", 99);
  r.disc(1, "alpha", 70); r.stat(2, "backup", 10);
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(1, r.cur());
  r.responders.clear();
  r.run(601000);                          // the next browse misses it; the session stays
  ASSERT_EQ(2, r.browses);
  ASSERT_EQ(1, r.cur());
  r.core.onSessionLost(r.now, MqttFail::Dropped);   // a real drop of a good session
  r.run(120000);                          // past the drop retry and the hold-down
  EXPECT_EQ(2, r.cur());
  EXPECT_EQ(1, r.connectsTo(1)) << "the vanished responder was used again without a browse seeing it";
}

// ------------------------------------------------------------------ a refused candidate that is away (Issue #683)

TEST(MqttCore, ARefusedCandidateThatVanishesAndReturnsIsStillCoolingDownAndEscalates) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  std::vector<uint32_t> tries;            // when the rogue was tried, ms from the start
  r.outcome = [&](uint8_t p, uint32_t) {
    if (p != 0) return MqttFail::None;
    tries.push_back(r.now - 1000);
    return MqttFail::Pin;
  };
  auto until = [&](uint32_t t) { r.run(t + 1000 - r.now); };
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  until(2000);
  ASSERT_EQ(1u, tries.size());            // refused at ~1.3 s: cools down for 5 minutes
  ASSERT_EQ(1, r.cur());
  r.responders.clear();
  until(72000);                           // the browse at ~61 s misses it
  r.responders = {{A1, 8883, true, "alpha"}};
  until(295000);                          // seen again from ~121 s on
  EXPECT_EQ(1u, tries.size()) << "retried before its cool-down ended: the cool-down was forgotten while it was away";
  until(310000);
  ASSERT_EQ(2u, tries.size());
  EXPECT_GE(tries[1] - tries[0], 300000u);
  r.responders.clear();
  until(370000);                          // away again for the browse at ~362 s
  r.responders = {{A1, 8883, true, "alpha"}};
  until(890000);
  EXPECT_EQ(2u, tries.size()) << "the second refusal did not escalate (10 minutes)";
  until(920000);
  ASSERT_EQ(3u, tries.size());
  EXPECT_GE(tries[2] - tries[1], 600000u);
  EXPECT_EQ(1, r.cur());
}

TEST(MqttCore, ARefusedCandidateIsForgottenOnceItsMemoryHasEnded) {
  Rig r;
  r.t.cand_memory_ms = 100000;            // remembered until its cool-down ends (~301 s) and 100 s after
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  std::vector<uint32_t> tries;
  r.outcome = [&](uint8_t p, uint32_t) {
    if (p != 0) return MqttFail::None;
    tries.push_back(r.now - 1000);
    return MqttFail::Pin;
  };
  auto until = [&](uint32_t t) { r.run(t + 1000 - r.now); };
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  until(2000);
  ASSERT_EQ(1u, tries.size());
  r.responders.clear();
  until(430000);                          // away past ~401 s: the browse at ~422 s forgets it
  r.responders = {{A1, 8883, true, "alpha"}};
  until(560000);                          // seen from ~483 s, tried after the hold-down
  ASSERT_EQ(2u, tries.size());
  until(870000);                          // forgotten, so this refusal is a first one again: 5 minutes, not 10
  ASSERT_EQ(3u, tries.size()) << "the memory of the refusal was not bounded in time";
  EXPECT_LT(tries[2] - tries[1], 330000u);
}

TEST(MqttCore, RespondersThatAnswerNowWinSlotsOverRememberedRefusals) {
  Rig r;
  r.disc(0, "alpha", 90);
  r.outcome = [](uint8_t, uint32_t) { return MqttFail::Pin; };
  for (uint32_t a = 1; a <= MqttCore::MAX_CANDS; a++) r.responders.push_back({0x0A000000 + a, 8883, true, "alpha"});
  r.start();
  r.run(2000);
  ASSERT_EQ((size_t)MqttCore::MAX_CANDS, r.cand_addrs.size());   // every slot holds a refused candidate ...
  r.responders.clear();
  r.run(70000);                                                  // ... remembered while away
  const uint32_t B1 = 0xC0A80001, B2 = 0xC0A80002;
  r.responders = {{B1, 8883, true, "alpha"}, {B2, 8883, true, "alpha"}};
  r.run(61000);                                                  // one browse sees both
  std::vector<uint32_t> after(r.cand_addrs.begin() + MqttCore::MAX_CANDS, r.cand_addrs.end());
  EXPECT_EQ((std::vector<uint32_t>{B1, B2}), after) << "an answer pushed out another answer instead of a memory";
}

// ------------------------------------------------------------------ the address filter (Issue #683)

static uint32_t ip(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return a << 24 | b << 16 | c << 8 | d; }

TEST(MqttCore, OnlyIpv4PrivateAddressesAreOnTheLan) {
  for (uint32_t a : {ip(10, 0, 0, 0), ip(10, 255, 255, 255), ip(172, 16, 0, 0), ip(172, 31, 255, 255), ip(192, 168, 0, 0),
                     ip(192, 168, 255, 255)})
    EXPECT_TRUE(MqttCore::privateAddress(a)) << std::hex << a;
  for (uint32_t a : {ip(9, 255, 255, 255), ip(11, 0, 0, 0), ip(172, 15, 255, 255), ip(172, 32, 0, 0), ip(192, 167, 255, 255),
                     ip(192, 169, 0, 0), ip(169, 254, 1, 2), ip(100, 64, 0, 1), ip(100, 127, 255, 255), ip(127, 0, 0, 1),
                     ip(0, 0, 0, 0), ip(224, 0, 0, 251), ip(255, 255, 255, 255), ip(8, 8, 8, 8)})
    EXPECT_FALSE(MqttCore::privateAddress(a)) << std::hex << a;
}

TEST(MqttCore, EachPrivateAddressClassIsADiscoveryCandidate) {
  for (uint32_t a : {ip(10, 1, 2, 3), ip(172, 20, 0, 1), ip(192, 168, 1, 10)}) {
    Rig r;
    r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
    r.responders = {{a, 8883, true, "alpha"}};
    r.start();
    r.runUntilConnected();
    EXPECT_EQ(0, r.cur()) << std::hex << a;
    EXPECT_EQ((std::vector<uint32_t>{a}), r.cand_addrs) << std::hex << a;
  }
}

TEST(MqttCore, AResponderOffTheLanIsIgnoredWithAReason) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.responders = {{ip(169, 254, 1, 2), 8883, true, "alpha"}, {ip(100, 64, 0, 1), 8883, true, "alpha"},
                  {ip(8, 8, 8, 8), 8883, true, "alpha"}, {ip(127, 0, 0, 1), 8883, true, "alpha"},
                  {ip(172, 32, 0, 1), 8883, true, "alpha"}};
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_TRUE(r.cand_addrs.empty());
  EXPECT_EQ(MqttFail::Address, r.core.lastFail(0));
  EXPECT_STREQ("address", MqttCore::failName(r.core.lastFail(0)));
}

TEST(MqttCore, LoopbackIsTheLanOnlyWhenThePlatformSaysSo) {
  Rig r;
  r.core.setLoopbackLan(true);            // the simulator's brokers listen on 127.0.0.N
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.responders = {{ip(127, 0, 0, 4), 8883, true, "alpha"}, {ip(100, 64, 0, 1), 8883, true, "alpha"}};
  r.start();                              // configure() keeps the setting
  r.runUntilConnected();
  EXPECT_EQ(0, r.cur());
  EXPECT_EQ((std::vector<uint32_t>{ip(127, 0, 0, 4)}), r.cand_addrs);
}

// ------------------------------------------------------------------ posture

TEST(MqttCore, HardenedNeverUsesAPlainStaticProfile) {
  Rig r;
  r.stat(0, "plain", 90, false); r.stat(1, "tls", 50, true); r.anchor(1);
  r.core.setPosture(Posture::HARDENED);
  r.start();
  r.core.setPosture(Posture::HARDENED);
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_EQ((std::vector<uint8_t>{1}), r.connects);
  EXPECT_EQ(MqttFail::Posture, r.core.lastFail(0));
}

TEST(MqttCore, HardenedNeverUsesATlsStaticProfileWithoutAnAnchor) {
  Rig r;
  r.stat(0, "tls-unpinned", 90, true); r.stat(1, "tls-pinned", 50, true); r.anchor(1);
  r.core.setPosture(Posture::HARDENED);
  r.start();
  r.core.setPosture(Posture::HARDENED);
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_EQ((std::vector<uint8_t>{1}), r.connects);
  EXPECT_EQ(MqttFail::Posture, r.core.lastFail(0));
}

TEST(MqttCore, NormalUsesAPlainStaticProfile) {
  Rig r;
  r.stat(0, "plain", 90, false); r.stat(1, "tls", 50, true);
  r.start();
  r.runUntilConnected();
  EXPECT_EQ(0, r.cur());
}

TEST(MqttCore, RaisingThePostureDropsAPlainSession) {
  Rig r;
  r.stat(0, "plain", 90, false); r.stat(1, "tls", 50, true); r.anchor(1);
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(0, r.cur());
  r.core.setPosture(Posture::HARDENED);
  r.run(500);
  EXPECT_EQ(1, r.disconnects);
  EXPECT_EQ(1, r.cur());
  EXPECT_EQ(1, r.connectsTo(0));          // never retried
}

TEST(MqttCore, HardenedLeavesDiscoveryProfilesAlone) {
  Rig r;
  r.disc(0, "alpha", 90);
  r.responders = {{A1, 8883, true, "alpha"}};
  r.start();
  r.core.setPosture(Posture::HARDENED);
  r.runUntilConnected();
  EXPECT_EQ(0, r.cur());
}

TEST(MqttCore, AllProfilesForbiddenMeansNoAttempts) {
  Rig r;
  r.stat(0, "plain", 90, false);
  r.core.setPosture(Posture::HARDENED);
  r.start();
  r.core.setPosture(Posture::HARDENED);
  r.run(60000);
  EXPECT_TRUE(r.connects.empty());
}

// ------------------------------------------------------------------ misc

TEST(MqttCore, TheClockMayWrap) {
  Rig r(0xFFFFFFFFu - 20000);
  r.stat(0, "main", 90); r.stat(1, "backup", 50);
  bool main_up = false;
  r.outcome = [&](uint8_t p, uint32_t) { return (p == 0 && !main_up) ? MqttFail::Tcp : MqttFail::None; };
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(1, r.cur());
  main_up = true;
  r.run(150000);                          // across the wrap
  EXPECT_EQ(0, r.cur());
}

TEST(MqttCore, StateAndFailureNames) {
  EXPECT_STREQ("connected", MqttCore::stateName(MqttState::Connected));
  EXPECT_STREQ("no-link", MqttCore::stateName(MqttState::NoLink));
  EXPECT_STREQ("pin", MqttCore::failName(MqttFail::Pin));
  EXPECT_STREQ("posture", MqttCore::failName(MqttFail::Posture));
  EXPECT_STREQ("address", MqttCore::failName(MqttFail::Address));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// ------------------------------------------------------------------ silent-upstream probe (#804)

namespace {
const uint32_t MIN = 60000;
// Two static brokers, 0 the better one; connected to 0.
void twoBrokers(Rig& r) {
  r.stat(0, "a.example", 9);
  r.stat(1, "b.example", 1);
  r.start();
  r.runUntilConnected();
  ASSERT_EQ(0, r.cur());
}
}  // namespace

TEST(MqttCoreProbe, AnArmedSessionThatStopsEchoingIsSilentAfterThreeMissesAndFailsOver) {
  Rig r;
  twoBrokers(r);
  r.run(5 * MIN + 200);                  // the first probe, one period in, comes back: armed
  EXPECT_EQ(1, r.probes);
  EXPECT_TRUE(r.core.probeArmed());
  r.echo = false;                        // from now on the broker drops the board's traffic
  // A probe is missed when its period ends unanswered: the probes of 10 and 15 min are missed at 15 and 20 min.
  r.run(19 * MIN);
  EXPECT_EQ(0, r.disconnects);
  EXPECT_EQ(2, r.core.probeMissed());
  r.run(MIN + 200);                      // the probe of 20 min is missed at 25 min: the third, silent
  EXPECT_EQ(1, r.disconnects);
  EXPECT_EQ(MqttFail::Silent, r.core.lastFail(0));
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());                 // failed over to the next broker
}

TEST(MqttCoreProbe, AHealthyIdleSessionNeverTripsInADay) {
  Rig r;
  twoBrokers(r);
  r.run(24 * 60 * MIN);
  EXPECT_EQ(0, r.disconnects);
  EXPECT_EQ(0, r.cur());
  EXPECT_EQ(288, r.probes);              // one every 5 minutes
}

TEST(MqttCoreProbe, ABrokerThatNeverEchoesNeverArmsTheWatchdog) {
  Rig r;
  r.echo = false;                        // the topic is not granted: no probe ever comes back
  twoBrokers(r);
  r.run(24 * 60 * MIN);
  EXPECT_EQ(0, r.disconnects);
  EXPECT_FALSE(r.core.probeArmed());
  EXPECT_EQ(0, r.core.probeMissed());
}

TEST(MqttCoreProbe, AnAnsweredProbeResetsTheMisses) {
  Rig r;
  twoBrokers(r);
  r.run(5 * MIN + 200);
  r.echo = false;
  r.run(15 * MIN);                       // the probes of 10 and 15 min missed
  EXPECT_EQ(2, r.core.probeMissed());
  r.core.onProbeEcho();                  // the probe of 20 min comes back
  EXPECT_EQ(0, r.core.probeMissed());
  r.run(15 * MIN);                       // two misses again: still under three
  EXPECT_EQ(2, r.core.probeMissed());
  EXPECT_EQ(0, r.disconnects);
}

namespace {
// Broker 0 (the better one) echoes only when `first_echoes` is set and the session is younger than 6 min; broker 1
// always echoes. Runs until the next session on 0 ends silent, and returns when that happened.
uint32_t untilSilentExit(Rig& r, bool first_echoes) {
  const int d = r.disconnects;
  const uint32_t start = r.now;
  while (r.disconnects == d) {
    r.echo = r.cur() != 0 || (first_echoes && r.now - start < 6 * MIN);
    r.tick();
    if (r.now - start > 3 * 60 * MIN) { ADD_FAILURE() << "no silent exit"; break; }
  }
  return r.now;
}
// Runs until connected to broker 0 again; returns how long after `exit_at` that was.
uint32_t backOnZero(Rig& r, uint32_t exit_at) {
  while (!(r.core.state() == MqttState::Connected && r.cur() == 0)) {
    r.echo = r.cur() != 0;
    r.tick();
    if (r.now - exit_at > 3 * 60 * MIN) { ADD_FAILURE() << "never back on 0"; break; }
  }
  return r.now - exit_at;
}
}  // namespace

TEST(MqttCoreProbe, ASessionAfterAnEchoStartsArmedAndTheMissCountStartsAtZero) {
  Rig r;
  r.stat(0, "a.example", 9);
  r.start();
  r.runUntilConnected();
  r.run(5 * MIN + 200);
  ASSERT_TRUE(r.core.probeArmed());
  r.core.onSessionLost(r.now, MqttFail::Dropped);
  r.echo = false;
  r.runUntilConnected();
  EXPECT_TRUE(r.core.probeArmed());      // remembered for the profile
  EXPECT_EQ(0, r.core.probeMissed());
  r.run(19 * MIN);                       // the probes of 5, 10, 15 min: misses at 10 and 15 only
  EXPECT_EQ(2, r.core.probeMissed());
  r.run(MIN + 200);                      // the third miss: silent, though no echo came in this session
  EXPECT_EQ(MqttFail::Silent, r.core.lastFail(0));
}

TEST(MqttCoreProbe, ABrokerThatNeverEchoedStaysDisarmed) {
  Rig r;
  r.stat(0, "a.example", 9);
  r.start();
  r.echo = false;
  r.runUntilConnected();
  r.run(60 * MIN);
  EXPECT_FALSE(r.core.probeArmed());
  r.core.onSessionLost(r.now, MqttFail::Dropped);
  r.runUntilConnected();
  EXPECT_FALSE(r.core.probeArmed());
  r.run(60 * MIN);                       // never armed, never silent
  EXPECT_EQ(MqttFail::None, r.core.lastFail(0));
  EXPECT_EQ(MqttState::Connected, r.core.state());
}

TEST(MqttCoreProbe, TwoSilentCyclesGiveFiveThenTenMinutesBeforeTheBrokerIsChosenAgain) {
  Rig r;
  twoBrokers(r);
  uint32_t x = untilSilentExit(r, true);
  uint32_t back = backOnZero(r, x);
  EXPECT_GE(back, 5 * MIN);
  EXPECT_LT(back, 5 * MIN + 5000);
  EXPECT_TRUE(r.core.probeArmed());      // the new session on 0 starts armed
  EXPECT_EQ(0, r.core.probeMissed());
  const int before = r.disconnects;
  r.echo = false;
  r.run(12 * MIN);                       // one miss so far (at 10 min): the old session's three do not carry over
  EXPECT_EQ(before, r.disconnects);
  x = untilSilentExit(r, false);
  back = backOnZero(r, x);
  EXPECT_GE(back, 10 * MIN);
  EXPECT_LT(back, 10 * MIN + 5000);
}

TEST(MqttCoreProbe, TheSilentCooldownDoublesUpToAnHour) {
  Rig r;
  twoBrokers(r);
  const uint32_t want[] = {5, 10, 20, 40, 60, 60};
  uint32_t x = untilSilentExit(r, true);
  for (uint32_t m : want) {
    const uint32_t back = backOnZero(r, x);
    EXPECT_GE(back, m * MIN) << m;
    EXPECT_LT(back, m * MIN + 5000) << m;
    x = untilSilentExit(r, false);
  }
}

TEST(MqttCoreProbe, AGoodSessionResetsTheSilentCooldown) {
  Rig r;
  twoBrokers(r);
  uint32_t x = untilSilentExit(r, true);
  backOnZero(r, x);
  x = untilSilentExit(r, false);
  EXPECT_GE(backOnZero(r, x), 10 * MIN);
  x = untilSilentExit(r, true);          // this session echoes once (a good one) before the broker goes silent
  const uint32_t back = backOnZero(r, x);
  EXPECT_GE(back, 5 * MIN);              // back to the first step, not 20 min
  EXPECT_LT(back, 5 * MIN + 5000);
}

TEST(MqttCoreProbe, AnEditClearsTheArmingAndTheSilentCooldown) {
  Rig r;
  twoBrokers(r);
  uint32_t x = untilSilentExit(r, true);
  r.core.profileChanged(r.now, 0, false);   // edited right after the silent exit
  uint32_t back = backOnZero(r, x);
  EXPECT_LT(back, 2 * MIN);              // not held for the 5 min
  EXPECT_FALSE(r.core.probeArmed());     // and the grant is forgotten
  r.run(60 * MIN);                       // nothing is echoed on 0 any more: never armed, never silent
  EXPECT_EQ(MqttState::Connected, r.core.state());
  EXPECT_EQ(0, r.cur());
}

TEST(MqttCoreProbe, ASingleProfileWaitsOutTheSilentCooldownBeforeReturning) {
  Rig r;
  r.stat(0, "a.example", 9);
  r.start();
  r.runUntilConnected();
  r.run(5 * MIN + 200);
  ASSERT_TRUE(r.core.probeArmed());
  r.echo = false;
  const int d = r.disconnects;
  while (r.disconnects == d) r.tick();
  const uint32_t x = r.now;
  r.run(4 * MIN);
  EXPECT_NE(MqttState::Connected, r.core.state());
  r.run(MIN + 5000);
  EXPECT_EQ(MqttState::Connected, r.core.state());
  EXPECT_GE(r.now - x, 5 * MIN);
}

TEST(MqttCoreProbe, NoProbeAndNoMissWhileAnUpdateHoldsTheLink) {
  Rig r;
  twoBrokers(r);
  r.run(5 * MIN + 200);
  ASSERT_TRUE(r.core.probeArmed());
  r.echo = false;
  const int before = r.probes;
  r.core.setProbeHold(true);
  r.run(60 * MIN);
  EXPECT_EQ(before, r.probes);
  EXPECT_EQ(0, r.disconnects);
  r.core.setProbeHold(false);
  r.run(19 * MIN);                       // first probe 5 min after the hold, then misses at 10, 15: not yet
  EXPECT_EQ(0, r.disconnects);
  r.run(2 * MIN);                        // the third miss, 20 min after the hold
  EXPECT_EQ(1, r.disconnects);
}

TEST(MqttCoreProbe, NoProbeInTheFirstPeriodOfASession) {
  Rig r;
  twoBrokers(r);
  r.run(5 * MIN - 200);
  EXPECT_EQ(0, r.probes);
}

TEST(MqttCoreProbe, APeriodOrMissCountOfZeroTurnsItOff) {
  for (int which = 0; which < 2; which++) {
    Rig r;
    if (which == 0) r.t.probe_period_ms = 0; else r.t.probe_misses = 0;
    twoBrokers(r);
    r.run(60 * MIN);
    EXPECT_EQ(0, r.probes) << which;
  }
}

TEST(MqttCoreProbe, ASilentProfileCoolsDownLikeAFailedConnectNotLikeAGoodDrop) {
  Rig r;
  r.stat(0, "a.example", 9);
  r.start();
  r.runUntilConnected();
  r.run(5 * MIN + 200);
  r.echo = false;
  r.run(20 * MIN);
  ASSERT_EQ(MqttFail::Silent, r.core.lastFail(0));
  const size_t n = r.connects.size();
  r.run(r.t.drop_retry_ms + 1000);       // a good dropped session would be retried by now
  EXPECT_EQ(n, r.connects.size());
  r.run(r.t.fail_cooldown_ms);           // the failed-connect cool-down has passed, the silent one (5 min) has not
  EXPECT_EQ(n, r.connects.size());
  r.run(5 * MIN);
  EXPECT_EQ(n + 1, r.connects.size());
}

TEST(MqttCoreProbe, TheFailureIsNamedSilent) {
  EXPECT_STREQ("silent", MqttCore::failName(MqttFail::Silent));
}


// ------------------------------------------------------------------ what the last browse returned

TEST(MqttCore, NoBrowseYetMeansNoCounts) {
  Rig r;
  r.disc(0, "alpha", 90);
  r.start();
  EXPECT_FALSE(r.core.lastBrowse().valid);
}

TEST(MqttCore, AnEmptyBrowseIsCountedAsZeroAnswers) {
  Rig r;
  r.disc(0, "alpha", 90);
  r.start();
  r.run(500);
  const MqttCore::BrowseCounts& b = r.core.lastBrowse();
  ASSERT_TRUE(b.valid);
  EXPECT_EQ(0, b.found); EXPECT_EQ(0, b.cand); EXPECT_EQ(0, b.full); EXPECT_EQ(0, b.site); EXPECT_EQ(0, b.addr); EXPECT_EQ(0, b.plain);
}

TEST(MqttCore, TheBrowseCountsSplitTheAnswersByWhatBecameOfThem) {
  Rig r;
  r.disc(0, "alpha", 90);
  r.responders = {{A1, 8883, true, "alpha"}, {A2, 8883, true, "alpha"},          // two candidates
                  {A3, 8883, true, "other"},                                     // wrong site
                  {ip(8, 8, 8, 8), 8883, true, "alpha"},                         // not a LAN address
                  {ip(100, 64, 0, 1), 8883, true, "alpha"},                      // not a LAN address
                  {A3, 1883, false, "alpha"}};                                   // plain service
  r.start();
  r.run(500);
  const MqttCore::BrowseCounts& b = r.core.lastBrowse();
  ASSERT_TRUE(b.valid);
  EXPECT_EQ(6, b.found); EXPECT_EQ(2, b.cand); EXPECT_EQ(1, b.site); EXPECT_EQ(2, b.addr); EXPECT_EQ(1, b.plain);
}

TEST(MqttCore, TheCountsAreOfTheLastBrowseOnly) {
  Rig r;
  r.disc(0, "alpha", 90); r.stat(1, "backup", 50);
  r.responders = {{A3, 8883, true, "other"}};
  r.start();
  r.run(500);
  EXPECT_EQ(1, r.core.lastBrowse().found);
  EXPECT_EQ(1, r.core.lastBrowse().site);
  EXPECT_EQ(r.browse_start + 200, r.core.lastBrowse().done_at) << "the age is counted from when the browse ended";
  const uint32_t first = r.core.lastBrowse().done_at;
  r.responders.clear();
  r.run(70000);   // past the rescan interval
  EXPECT_GE(r.browses, 2);
  EXPECT_EQ(0, r.core.lastBrowse().found);
  EXPECT_EQ(0, r.core.lastBrowse().site);
  EXPECT_EQ(r.browse_start + 200, r.core.lastBrowse().done_at);
  EXPECT_GE(r.core.lastBrowse().done_at - first, r.t.rescan_ms) << "done_at kept the first browse's time";
}

TEST(MqttCore, AnAnswerWithNoFreeCandidateSlotIsCountedAsFull) {
  Rig r;
  r.disc(0, "alpha", 90);
  r.outcome = [](uint8_t, uint32_t) { return MqttFail::Pin; };   // nothing connects, so every slot stays taken
  for (uint32_t a = 1; a <= MqttCore::MAX_CANDS + 2u; a++) r.responders.push_back({0x0A000000 + a, 8883, true, "alpha"});
  r.start();
  r.run(500);         // the first browse: no slot is visible yet, so later answers take the place of earlier ones
  r.run(r.t.rescan_ms);   // the second: every slot holds a candidate seen in the first, so two answers find none
  ASSERT_GE(r.browses, 2);
  const MqttCore::BrowseCounts& b = r.core.lastBrowse();
  ASSERT_TRUE(b.valid);
  EXPECT_EQ(MqttCore::MAX_CANDS + 2, b.found);
  EXPECT_EQ(MqttCore::MAX_CANDS, b.cand);
  EXPECT_EQ(2, b.full) << "an answer that found no slot fell into no bucket";
  EXPECT_EQ(0, b.addr); EXPECT_EQ(0, b.plain); EXPECT_EQ(0, b.site);
}

// ------------------------------------------------------------------ Backend beacon (Issue #27)

namespace {
// The Backend beacons every `period_s` while `beacon` is set; the rig feeds them as the platform layer would.
void runBeacons(Rig& r, uint32_t ms, uint32_t period_s, const bool& beacon) {
  uint32_t next = r.now;
  for (uint32_t e = r.now + ms; (int32_t)(r.now - e) < 0;) {
    if (beacon && (int32_t)(r.now - next) >= 0 && r.core.state() == MqttState::Connected) {
      r.core.onBeacon(r.now, period_s);
      next = r.now + period_s * 1000;
    }
    r.tick();
  }
}
}  // namespace

TEST(MqttCoreBeacon, ABeaconArmsTheWatchAndItsSilenceFailsOverAfterFivePeriods) {
  Rig r;
  twoBrokers(r);
  r.runUntilConnected();
  ASSERT_EQ(0, r.cur());
  EXPECT_FALSE(r.core.beaconArmed());
  bool beacon = true;
  runBeacons(r, 3 * MIN + 100, 60, beacon);   // beacons at 0, 1, 2 and 3 min
  EXPECT_TRUE(r.core.beaconArmed());
  EXPECT_EQ(5u * 60000u, r.core.beaconWindowMs());
  beacon = false;                        // the local broker is up, its link to the Backend is not
  const int before = r.disconnects;
  runBeacons(r, 4 * MIN + 50000, 60, beacon);
  EXPECT_EQ(before, r.disconnects);      // just under five periods since the last: not yet
  runBeacons(r, 20000, 60, beacon);
  EXPECT_EQ(before + 1, r.disconnects);  // five: silent
  EXPECT_EQ(MqttFail::Silent, r.core.lastFail(0));
  r.runUntilConnected();
  EXPECT_EQ(1, r.cur());
  EXPECT_FALSE(r.core.beaconArmed());    // a new session starts unarmed
}

TEST(MqttCoreBeacon, NoBeaconEverMeansNoWatchForADay) {
  Rig r;
  twoBrokers(r);
  r.run(24 * 60 * MIN);
  EXPECT_EQ(0, r.disconnects);
  EXPECT_FALSE(r.core.beaconArmed());
}

TEST(MqttCoreBeacon, ABeaconEveryPeriodKeepsTheSessionForADay) {
  Rig r;
  twoBrokers(r);
  r.runUntilConnected();
  bool beacon = true;
  runBeacons(r, 24 * 60 * MIN, 300, beacon);
  EXPECT_EQ(0, r.disconnects);
  EXPECT_EQ(0, r.cur());
}

TEST(MqttCoreBeacon, AnUpdateHoldsTheCountAndItRestartsAfter) {
  Rig r;
  twoBrokers(r);
  r.runUntilConnected();
  bool beacon = true;
  runBeacons(r, 2 * MIN, 60, beacon);
  beacon = false;
  r.core.setProbeHold(true);             // an image transfer holds the link for 10 minutes
  runBeacons(r, 10 * MIN, 60, beacon);
  EXPECT_EQ(0, r.disconnects);
  r.core.setProbeHold(false);
  runBeacons(r, 4 * MIN, 60, beacon);
  EXPECT_EQ(0, r.disconnects);           // the five periods count from the end of the hold
  runBeacons(r, 1 * MIN + 1000, 60, beacon);
  EXPECT_EQ(1, r.disconnects);
}

TEST(MqttCoreBeacon, TheStatedPeriodIsHeldToItsBounds) {
  Rig r;
  twoBrokers(r);
  r.runUntilConnected();
  r.core.onBeacon(r.now, 1);
  EXPECT_EQ(5u * 10000u, r.core.beaconWindowMs());       // 1 s is held to 10 s
  r.core.onBeacon(r.now, 86400);
  EXPECT_EQ(5u * 3600000u, r.core.beaconWindowMs());     // a day is held to an hour
}

TEST(MqttCoreBeacon, ZeroPeriodsTurnsItOff) {
  Rig r;
  r.t.beacon_periods = 0;
  twoBrokers(r);
  r.runUntilConnected();
  r.core.onBeacon(r.now, 60);
  EXPECT_FALSE(r.core.beaconArmed());
  r.run(60 * MIN);
  EXPECT_EQ(0, r.disconnects);
}

TEST(MqttCoreBeacon, ThePayloadNeedsAPeriodInRange) {
  auto ok = [](const char* s, uint32_t want) {
    uint32_t v = 0;
    return MqttCore::beaconPeriod((const uint8_t*)s, (unsigned)strlen(s), &v) && v == want;
  };
  auto bad = [](const char* s) {
    uint32_t v = 0;
    return !MqttCore::beaconPeriod((const uint8_t*)s, (unsigned)strlen(s), &v);
  };
  EXPECT_TRUE(ok("{\"v\":1,\"period_s\":300}", 300));
  EXPECT_TRUE(ok(" { \"period_s\" : 60 , \"ts\":1798000000 }\n", 60));
  EXPECT_TRUE(ok("{\"period_s\":86400}", 86400));
  EXPECT_TRUE(bad("{\"period_s\":0}"));
  EXPECT_TRUE(bad("{\"period_s\":86401}"));
  EXPECT_TRUE(bad("{\"period_s\":1234567}"));
  EXPECT_TRUE(bad("{\"period_s\":\"60\"}"));
  EXPECT_TRUE(bad("{\"period_s\":-5}"));
  EXPECT_TRUE(bad("{\"period_s\":60x}"));
  EXPECT_TRUE(bad("{\"v\":1}"));
  EXPECT_TRUE(bad("period_s:60"));
  EXPECT_TRUE(bad("{\"period_s\":60"));
  EXPECT_TRUE(bad(""));
  std::string big = "{\"period_s\":60,\"pad\":\"" + std::string(120, 'x') + "\"}";
  EXPECT_TRUE(bad(big.c_str()));
}

// The platform layer reads the clock for a beacon after the loop read it for the poll, so a beacon can be a little
// ahead of the next poll's `now`. That is a fresh beacon, not one from 49 days ago.
TEST(MqttCoreBeacon, ABeaconStampedJustAfterThePollsClockIsFresh) {
  Rig r;
  twoBrokers(r);
  r.runUntilConnected();
  r.core.onBeacon(r.now + 1, 10);
  r.act(r.core.poll(r.now));
  EXPECT_EQ(0, r.disconnects);
  EXPECT_TRUE(r.core.beaconArmed());
}
