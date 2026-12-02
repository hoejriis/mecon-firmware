// The hang breadcrumb (src/helpers/HangCrumb.h): what the loop was doing when a watchdog reset ended a boot. The record's
// logic: the guards, the capture at boot (only after an abnormal reset, only from a valid record, then cleared), the copied
// names, and the three places it is reported (the JSON member and the CLI reply).
#include <gtest/gtest.h>
#include <string>
#include <string.h>
#include "helpers/HangCrumb.h"
#include "helpers/iface/Streams.h"
#include "helpers/cli/MeconCli.h"

using namespace HangCrumb;

namespace {
const uintptr_t ANY_LO = 0, ANY_HI = UINTPTR_MAX;

void clear() { memset(&record(), 0, sizeof(Record)); memset(&lastHang(), 0, sizeof(Report)); }

// A record the way a loop that hung in a flash write inside a request would leave it, 120 s after the last feed.
void hungInFlash() {
  arm(record());
  setSection("interfaces");
  setScope("request");
  record().phase = PH_FLASH;
  passStart(1000);
  fed(1020, 1);
}

std::string json(const Report& h) {
  char buf[256];
  Iface::JsonWriter w(buf, sizeof(buf));
  w.beginObject();
  Iface::writeHang(w, h);
  w.endObject();
  EXPECT_TRUE(w.ok());
  return buf;
}
}  // namespace

TEST(HangCrumb, AWatchdogResetReportsWhatTheLoopWasDoing) {
  clear();
  hungInFlash();
  Report r;
  memset(&r, 0, sizeof(r));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_TRUE(r.valid);
  EXPECT_STREQ(r.scope, "request");
  EXPECT_STREQ(r.section, "interfaces");
  EXPECT_EQ(r.phase, PH_FLASH);
  EXPECT_STREQ(phaseName(r.phase), "flash");
  EXPECT_EQ(r.loop_age_ms, 120020u);   // from the last heartbeat (1000) to the reset (last feed 1020 + 120 s)
  EXPECT_EQ(r.uptime_s, 121u);         // the feed at 1 s, 120 s on
}

TEST(HangCrumb, ANormalResetReportsNothingFromAValidRecord) {
  clear();
  hungInFlash();
  Report r;
  memset(&r, 0, sizeof(r));
  EXPECT_FALSE(capture(record(), false, 120000, ANY_LO, ANY_HI, r));   // a reset pin, a soft reset, a power-up
  EXPECT_FALSE(r.valid);
  EXPECT_EQ(record().magic, 0u);   // and the record is spent all the same
}

TEST(HangCrumb, TheRecordIsClearedAfterTheBootThatReadItAndNotReportedTwice) {
  clear();
  hungInFlash();
  Report r;
  memset(&r, 0, sizeof(r));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_EQ(record().magic, 0u);
  EXPECT_EQ(record().scope, nullptr);
  EXPECT_EQ(record().phase, 0);
  Report again;
  memset(&again, 0, sizeof(again));
  // RESETREAS accumulates until written: a later boot may still read "watchdog"; the spent record says nothing.
  EXPECT_FALSE(capture(record(), true, 120000, ANY_LO, ANY_HI, again));
  EXPECT_FALSE(again.valid);
}

TEST(HangCrumb, RamThatWasNeverArmedReportsNothing) {
  clear();
  record().scope = "request";   // power-up garbage: some words set, the magic not
  record().phase = PH_FLASH;
  Report r;
  memset(&r, 0, sizeof(r));
  EXPECT_FALSE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_FALSE(r.valid);
  EXPECT_EQ(record().phase, 0);   // cleared, so a stale phase does not outlive the boot
}

TEST(HangCrumb, ANamePointerOutsideTheFlashRangeOrNotTextReadsAsAQuestionMark) {
  static const char name[] = "request";
  clear();
  hungInFlash();
  Report r;
  memset(&r, 0, sizeof(r));
  const uintptr_t a = (uintptr_t)name;
  EXPECT_TRUE(capture(record(), true, 120000, a + 1, a + 100, r));   // the pointer is below the range
  EXPECT_STREQ(r.scope, "?");
  EXPECT_STREQ(r.section, "?");

  static const char junk[] = {'a', 1, 'b', 0};
  clear();
  hungInFlash();
  setScope(junk);
  memset(&r, 0, sizeof(r));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_STREQ(r.scope, "?");
  EXPECT_STREQ(r.section, "interfaces");

  static const char longname[] = "a-name-that-is-much-longer-than-the-buffer-keeps";
  clear();
  hungInFlash();
  setScope(longname);
  memset(&r, 0, sizeof(r));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_STREQ(r.scope, "?");
}

TEST(HangCrumb, NoScopeOrSectionAndAPhaseThatIsNotOursAreReportedAsSuch) {
  clear();
  arm(record());
  record().phase = 200;
  fed(500, 0);
  Report r;
  memset(&r, 0, sizeof(r));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_STREQ(r.scope, "");
  EXPECT_STREQ(r.section, "");
  EXPECT_STREQ(phaseName(r.phase), "?");
  EXPECT_EQ(r.loop_age_ms, 120500u);   // no heartbeat yet: the age runs from boot
  EXPECT_EQ(json(r),
            R"({"last_hang":{"scope":null,"section":null,"phase":"?","loop_age_ms":120500,"uptime_s":120}})");
}

TEST(HangCrumb, ThePassThatEndedAfterTheLastFeedGivesANormalAgeAndAFutureOneNone) {
  clear();
  arm(record());
  passStart(5000);
  fed(1000, 0);   // the feed is older than the heartbeat: the reset is 120 s after the feed, 116 s after the heartbeat
  Report r;
  memset(&r, 0, sizeof(r));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_EQ(r.loop_age_ms, 116000u);

  clear();
  arm(record());
  passStart(900000);   // a heartbeat after the computed reset can only be a damaged record: age 0, not a huge number
  fed(1000, 0);
  memset(&r, 0, sizeof(r));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_EQ(r.loop_age_ms, 0u);
}

TEST(HangCrumb, TheAgeIsRightAcrossTheMillisecondWrap) {
  clear();
  arm(record());
  passStart(0xFFFFFF00u);
  fed(0xFFFFFFF0u, 4294967);
  Report r;
  memset(&r, 0, sizeof(r));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, r));
  EXPECT_EQ(r.loop_age_ms, 120000u + 0xF0u);
}

TEST(HangCrumb, APhaseIsPutBackToTheOneBeforeIt) {
  clear();
  EXPECT_EQ(record().phase, PH_NONE);
  {
    InPhase worker(PH_WORKER);              // the loop waits on the worker
    EXPECT_EQ(record().phase, PH_WORKER);
    {
      InPhase flash(PH_FLASH);              // the job writes a file: the more exact place
      EXPECT_EQ(record().phase, PH_FLASH);
    }
    EXPECT_EQ(record().phase, PH_WORKER);   // back to the wait, not to none
  }
  EXPECT_EQ(record().phase, PH_NONE);
}

TEST(HangCrumb, SectionsAndScopesNestAndUnwind) {
  clear();
  const char* outer = setSection("mesh");
  EXPECT_EQ(outer, nullptr);
  const char* in = setSection("mesh.radio");
  EXPECT_STREQ(in, "mesh");
  setSection(in);
  EXPECT_STREQ(record().section, "mesh");
  setSection(outer);
  EXPECT_EQ(record().section, nullptr);
  setScope("stream.inventory");
  EXPECT_STREQ(record().scope, "stream.inventory");
  setScope(nullptr);
  EXPECT_EQ(record().scope, nullptr);
}

TEST(HangCrumb, EveryPhaseHasAName) {
  const char* names[] = {"none", "serial_tx", "worker", "flash", "radio_tx", "radio_rx"};
  for (int p = 0; p < PH_COUNT; p++) EXPECT_STREQ(phaseName((uint8_t)p), names[p]);
  EXPECT_STREQ(phaseName(PH_COUNT), "?");
}

TEST(HangCrumb, TheMemberIsAbsentWithoutARecordAndHasFiveFieldsWithOne) {
  clear();
  EXPECT_EQ(json(lastHang()), "{}");   // no hang recorded: no member at all
  hungInFlash();
  memset(&lastHang(), 0, sizeof(Report));
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, lastHang()));
  EXPECT_EQ(json(lastHang()),
            R"({"last_hang":{"scope":"request","section":"interfaces","phase":"flash","loop_age_ms":120020,"uptime_s":121}})");
}

TEST(HangCrumb, TheCliReplyNamesEachFieldOrSaysNone) {
  clear();
  char reply[160];
  Cli::formatLastHang(lastHang(), reply, sizeof(reply));
  EXPECT_STREQ(reply, "> none");
  hungInFlash();
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, lastHang()));
  Cli::formatLastHang(lastHang(), reply, sizeof(reply));
  EXPECT_STREQ(reply, "> scope=request section=interfaces phase=flash loop_age_ms=120020 uptime_s=121");
  Report r;
  memset(&r, 0, sizeof(r));
  r.valid = true;
  Cli::formatLastHang(r, reply, sizeof(reply));
  EXPECT_STREQ(reply, "> scope=- section=- phase=none loop_age_ms=0 uptime_s=0");
}

TEST(HangCrumb, TheCliCommandIsRegisteredAndReadsTheBootsReport) {
  clear();
  using namespace Cli;
  char reply[160];
  EXPECT_TRUE(handleMecon("get mecon.lasthang", Context(T_USB, A_CABLE, 0), ROLE_COMPANION, reply, sizeof(reply)));
  EXPECT_STREQ(reply, "> none");
  hungInFlash();
  EXPECT_TRUE(capture(record(), true, 120000, ANY_LO, ANY_HI, lastHang()));
  EXPECT_TRUE(handleMecon("get mecon.lasthang", Context(T_USB, A_CABLE, 0), ROLE_COMPANION, reply, sizeof(reply)));
  EXPECT_STREQ(reply, "> scope=request section=interfaces phase=flash loop_age_ms=120020 uptime_s=121");
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
