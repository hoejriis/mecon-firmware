// Decision logic of the Wi-Fi controller (src/helpers/wifi/WifiCore.*), driven by a fake radio that behaves like the
// platform layer does: scans take 300 ms, a join takes 400 ms and ends in success, auth failure or not-found, and a
// link drops with the Wi-Fi task's "lost" notification. No real time, no platform.
#include <gtest/gtest.h>
#include <string.h>
#include <string>
#include <map>
#include <vector>
#include "helpers/wifi/WifiCore.h"

namespace {

struct Ap { std::string pwd; int8_t rssi; bool up; };

struct Rig {
  WifiProfiles prof;
  WifiTiming t;
  WifiCore core;
  std::map<std::string, Ap> aps;
  std::map<std::string, std::string> pwds;   // what the device would send for each SSID
  uint32_t now;
  std::vector<std::string> joins;            // SSID of every join attempt, in order
  std::vector<uint8_t> connects;             // profile of every Connect action
  // fake radio
  bool scan_running = false; uint32_t scan_end = 0;
  bool joining = false; uint32_t join_end = 0; std::string join_ssid;
  bool linked = false; std::string link_ssid;
  uint32_t scans = 0;
  bool scan_fails = false;    // a scan ends with the platform's "failed" instead of a result
  bool scan_silent = false;   // a scan never reports at all
  bool stale_drop = false;    // each join is preceded by a drop event from an attempt the driver started itself (IDF 5)
  bool wedged = false;        // the driver never completes a join (#787), until a stack restart ...
  bool restart_cures = true;  // ... unless the restart does not help either
  bool restart_blinds = false;  // after a restart the driver's scans find nothing (2026-12-11, #787) ...
  bool restart_fails_scans = false;  // ... or end with "failed"
  bool scan_empty = false;    // a scan completes with no networks at all
  uint32_t restarts = 0;      // Restart actions seen
  std::map<std::string, uint32_t> join_ms;   // per-SSID join time (default 400 ms)
  uint32_t late_auth_ms = 0;  // a failed join's auth failure is reported again this long after, naming its network
  uint32_t late_at = 0; std::string late_ssid;
  bool late_nameless = false;   // ... without naming its network (a platform that does not report it)

  explicit Rig(uint32_t start = 1000) : core(&prof, WifiTiming()), now(start) {}

  void profile(uint8_t i, const char* ssid, uint8_t prio, const char* pwd = "") {
    prof.setSsid(i, ssid); prof.setPwd(i, pwd); prof.setPriority(i, prio);
  }
  void ap(const char* ssid, const char* pwd = "", int8_t rssi = -50, bool up = true) { aps[ssid] = {pwd, rssi, up}; }
  void apDown(const char* ssid) { aps[ssid].up = false; }
  void apUp(const char* ssid) { aps[ssid].up = true; }
  void start() { core.configure(&prof, t); core.begin(now); }
  WifiState state() const { return core.state(); }
  const char* current() { uint8_t c = core.current(); return c == WifiCore::NONE ? "" : prof.ssid(c); }

  void act(WifiAction a) {
    switch (a.kind) {
      case WifiAction::Scan: scan_running = true; scan_end = now + 300; scans++; break;
      case WifiAction::Connect:
        connects.push_back(a.profile);
        joins.push_back(prof.ssid(a.profile));
        linked = false;   // joining drops the old link; the fake radio stays quiet about an intentional leave
        joining = true; join_ssid = prof.ssid(a.profile);
        join_end = now + (join_ms.count(join_ssid) ? join_ms[join_ssid] : 400);
        join_pwd = prof.pwd(a.profile);
        if (stale_drop) core.onDisconnected(now, WifiDrop::Other);   // reason 203, in the same instant as the join
        if (wedged) joining = false;   // the join never reports back
        break;
      case WifiAction::Restart:
        restarts++; joining = false; linked = false;
        if (restart_cures) wedged = false;
        if (restart_blinds) scan_empty = true;
        if (restart_fails_scans) scan_fails = true;
        break;
      case WifiAction::Disconnect: joining = false; linked = false; break;
      default: break;
    }
  }
  std::string join_pwd;

  void tick() {   // advance 100 ms
    now += 100;
    if (scan_running && !scan_silent && (int32_t)(now - scan_end) >= 0) {
      scan_running = false;
      if (scan_fails) core.scanFailed(now);
      else {
        if (!scan_empty) for (auto& kv : aps) if (kv.second.up) core.scanObserve(kv.first.c_str(), kv.second.rssi);
        core.scanDone(now);
      }
    }
    if (joining && (int32_t)(now - join_end) >= 0) {
      joining = false;
      auto it = aps.find(join_ssid);
      if (it == aps.end() || !it->second.up) core.onDisconnected(now, WifiDrop::NotFound);
      else if (!it->second.pwd.empty() && it->second.pwd != join_pwd) {
        core.onDisconnected(now, WifiDrop::AuthFailed, join_ssid.c_str());
        if (late_auth_ms) { late_at = now + late_auth_ms; late_ssid = join_ssid; }
      }
      else { linked = true; link_ssid = join_ssid; core.onConnected(now); }
    }
    if (late_at && (int32_t)(now - late_at) >= 0) { late_at = 0; core.onDisconnected(now, WifiDrop::AuthFailed, late_nameless ? nullptr : late_ssid.c_str()); }
    if (linked) {
      auto it = aps.find(link_ssid);
      if (it == aps.end() || !it->second.up) { linked = false; core.onDisconnected(now, WifiDrop::Other); }
    }
    act(core.poll(now));
  }
  void run(uint32_t ms) { for (uint32_t e = now + ms; (int32_t)(now - e) < 0;) tick(); }
};

}  // namespace

// ---- selection

TEST(WifiCore, JoinsTheHighestPriorityVisibleProfile) {
  Rig r;
  r.profile(0, "home", 50); r.profile(1, "office", 90); r.profile(2, "phone", 10);
  r.ap("home"); r.ap("office"); r.ap("phone");
  r.start(); r.run(3000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_STREQ("office", r.current());
}

TEST(WifiCore, AHigherPriorityProfileThatIsNotVisibleIsSkipped) {
  Rig r;
  r.profile(0, "home", 50); r.profile(1, "office", 90);
  r.ap("home");   // office is not there
  r.start(); r.run(3000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_STREQ("home", r.current());
}

TEST(WifiCore, EqualPrioritiesGoToTheLowerProfileNumber) {
  Rig r;
  r.profile(0, "a", 50); r.profile(1, "b", 50); r.profile(2, "c", 50);
  r.ap("a"); r.ap("b"); r.ap("c");
  r.start(); r.run(3000);
  EXPECT_STREQ("a", r.current());
}

TEST(WifiCore, ProfileZeroFallsBackToTheBuildTimeNetwork) {
  Rig r;
  r.prof.build_ssid = "buildnet";
  r.ap("buildnet");
  r.start(); r.run(3000);
  EXPECT_STREQ("buildnet", r.current());
}

TEST(WifiCore, NoProfileMeansNoScanning) {
  Rig r;
  r.start(); r.run(60000);
  EXPECT_EQ(WifiState::Idle, r.state());
  EXPECT_EQ(0u, r.scans);
}

// ---- failover

TEST(WifiCore, WrongPasswordFailsOverToTheNextVisibleProfile) {
  Rig r;
  r.profile(0, "home", 90, "wrong-pw-fake"); r.profile(1, "office", 50, "office-pw-fake");
  r.ap("home", "right-pw-fake"); r.ap("office", "office-pw-fake");
  r.start(); r.run(5000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_STREQ("office", r.current());
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(0));
  EXPECT_EQ(WifiFail::None, r.core.lastFail(1));
}

TEST(WifiCore, AWrongPasswordIsNotRetriedEveryMinuteButBacksOffEscalating) {
  Rig r;
  r.profile(0, "home", 90, "wrong-pw-fake"); r.profile(1, "office", 50);
  r.ap("home", "right-pw-fake"); r.ap("office");
  r.start();
  r.run(3600000);   // an hour on the lower profile
  uint32_t home_tries = 0;
  for (auto& j : r.joins) if (j == "home") home_tries++;
  EXPECT_GE(home_tries, 2u);   // it is tried again (the password may have been fixed on the access point) ...
  EXPECT_LE(home_tries, 8u);   // ... but not every upgrade scan: 120 s doubling to 1 h
  EXPECT_STREQ("office", r.current());
}

TEST(WifiCore, NotFoundAtJoinMovesOn) {
  Rig r;
  r.profile(0, "gone", 90); r.profile(1, "here", 50);
  r.ap("gone"); r.ap("here");
  r.start();
  r.run(600);        // scan done: both visible, "gone" chosen and the join under way
  r.apDown("gone");  // vanishes between the scan and the join
  r.run(4000);
  EXPECT_STREQ("here", r.current());
  EXPECT_EQ(WifiFail::NotFound, r.core.lastFail(0));
}

// ESP-IDF 5: a join is preceded by a drop event from an attempt it supersedes, and the link comes up right after. The
// drop must not count: counting it cooled the profile down and delayed the first link by ~17 s on v4test.
TEST(WifiCore, ADropReportedAsTheJoinStartsDoesNotCountWhenTheLinkFollows) {
  Rig r;
  r.stale_drop = true;
  r.profile(0, "home", 50);
  r.ap("home");
  r.start(); r.run(3000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_STREQ("home", r.current());
  EXPECT_EQ(1u, r.joins.size()) << "linked on the first join";
  EXPECT_EQ(WifiFail::None, r.core.lastFail(0));
}

// The driver can report a failed join again after the next profile's join has started (seen on a V3: a wrong password
// on the first profile, then the good second one charged with `auth`). A drop that names another network is not the
// current attempt's.
TEST(WifiCore, ALateFailureOfThePreviousProfileIsNotChargedToTheNextOne) {
  Rig r;
  r.profile(0, "home", 100, "wrong"); r.profile(1, "office", 50, "right");
  r.ap("home", "secret"); r.ap("office", "right");
  r.join_ms["office"] = 3000;   // a slow join: the late report lands inside it, and the settle time ends before it
  r.late_auth_ms = 1500;
  r.start(); r.run(8000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_STREQ("office", r.current());
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(0));
  EXPECT_EQ(WifiFail::None, r.core.lastFail(1));
}

// Two profiles of one network, the higher one with a wrong passphrase (Issue #144): the driver's late report of that
// failure names the same network as the right profile's join, and charging it there cooled both down.
TEST(WifiCore, ALateFailureOfAnotherProfileOfTheSameNetworkIsNotChargedToTheNextOne) {
  Rig r;
  r.profile(0, "home", 20, "right"); r.profile(9, "home", 255, "wrong");
  r.ap("home", "right");
  r.join_ms["home"] = 3000;
  r.late_auth_ms = 1500;
  r.start(); r.run(15000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_EQ(0, r.core.current());
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(9));
  EXPECT_EQ(WifiFail::None, r.core.lastFail(0));
}

// ... but a real failure of the second profile of that network, reported after the late window, still counts.
TEST(WifiCore, AWrongPassphraseOnBothProfilesOfOneNetworkFailsBoth) {
  Rig r;
  r.profile(0, "home", 20, "also-wrong"); r.profile(9, "home", 255, "wrong");
  r.ap("home", "right");
  r.join_ms["home"] = 3500;   // past the late window
  r.start(); r.run(20000);
  EXPECT_NE(WifiState::Connected, r.state());
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(9));
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(0));
}

// ... and the skip ends with a link: once a profile of that network has joined, a later auth failure of it (the network's
// passphrase changed) is its own and is charged at once, not waited out as a 20 s timeout.
TEST(WifiCore, AfterALinkAnEarlyAuthFailureOfTheSameNetworkCounts) {
  Rig r;
  r.profile(0, "home", 20, "right"); r.profile(9, "home", 255, "wrong");
  r.ap("home", "right");
  r.start(); r.run(15000);
  ASSERT_EQ(WifiState::Connected, r.state());
  ASSERT_EQ(0, r.core.current());
  ASSERT_EQ(WifiFail::AuthFailed, r.core.lastFail(9));
  r.aps["home"].pwd = "changed";   // the network's passphrase changes, and the link drops
  r.apDown("home"); r.run(500);
  r.aps["home"].up = true;
  r.run(8000);
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(0)) << "charged on the failed join, well before the join timeout";
}

// The same-network rule is only for the same network: an auth failure that names no network, early in the join of a
// profile of another network, may be that join's own and still counts.
TEST(WifiCore, AnUnnamedEarlyAuthFailureOnAnotherNetworksJoinStillCounts) {
  Rig r;
  r.profile(0, "office", 20, "right"); r.profile(9, "home", 255, "wrong");
  r.ap("home", "secret"); r.ap("office", "right");
  r.join_ms["office"] = 3000;
  r.late_auth_ms = 1500; r.late_nameless = true;
  r.start(); r.run(6000);
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(9));
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(0));
}

// A drop that names the network being joined still counts.
TEST(WifiCore, AFailureNamingTheCurrentNetworkStillCounts) {
  Rig r;
  r.profile(0, "home", 100, "wrong"); r.profile(1, "office", 50, "right");
  r.ap("home", "secret"); r.ap("office", "right");
  r.start(); r.run(8000);
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(0)) << "charged with its own SSID";
  EXPECT_STREQ("office", r.current());
}

// A drop with no link after it is still a failure, counted once the settle time has passed.
TEST(WifiCore, ADropWhileJoiningCountsWhenNoLinkFollows) {
  Rig r;
  r.profile(0, "gone", 90); r.profile(1, "here", 50);
  r.ap("gone"); r.ap("here");
  r.start();
  r.run(600);                                  // "gone" chosen, the join under way
  r.joining = false;                           // the radio reports a drop and nothing else
  r.core.onDisconnected(r.now, WifiDrop::Other);
  r.run(500);
  EXPECT_EQ(WifiState::Connecting, r.state()) << "not counted inside the settle time";
  EXPECT_EQ(WifiFail::None, r.core.lastFail(0));
  r.run(4000);
  EXPECT_EQ(WifiFail::Other, r.core.lastFail(0));
  EXPECT_STREQ("here", r.current());
}

TEST(WifiCore, JoinTimeoutMovesOnAndCoolsTheProfileDown) {
  Rig r;
  r.profile(0, "slow", 90); r.profile(1, "ok", 50);
  r.ap("slow"); r.ap("ok");
  r.start();
  r.run(400);
  r.joining = false;   // the join never reports back
  r.run(25000);
  EXPECT_STREQ("ok", r.current());
  EXPECT_EQ(WifiFail::Timeout, r.core.lastFail(0));
}

TEST(WifiCore, FailsOverWhenTheNetworkDisappears) {
  Rig r;
  r.profile(0, "home", 90); r.profile(1, "phone", 10);
  r.ap("home"); r.ap("phone");
  r.start(); r.run(3000);
  ASSERT_STREQ("home", r.current());
  r.apDown("home");
  r.run(6000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_STREQ("phone", r.current());
}

TEST(WifiCore, RepeatedQuickDropsPutTheProfileInCooldown) {
  Rig r;
  r.profile(0, "flaky", 90); r.profile(1, "steady", 10);
  r.ap("flaky"); r.ap("steady");
  r.start(); r.run(3000);
  ASSERT_STREQ("flaky", r.current());
  for (int k = 0; k < 4 && strcmp(r.current(), "steady") != 0; k++) {
    r.run(3000);
    r.linked = false;   // the link drops again and again, well before the stable time
    if (r.core.state() == WifiState::Connected) r.core.onDisconnected(r.now, WifiDrop::Other);
  }
  r.run(5000);
  EXPECT_STREQ("steady", r.current());
  EXPECT_EQ(WifiFail::Disconnects, r.core.lastFail(0));
}

TEST(WifiCore, ALongLinkResetsTheDropCount) {
  Rig r;
  r.profile(0, "home", 90); r.profile(1, "other", 10);
  r.ap("home"); r.ap("other");
  r.start(); r.run(3000);
  auto drop = [&r]() { r.linked = false; r.core.onDisconnected(r.now, WifiDrop::Other); r.run(4000); };
  for (int k = 0; k < 4; k++) {   // two quick drops, then a good long link, over and over: never three in a row
    r.run(3000); drop();
    r.run(3000); drop();
    r.run(60000); drop();
    ASSERT_STREQ("home", r.current()) << "round " << k;
  }
  EXPECT_EQ(WifiFail::None, r.core.lastFail(0));
}

// ---- return to a better profile

TEST(WifiCore, ReturnsToAHigherPriorityProfileOnlyAfterTheHoldDown) {
  Rig r;
  r.profile(0, "home", 90); r.profile(1, "phone", 10);
  r.ap("phone");   // home is away
  r.start(); r.run(3000);
  ASSERT_STREQ("phone", r.current());
  r.apUp("home");
  r.run(100000);   // seen, but not yet for the 120 s
  EXPECT_STREQ("phone", r.current());
  r.run(100000);
  EXPECT_STREQ("home", r.current());
  EXPECT_EQ(2u, r.joins.size());   // phone, then home: exactly one switch
}

TEST(WifiCore, ANetworkThatFlickersNeverGetsTheHoldDownAndCausesNoSwitch) {
  Rig r;
  r.profile(0, "home", 90); r.profile(1, "phone", 10);
  r.ap("phone");
  r.start(); r.run(3000);
  for (int k = 0; k < 30; k++) {   // visible for one scan, gone for the next, for an hour
    r.apUp("home");  r.run(60000);
    r.apDown("home"); r.run(60000);
  }
  EXPECT_STREQ("phone", r.current());
  EXPECT_EQ(1u, r.joins.size());   // the initial join and not one more
}

TEST(WifiCore, NoUpgradeScansWhileOnTheBestProfile) {
  Rig r;
  r.profile(0, "home", 90); r.profile(1, "phone", 10);
  r.ap("home"); r.ap("phone");
  r.start(); r.run(3000);
  uint32_t before = r.scans;
  r.run(3600000);
  EXPECT_EQ(before, r.scans);
  EXPECT_EQ(1u, r.joins.size());
}

TEST(WifiCore, ASwitchUpThatFailsFallsBackAndDoesNotFlap) {
  Rig r;
  r.profile(0, "home", 90, "wrong-pw-fake"); r.profile(1, "phone", 10);
  r.ap("phone");
  r.start(); r.run(3000);
  r.ap("home", "right-pw-fake");   // appears, but our password for it is wrong
  r.run(3600000);
  EXPECT_STREQ("phone", r.current());
  uint32_t home_tries = 0;
  for (auto& j : r.joins) if (j == "home") home_tries++;
  EXPECT_LE(home_tries, 6u);
}

// ---- a scan that fails

TEST(WifiCore, AFailedScanJoinsTheHighestPriorityProfileDirectly) {
  Rig r;
  r.profile(0, "lo", 10); r.profile(1, "hi", 90);
  r.ap("lo"); r.ap("hi");
  r.scan_fails = true;
  r.start(); r.run(5000);
  EXPECT_EQ(WifiState::Connected, r.state());
  ASSERT_EQ(1u, r.joins.size());
  EXPECT_EQ("hi", r.joins[0]);
}

TEST(WifiCore, AScanThatNeverReportsEndsAtTheTimeoutAndJoinsDirectly) {
  Rig r;
  r.profile(0, "net", 50);
  r.ap("net");
  r.scan_silent = true;
  r.start(); r.run(r.t.scan_timeout_ms - 1000);
  EXPECT_EQ(WifiState::Scanning, r.state());
  EXPECT_TRUE(r.joins.empty());
  r.run(3000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_EQ(1u, r.joins.size());
}

TEST(WifiCore, ABlindJoinThatMissesMovesOnToTheNextProfile) {
  Rig r;
  r.profile(0, "lo", 10); r.profile(1, "hi", 90);
  r.ap("lo");   // "hi" is not there
  r.scan_fails = true;
  r.start(); r.run(10000);
  EXPECT_EQ(WifiState::Connected, r.state());
  ASSERT_EQ(2u, r.joins.size());
  EXPECT_EQ("hi", r.joins[0]);
  EXPECT_EQ("lo", r.joins[1]);
}

TEST(WifiCore, ABlindJoinThatMissesIsNotRepeatedAtOnce) {
  Rig r;
  r.profile(0, "gone", 50);
  r.scan_fails = true;
  r.start(); r.run(12000);
  EXPECT_EQ(1u, r.joins.size());   // cooling for 15 s: the second backoff round has nothing to try
  r.run(120000);
  EXPECT_GE(r.joins.size(), 2u);   // but it is tried again later, not given up on
  EXPECT_LT(r.joins.size(), 12u);
}

TEST(WifiCore, AFailedUpgradeScanKeepsTheLinkAndGuessesNothing) {
  Rig r;
  r.profile(0, "lo", 10); r.profile(1, "hi", 90);
  r.ap("lo");
  r.start(); r.run(10000);
  ASSERT_EQ(WifiState::Connected, r.state());
  r.scan_fails = true;
  r.ap("hi");
  r.run(400000);
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_EQ(1u, r.joins.size());
  EXPECT_STREQ("lo", r.current());
}

TEST(WifiCore, TheScanAfterAFailedOneIsTrustedAgain) {
  Rig r;
  r.profile(0, "lo", 10); r.profile(1, "hi", 90);
  r.ap("lo");
  r.scan_fails = true;
  r.start(); r.run(10000);
  ASSERT_EQ(WifiState::Connected, r.state());
  ASSERT_STREQ("lo", r.current());
  r.scan_fails = false;
  r.ap("hi");
  r.run(400000);   // upgrade scans see "hi" for the whole hold-down time
  EXPECT_STREQ("hi", r.current());
}

TEST(WifiCore, AFailedScanStillSkipsAProfileWithAWrongPassword) {
  Rig r;
  r.profile(0, "lo", 10); r.profile(1, "hi", 90, "wrong-pw-fake");
  r.ap("lo"); r.ap("hi", "right-pw-fake");
  r.scan_fails = true;
  r.start(); r.run(10000);
  EXPECT_STREQ("lo", r.current());
  ASSERT_EQ(2u, r.joins.size());
  EXPECT_EQ("hi", r.joins[0]);
}

// ---- nothing reachable

TEST(WifiCore, BacksOffDoublingToACapWhenNothingIsReachable) {
  Rig r;
  r.profile(0, "nowhere", 50);
  r.start();
  r.run(3600000);
  EXPECT_NE(WifiState::Connected, r.state());
  // 5 s, 10 s, ... capped at 300 s: well under 40 scans in an hour, well over 10
  EXPECT_LT(r.scans, 40u);
  EXPECT_GT(r.scans, 10u);
}

TEST(WifiCore, ConnectsAsSoonAsANetworkAppearsAfterBackingOff) {
  Rig r;
  r.profile(0, "late", 50);
  r.start(); r.run(600000);
  ASSERT_NE(WifiState::Connected, r.state());
  r.ap("late");
  r.run(400000);   // longer than the backoff cap
  EXPECT_EQ(WifiState::Connected, r.state());
}

// ---- why a board is in backoff (Issue #52)

static void runToBackoff(Rig& r, uint32_t limit = 60000) {
  for (uint32_t e = r.now + limit; r.state() != WifiState::Backoff && (int32_t)(r.now - e) < 0;) r.tick();
}

TEST(WifiBackoffWhy, AWrongPasswordReadsCoolingWithTheAuthFailureOfThatProfile) {
  Rig r;
  r.profile(0, "other", 10); r.profile(1, "home", 90, "wrong-pw-fake");
  r.ap("home", "right-pw-fake", -61);
  r.start(); runToBackoff(r);
  ASSERT_EQ(WifiState::Backoff, r.state());
  EXPECT_EQ(WifiWhy::Cooling, r.core.backoffWhy());
  EXPECT_EQ(1, r.core.lastFailProfile());
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(r.core.lastFailProfile()));
  EXPECT_TRUE(r.core.scanKnown());
  EXPECT_TRUE(r.core.lastScanOk());
  EXPECT_EQ(1u, r.core.lastScanHeard());
  EXPECT_TRUE(r.core.visible(1));
  EXPECT_FALSE(r.core.visible(0));
  EXPECT_EQ(-61, r.core.rssiOf(1));
}

TEST(WifiBackoffWhy, AnAccessPointThatIsOffReadsNoneHeardWithAnEmptyScan) {
  Rig r;
  r.profile(0, "home", 50);
  r.ap("home"); r.apDown("home");
  r.ap("neighbour");
  r.start(); runToBackoff(r);
  ASSERT_EQ(WifiState::Backoff, r.state());
  EXPECT_EQ(WifiWhy::NoneHeard, r.core.backoffWhy());
  EXPECT_TRUE(r.core.lastScanOk());
  EXPECT_EQ(1u, r.core.lastScanHeard());   // the neighbour's network is counted, never named
  EXPECT_FALSE(r.core.visible(0));
  EXPECT_EQ(WifiCore::NONE, r.core.lastFailProfile());   // nothing was tried
}

TEST(WifiBackoffWhy, TheNextAttemptCountsDownToTheScan) {
  Rig r;
  r.profile(0, "nowhere", 50);
  r.start(); runToBackoff(r);
  ASSERT_EQ(WifiState::Backoff, r.state());
  uint32_t first = r.core.nextTryMs(r.now);
  uint32_t age = r.core.lastScanAgeMs(r.now);
  EXPECT_GT(first, 0u);
  EXPECT_LE(first, r.t.backoff_min_ms);
  r.run(1000);
  EXPECT_EQ(first - 1000, r.core.nextTryMs(r.now));
  EXPECT_EQ(age + 1000, r.core.lastScanAgeMs(r.now));
}

TEST(WifiBackoffWhy, OutsideBackoffThereIsNoWhyAndNoNextAttempt) {
  Rig r;
  r.profile(0, "home", 50); r.ap("home");
  r.start(); r.run(5000);
  ASSERT_EQ(WifiState::Connected, r.state());
  EXPECT_EQ(WifiWhy::None, r.core.backoffWhy());
  EXPECT_EQ(0u, r.core.nextTryMs(r.now));
}

TEST(WifiBackoffWhy, AFailedScanIsRecordedAsFailedWithNothingHeard) {
  Rig r;
  r.profile(0, "home", 50, "wrong-pw-fake"); r.ap("home", "right-pw-fake");
  r.scan_fails = true;
  r.start(); runToBackoff(r);
  ASSERT_EQ(WifiState::Backoff, r.state());
  EXPECT_TRUE(r.core.scanKnown());
  EXPECT_FALSE(r.core.lastScanOk());
  EXPECT_EQ(0u, r.core.lastScanHeard());
}

TEST(WifiBackoffWhy, NoScanHasEndedBeforeTheFirst) {
  Rig r;
  r.profile(0, "home", 50);
  r.start();
  EXPECT_FALSE(r.core.scanKnown());
  EXPECT_EQ(0u, r.core.lastScanAgeMs(r.now + 5000));
}

TEST(WifiBackoffWhy, EditingTheFailedProfileForgetsItsFailure) {
  Rig r;
  r.profile(0, "home", 90, "wrong-pw-fake"); r.ap("home", "right-pw-fake");
  r.start(); runToBackoff(r);
  ASSERT_EQ(0, r.core.lastFailProfile());
  r.core.profileChanged(r.now, 0, true);
  EXPECT_EQ(WifiCore::NONE, r.core.lastFailProfile());
}

TEST(WifiBackoffWhy, TheLatestFailureIsTheOneShown) {
  Rig r;
  r.profile(0, "a", 90, "wrong-pw-fake"); r.profile(1, "b", 50, "wrong-pw-fake");
  r.ap("a", "right-pw-fake"); r.ap("b", "right-pw-fake");
  r.start(); runToBackoff(r);
  ASSERT_EQ(WifiState::Backoff, r.state());
  EXPECT_EQ(1, r.core.lastFailProfile());   // a failed first, then b
}

TEST(WifiCore, TheBackoffRestartsSmallAfterASuccessfulJoin) {
  Rig r;
  r.profile(0, "net", 50);
  r.start(); r.run(200000);        // backoff has grown
  r.ap("net"); r.run(400000);
  ASSERT_EQ(WifiState::Connected, r.state());
  r.apDown("net"); r.run(2000);
  r.apUp("net");
  r.run(20000);                     // a fresh, short backoff, not the grown one
  EXPECT_EQ(WifiState::Connected, r.state());
}

// ---- editing profiles

TEST(WifiCore, EditingTheProfileInUseRejoinsAtOnce) {
  Rig r;
  r.profile(0, "old", 50); r.ap("old"); r.ap("new");
  r.start(); r.run(3000);
  ASSERT_STREQ("old", r.current());
  r.prof.setSsid(0, "new");
  r.core.profileChanged(r.now, 0, true);
  r.run(4000);
  EXPECT_STREQ("new", r.current());
}

TEST(WifiCore, ChangingAPriorityDoesNotDropTheLinkButLooksForTheNewBest) {
  Rig r;
  r.profile(0, "a", 90); r.profile(1, "b", 10);
  r.ap("a"); r.ap("b", "", -50, false);
  r.start(); r.run(3000);
  ASSERT_STREQ("a", r.current());
  r.apUp("b");
  r.prof.setPriority(1, 200);
  r.core.profileChanged(r.now, 1, false);
  EXPECT_STREQ("a", r.current());   // not dropped by the edit itself
  r.run(300000);
  EXPECT_STREQ("b", r.current());   // switched after the hold-down
}

TEST(WifiCore, ClearingEveryProfileDropsTheLinkAndStopsScanning) {
  Rig r;
  r.profile(0, "net", 50); r.ap("net");
  r.start(); r.run(3000);
  ASSERT_EQ(WifiState::Connected, r.state());
  r.prof.clear(0);
  r.core.profileChanged(r.now, 0, true);
  r.run(1000);
  EXPECT_EQ(WifiState::Idle, r.state());
  EXPECT_FALSE(r.linked);
  uint32_t scans = r.scans;
  r.run(600000);
  EXPECT_EQ(scans, r.scans);
}

TEST(WifiCore, EditingAProfileForgetsItsCooldown) {
  Rig r;
  r.profile(0, "home", 90, "wrong-pw-fake"); r.profile(1, "phone", 10);
  r.ap("home", "right-pw-fake"); r.ap("phone");
  r.start(); r.run(5000);
  ASSERT_STREQ("phone", r.current());
  r.prof.setPwd(0, "right-pw-fake");
  r.core.profileChanged(r.now, 0, true);
  r.run(30000);   // well inside the 120 s cooldown the failed password had earned, and inside the hold-down
  EXPECT_STREQ("home", r.current());
}

// ---- ten profiles, and the clock wrapping

TEST(WifiCore, TenProfilesAreUsable) {
  Rig r;
  for (uint8_t i = 0; i < 10; i++) {
    std::string n = "net" + std::to_string(i);
    r.profile(i, n.c_str(), 10 + i);
    if (i == 3) r.ap(n.c_str());   // only one of the ten exists
  }
  r.start(); r.run(3000);
  EXPECT_STREQ("net3", r.current());
}

TEST(WifiCore, WorksAcrossTheMillisWrap) {
  Rig r(0xFFFFFFFFu - 20000);
  r.profile(0, "home", 90); r.profile(1, "phone", 10);
  r.ap("phone");
  r.start(); r.run(3000);
  ASSERT_STREQ("phone", r.current());
  r.apUp("home");
  r.run(300000);   // crosses 2^32
  EXPECT_STREQ("home", r.current());
}

// ---- status

TEST(WifiCore, ReportsTimeOnTheCurrentNetworkAndTheLastFailurePerProfile) {
  Rig r;
  r.profile(0, "home", 90, "wrong-pw-fake"); r.profile(1, "phone", 10);
  r.ap("home", "right-pw-fake"); r.ap("phone");
  r.start(); r.run(5000);
  uint32_t t0 = r.core.connectedMs(r.now);
  r.run(10000);
  EXPECT_GE(r.core.connectedMs(r.now) - t0, 9900u);
  EXPECT_EQ(WifiFail::AuthFailed, r.core.lastFail(0));
  EXPECT_STREQ("auth", WifiCore::failName(r.core.lastFail(0)));
  EXPECT_STREQ("connected", WifiCore::stateName(r.state()));
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// ---- a driver that stops joining (#787: after an access point reboot, joins timed out until the device rebooted)

TEST(WifiCore, AJoinThatKeepsTimingOutWithTheNetworkInViewRestartsTheStack) {
  Rig r;
  r.profile(0, "home", 90);
  r.ap("home");
  r.start(); r.run(3000);
  ASSERT_EQ(WifiState::Connected, r.state());
  r.apDown("home"); r.wedged = true;   // the access point reboots, and the driver is left unable to join
  r.run(60000);
  r.apUp("home");
  r.run(30 * 60000);
  EXPECT_EQ(1u, r.restarts) << "one restart after three timeouts with the network in view";
  EXPECT_EQ(WifiState::Connected, r.state()) << "the restarted stack joins";
  EXPECT_FALSE(r.core.rebootWanted());
  EXPECT_EQ(0u, r.core.stackRestarts()) << "a link ends the count";
}

TEST(WifiCore, WhenRestartsDoNotHelpTheCoreAsksForAReboot) {
  Rig r;
  r.t.reboot_after_ms = 20 * 60000;
  r.profile(0, "home", 90);
  r.ap("home");
  r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(10 * 60000);
  EXPECT_GE(r.restarts, 1u);
  EXPECT_FALSE(r.core.rebootWanted()) << "not before reboot_after_ms from the first timeout";
  r.run(20 * 60000);
  EXPECT_TRUE(r.core.rebootWanted());
}

TEST(WifiCore, ANetworkThatIsAwayNeverRestartsOrReboots) {
  Rig r;
  r.profile(0, "home", 90);
  r.ap("home", "", -50, false);   // never in view: a device away from its network
  r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(3 * 3600 * 1000u);
  EXPECT_EQ(0u, r.restarts);
  EXPECT_FALSE(r.core.rebootWanted());
}

TEST(WifiCore, BlindJoinsCountTowardsARestartEvenWithOneProfile) {   // was the opposite before #833
  Rig r;
  r.profile(0, "home", 90);
  r.ap("home");
  r.scan_fails = true;   // every join is a blind one: a driver that cannot scan is the stuck driver
  r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(3 * 3600 * 1000u);
  EXPECT_GE(r.restarts, 1u);
  EXPECT_TRUE(r.core.rebootWanted());
}

TEST(WifiCore, TheNetworkGoingAwayBeforeARestartEndsTheCount) {
  Rig r;
  r.profile(0, "home", 90);
  r.ap("home");
  r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(30000);               // one timeout in view, no restart yet
  ASSERT_EQ(0u, r.restarts);
  r.apDown("home");
  r.run(60 * 60000);          // a scan sees nothing: the count ends, and the device away from home never reboots
  EXPECT_EQ(0u, r.restarts);
  EXPECT_FALSE(r.core.rebootWanted());
}

TEST(WifiCore, AnAbsenceBeforeARestartStartsTheRebootClockAfresh) {
  // One timeout in view, then the network is away for longer than reboot_after_ms. When it comes back wedged, the
  // reboot clock must start at the new first timeout, not at the one before the absence. A long clock, so the return's
  // own timeouts (scans up to backoff_max_ms apart) stay inside it.
  Rig r;
  r.t.reboot_after_ms = 30 * 60000;
  r.profile(0, "home", 90);
  r.ap("home");
  r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(30000);
  ASSERT_EQ(0u, r.restarts);
  r.apDown("home");
  r.run(35 * 60000);
  r.apUp("home");
  for (int k = 0; k < 30 * 60 && r.restarts == 0; k++) r.run(1000);
  ASSERT_EQ(1u, r.restarts);
  EXPECT_FALSE(r.core.rebootWanted()) << "the clock restarted with the network's return";
}

// 2026-12-11: after an access point restart, a board's stack restart left it unable to see the network it had just
// failed to join. On v0.4.9 the empty scans ended the count and the reboot never came; five boards stayed offline.
TEST(WifiCore, AfterARestartScansThatSeeNothingDoNotEndTheCount) {
  Rig r;
  r.profile(0, "home", 90);
  r.ap("home");
  r.start(); r.run(3000);
  ASSERT_EQ(WifiState::Connected, r.state());
  r.apDown("home"); r.wedged = true; r.restart_cures = false; r.restart_blinds = true;
  r.run(60000);
  r.apUp("home");
  for (int k = 0; k < 30 * 60 && r.restarts == 0; k++) r.run(1000);   // until the timeouts in view restart the stack
  ASSERT_EQ(1u, r.restarts);
  EXPECT_FALSE(r.core.rebootWanted()) << "not before reboot_after_ms";
  EXPECT_EQ(WifiState::Backoff == r.state() || WifiState::Scanning == r.state() || WifiState::Connecting == r.state(), true);
  r.run(r.t.reboot_after_ms);
  EXPECT_TRUE(r.core.rebootWanted()) << "the restarted stack never saw the network again: only a reboot helps";
}

TEST(WifiCore, AfterARestartFailedScansDoNotStopTheReboot) {
  Rig r;
  r.profile(0, "home", 90);
  r.ap("home");
  r.wedged = true; r.restart_cures = false; r.restart_fails_scans = true;
  r.start();
  r.run(5 * 60000);
  ASSERT_EQ(1u, r.restarts);
  r.run(r.t.reboot_after_ms);
  EXPECT_TRUE(r.core.rebootWanted()) << "blind joins after a restart keep the clock running";
}

TEST(WifiCore, TheRebootClockRunsWithoutFurtherTimeouts) {
  Rig r;
  r.profile(0, "home", 90);
  r.ap("home");
  r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(5 * 60000);
  ASSERT_EQ(1u, r.restarts);
  r.apDown("home");           // after the restart the network goes quiet: no join is ever tried again
  r.run(r.t.reboot_after_ms);
  EXPECT_TRUE(r.core.rebootWanted());
}

TEST(WifiCore, ALinkAfterARestartEndsTheCount) {
  Rig r;
  r.profile(0, "home", 90);
  r.ap("home");
  r.wedged = true; r.restart_cures = false; r.restart_blinds = true;
  r.start();
  r.run(5 * 60000);
  ASSERT_EQ(1u, r.restarts);
  r.wedged = false; r.scan_empty = false;   // the driver recovers by itself
  r.run(3 * 60000);
  ASSERT_EQ(WifiState::Connected, r.state());
  r.run(r.t.reboot_after_ms);
  EXPECT_FALSE(r.core.rebootWanted());
  EXPECT_EQ(0u, r.core.stackRestarts());
}

TEST(WifiCore, NoRebootWithoutARestartFirst) {
  Rig r;
  r.t.restart_after_timeouts = 255;   // timeouts in view, but never enough for a restart
  r.profile(0, "home", 90);
  r.ap("home");
  r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(3 * r.t.reboot_after_ms);
  EXPECT_EQ(0u, r.restarts);
  EXPECT_FALSE(r.core.rebootWanted()) << "a reboot is the step after a restart that did not help, never the first";
}

TEST(WifiCore, TheDefaultRebootComesTenMinutesAfterTheFirstTimeout) {
  EXPECT_EQ(600000u, WifiTiming().reboot_after_ms);
}

// ---- blind joins when scans fail (#833)

TEST(WifiCore, BlindJoinsRotateAndCountTowardTheRestartAndTheReboot) {
  Rig r;
  r.profile(0, "home", 100); r.profile(1, "office", 50);
  r.ap("home"); r.ap("office");
  r.scan_fails = true;
  r.wedged = true; r.restart_cures = false;   // blind joins never complete
  r.start();
  r.run(10 * 60000);
  ASSERT_GE(r.connects.size(), 4u);
  for (size_t i = 0; i < r.connects.size(); i++) EXPECT_EQ(i % 2, (size_t)r.connects[i]) << "attempt " << i;
  EXPECT_GE(r.restarts, 1u) << "three blind timeouts restart the stack";
  EXPECT_FALSE(r.core.rebootWanted()) << "not before reboot_after_ms from the first timeout";
  r.run(r.t.reboot_after_ms);
  EXPECT_TRUE(r.core.rebootWanted());
}

TEST(WifiCore, TheThirdBlindTimeoutIsTheOneThatRestarts) {
  Rig r;
  r.profile(0, "home", 100); r.profile(1, "office", 50);
  r.scan_fails = true; r.wedged = true; r.restart_cures = false;
  r.start();
  while (r.restarts == 0 && r.now < 3600000) r.tick();
  ASSERT_EQ(1u, r.restarts);
  EXPECT_EQ(3u, r.connects.size());
}

TEST(WifiCore, ABlindRoundStartsOverAtTheTopWhenEveryProfileHadItsTry) {
  Rig r;
  r.profile(0, "home", 100); r.profile(1, "office", 50); r.profile(2, "phone", 10);
  r.scan_fails = true; r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(20 * 60000);
  ASSERT_GE(r.connects.size(), 6u);
  for (size_t i = 0; i < 6; i++) EXPECT_EQ(i % 3, (size_t)r.connects[i]) << "attempt " << i;
}

TEST(WifiCore, AScanThatRanAndSawNothingStillEndsTheCountBeforeARestart) {
  Rig r;
  r.profile(0, "home", 100); r.profile(1, "office", 50);
  r.ap("home"); r.ap("office");
  r.scan_empty = true;   // scans complete and see nothing: the device is away
  r.wedged = true; r.restart_cures = false;
  r.start();
  r.run(2 * r.t.reboot_after_ms);
  EXPECT_EQ(0u, r.restarts);
  EXPECT_FALSE(r.core.rebootWanted());
}

TEST(WifiCore, DropReasonsMapByIdfNumber) {
  // ESP-IDF wifi_err_reason_t numbers
  for (uint8_t r : {15, 202, 204}) EXPECT_EQ(WifiDrop::AuthFailed, WifiCore::dropFromReason(r)) << (int)r;   // 4WAY_HANDSHAKE_TIMEOUT, AUTH_FAIL, HANDSHAKE_TIMEOUT
  EXPECT_EQ(WifiDrop::NotFound, WifiCore::dropFromReason(201));                                              // NO_AP_FOUND
  for (uint8_t r : {2, 4, 39, 200}) EXPECT_EQ(WifiDrop::Timeout, WifiCore::dropFromReason(r)) << (int)r;     // AUTH_EXPIRE, ASSOC_EXPIRE, TIMEOUT, BEACON_TIMEOUT
  for (uint8_t r : {0, 1, 3, 5, 8, 203, 205}) EXPECT_EQ(WifiDrop::Other, WifiCore::dropFromReason(r)) << (int)r;
}

TEST(WifiCore, ATimeoutDropIsListedAsTimeoutAndCoolsDownLikeOther) {
  WifiProfiles p;
  p.setSsid(0, "home");
  WifiCore core(&p);
  core.begin(0);
  core.poll(0); core.scanObserve("home", -40); core.scanDone(500); core.poll(500);   // Connect
  core.onDisconnected(900, WifiCore::dropFromReason(2), nullptr, 2);
  core.poll(900 + WifiTiming().join_drop_settle_ms);
  EXPECT_EQ(WifiFail::Timeout, core.lastFail(0));
  EXPECT_EQ(2u, core.lastRaw(0));
  EXPECT_EQ(WifiState::Backoff, core.state());   // cooling down, like Other
}

TEST(WifiCore, TheRawReasonOfAnUnmappedDropIsKeptPerProfile) {
  WifiProfiles p;
  p.setSsid(0, "home");
  p.setSsid(1, "phone");
  WifiCore core(&p);
  core.begin(0);
  core.poll(0); core.scanObserve("home", -40); core.scanObserve("phone", -60); core.scanDone(500); core.poll(500);
  core.onDisconnected(900, WifiCore::dropFromReason(203), nullptr, 203);
  core.poll(900 + WifiTiming().join_drop_settle_ms);
  EXPECT_EQ(WifiFail::Other, core.lastFail(0));
  EXPECT_EQ(203u, core.lastRaw(0));
  EXPECT_EQ(0u, core.lastRaw(1));
  char b[16];
  WifiCore::lastText(core.lastFail(0), core.lastRaw(0), b, sizeof b);
  EXPECT_STREQ("other(203)", b);
  WifiCore::lastText(WifiFail::Other, 0, b, sizeof b);
  EXPECT_STREQ("other", b);
  WifiCore::lastText(WifiFail::AuthFailed, 15, b, sizeof b);
  EXPECT_STREQ("auth", b);
  core.profileChanged(2000, 0, true);   // an edit forgets it
  EXPECT_EQ(0u, core.lastRaw(0));
}

// ---- a scan asked for from outside (diag.wifi.scan)

TEST(WifiCore, AScanAskedForWhileConnectedLeavesTheLinkAlone) {
  Rig r;
  r.profile(0, "home", 50);
  r.ap("home");
  r.start(); r.run(3000);
  ASSERT_EQ(WifiState::Connected, r.state());
  const uint32_t seq = r.core.scanSeq(), scans = r.scans, joins = r.joins.size();
  EXPECT_EQ(ScanAsk::Started, r.core.askScan());
  EXPECT_EQ(ScanAsk::Running, r.core.askScan());   // once is enough
  r.run(1000);
  EXPECT_EQ(scans + 1, r.scans);
  EXPECT_EQ(seq + 1, r.core.scanSeq());
  EXPECT_TRUE(r.core.lastScanOk());
  EXPECT_EQ(1u, r.core.lastScanHeard());
  EXPECT_EQ(WifiState::Connected, r.state());
  EXPECT_EQ(joins, r.joins.size());   // no join followed
  EXPECT_EQ(ScanAsk::Started, r.core.askScan());   // and it can be asked again
}

TEST(WifiCore, AScanAskedForWithNoProfileLeavesTheCoreIdle) {
  Rig r;
  r.start(); r.run(1000);
  ASSERT_EQ(WifiState::Idle, r.state());
  EXPECT_EQ(ScanAsk::Started, r.core.askScan());
  r.run(1000);
  EXPECT_EQ(1u, r.scans);
  EXPECT_TRUE(r.core.scanKnown());
  EXPECT_EQ(WifiState::Idle, r.state());
}

TEST(WifiCore, AScanAskedForInBackoffDoesNotStartTheBackoffsOwnScanOnTopOfIt) {
  Rig r;
  r.profile(0, "gone", 50);
  r.start(); r.run(1000);   // nothing there: the scan found none, backoff
  ASSERT_EQ(WifiState::Backoff, r.state());
  const uint32_t scans = r.scans;
  EXPECT_EQ(ScanAsk::Started, r.core.askScan());
  r.run(500);
  EXPECT_EQ(scans + 1, r.scans);
  EXPECT_EQ(WifiState::Backoff, r.state());
  r.run(60000);   // the backoff's own scans go on
  EXPECT_GT(r.scans, scans + 1);
}

TEST(WifiCore, AScanAskedForWhileScanningOrJoiningOrOff) {
  Rig r;
  r.profile(0, "home", 50);
  r.ap("home");
  EXPECT_EQ(ScanAsk::Off, r.core.askScan());   // not begun
  r.start();
  EXPECT_EQ(ScanAsk::Running, r.core.askScan());   // the core's own scan is owed
  r.run(500);
  ASSERT_EQ(WifiState::Connecting, r.state());
  EXPECT_EQ(ScanAsk::Joining, r.core.askScan());
}

TEST(WifiCore, SecurityModesAreNamedAsTheContractSays) {
  EXPECT_STREQ("open", WifiCore::authName(WifiCore::authFromIdf(0)));
  EXPECT_STREQ("wep", WifiCore::authName(WifiCore::authFromIdf(1)));
  EXPECT_STREQ("wpa", WifiCore::authName(WifiCore::authFromIdf(2)));
  EXPECT_STREQ("wpa2", WifiCore::authName(WifiCore::authFromIdf(3)));
  EXPECT_STREQ("wpa2", WifiCore::authName(WifiCore::authFromIdf(4)));
  EXPECT_STREQ("enterprise", WifiCore::authName(WifiCore::authFromIdf(5)));
  EXPECT_STREQ("wpa3", WifiCore::authName(WifiCore::authFromIdf(6)));
  EXPECT_STREQ("wpa2-wpa3", WifiCore::authName(WifiCore::authFromIdf(7)));
  EXPECT_EQ(nullptr, WifiCore::authName(WifiCore::authFromIdf(8)));   // WAPI: no name in the contract
  EXPECT_STREQ("open", WifiCore::authName(WifiCore::authFromRp2040(7)));
  EXPECT_STREQ("wpa2", WifiCore::authName(WifiCore::authFromRp2040(4)));
  EXPECT_EQ(nullptr, WifiCore::authName(WifiCore::authFromRp2040(8)));
}
