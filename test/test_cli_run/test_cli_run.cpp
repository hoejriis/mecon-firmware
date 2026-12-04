// cli.run (src/helpers/iface/CliRunOps.cpp, docs/contract/OPERATIONS.md "A console line, signed") over a fake console:
// who may, what the operation itself refuses, the reply's bound, and the masked record.
#include <gtest/gtest.h>
#include <string>
#include <vector>
#include <helpers/iface/CliRunOps.h>
#include <helpers/iface/IfaceJson.h>
#include <helpers/cli/CliEngine.h>

using namespace Iface;

namespace {

struct FakeConsole {
  std::vector<std::string> ran;
  std::string reply = "OK";
  bool known = true;
};

bool runCb(void* u, const char* line, char* reply, size_t cap) {
  FakeConsole* f = static_cast<FakeConsole*>(u);
  f->ran.push_back(line);
  snprintf(reply, cap, "%s", f->reply.c_str());
  return f->known;
}

// A role table with one write-only key the fixed list does not know.
const KeyDef KEYS_X[] = {
  {"vendor.token", K_STRING, 0, 63, nullptr, KF_WRITABLE | KF_WRITE_ONLY, 0, "get vendor.token", F_WHOLE, "set vendor.token %s"},
  {"name", K_STRING, 1, 31, nullptr, KF_WRITABLE, 0, "get name", F_WHOLE, "set name %s"},
};

struct Rig {
  FakeConsole con;
  CliRunHost host{runCb, &con, Cli::ROLE_REPEATER, Cli::Context(Cli::T_MQTT, Cli::A_SIGNED, 0), KEYS_X, 2,
                  "0011223344556677", 1790000000};
  static Status op(OpContext& c) { return opCliRun(c, *static_cast<CliRunHost*>(c.user)); }
  static bool authAll(void*, const OpEntry&, const Request&) { return true; }
  OpEntry ops[1] = {{"cli.run", op, PRIV_WRITE, true}};
  Dispatcher d{ops, 1, authAll, nullptr, &host};
  std::string call(const std::string& line) {
    std::string m = "{\"v\":1,\"id\":\"t" + std::to_string(++n) + "\",\"op\":\"cli.run\",\"args\":{\"line\":\"" + line + "\"}}";
    std::vector<char> out(2048);
    int len = d.handle(m.data(), m.size(), out.data(), out.size(), nullptr);
    return len < 0 ? "<overflow>" : std::string(out.data(), len);
  }
  int n = 0;
  Rig() { cliRunLog().clear(); }
};

std::string masked(const char* line, const KeyDef* keys = nullptr, size_t n = 0) {
  char out[200];
  cliRunMask(line, keys, n, out, sizeof(out));
  return out;
}

bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

}  // namespace

TEST(CliRun, MasksEverySecretArgument) {
  EXPECT_EQ("set wifi.profile 3 pwd ***", masked("set wifi.profile 3 pwd hunter2"));
  EXPECT_EQ("set mqtt.profile 0 pwd ***", masked("set mqtt.profile 0 pwd s3 cr3t"));
  EXPECT_EQ("set mqtt.profile 1 user ***", masked("set mqtt.profile 1 user someone"));
  EXPECT_EQ("password ***", masked("password admin pw"));
  EXPECT_EQ("set guest.password ***", masked("set guest.password g"));
  EXPECT_EQ("set wifi.pwd ***", masked("set wifi.pwd x"));
  EXPECT_EQ("set prv.key ***", masked("set prv.key abcd"));
  EXPECT_EQ("set bridge.secret ***", masked("set bridge.secret abcd"));
  EXPECT_EQ("set pin ***", masked("set pin 123456"));
  // spacing does not hide a secret: leading spaces go, and a run of spaces counts as one
  EXPECT_EQ("set  wifi.profile   2  pwd   ***", masked("  set  wifi.profile   2  pwd   hunter2"));
  // a write-only key of the role's own table, which no fixed line names
  EXPECT_EQ("set vendor.token ***", masked("set vendor.token t0k", KEYS_X, 2));
  EXPECT_EQ("set vendor.token t0k", masked("set vendor.token t0k")) << "only the table names it";
  // nothing secret: as given
  EXPECT_EQ("set name Alice", masked("set name Alice", KEYS_X, 2));
  EXPECT_EQ("set wifi.profile 1 ssid lab", masked("set wifi.profile 1 ssid lab"));
  EXPECT_EQ("set wifi.profile 1 pwd", masked("set wifi.profile 1 pwd")) << "an open network: no value to hide";
  EXPECT_EQ("passwords", masked("passwords"));
}

TEST(CliRun, OnlyASignedCallerRunsALine) {
  Rig r;
  r.host.ctx = Cli::Context(Cli::T_USB, Cli::A_CABLE, 0);   // the cable of a standalone device may write; not through this
  EXPECT_TRUE(has(r.call("set name X"), "\"status\":\"refused\",\"error\":\"signature-required\""));
  r.host.ctx = Cli::Context(Cli::T_MQTT, Cli::A_TLS_VERIFIED, 0, true);
  EXPECT_TRUE(has(r.call("set name X"), "signature-required"));
  EXPECT_TRUE(r.con.ran.empty());
}

TEST(CliRun, TheOperationRefusesSecretsRebootsAndMultiLineModes) {
  Rig r;
  EXPECT_TRUE(has(r.call("get prv.key"), "\"error\":\"secret-class\""));
  EXPECT_TRUE(has(r.call("set prv.key abcd"), "\"error\":\"secret-class\""));
  EXPECT_TRUE(has(r.call("reboot"), "\"error\":\"reboots\""));
  EXPECT_TRUE(has(r.call("reboot now"), "\"error\":\"reboots\"")) << "the servers run any line starting with reboot";
  EXPECT_TRUE(has(r.call("clkreboot"), "\"error\":\"reboots\""));
  EXPECT_TRUE(has(r.call("region   load"), "\"error\":\"multi-line\""));
  EXPECT_TRUE(has(r.call("region"), "\"status\":\"ok\"")) << "the list is a read";
  EXPECT_TRUE(has(r.call("xx|set name X"), "\"status\":\"invalid\""));
  EXPECT_EQ(1u, r.con.ran.size());
}

TEST(CliRun, TheTableDecidesTheRestForTheSignedPrincipal) {
  Rig r;
  for (uint8_t posture : {0, 1}) {   // the signed row is the same in Normal and Hardened
    r.host.ctx.posture = posture;
    EXPECT_TRUE(has(r.call("erase"), "\"error\":\"not-permitted\""));
    EXPECT_TRUE(has(r.call("poweroff"), "\"error\":\"not-permitted\""));
    EXPECT_TRUE(has(r.call("start ota"), "\"error\":\"not-permitted\""));
    EXPECT_TRUE(has(r.call("set name Y"), "\"class\":\"write\",\"status\":\"ran\""));
    EXPECT_TRUE(has(r.call("set posture normal confirm"), "\"status\":\"ran\"")) << "lowering: a cable's or a signature's";
  }
  // raising to Hardened on an enrolled device needs a local unlock secret in the record first
  r.host.ctx.posture = 0;
  r.host.ctx.enrolled = true;
  EXPECT_TRUE(has(r.call("set posture hardened"), "\"error\":\"no-unlock-secret\""));
  r.host.ctx.has_unlock_secret = true;
  EXPECT_TRUE(has(r.call("set posture hardened"), "\"class\":\"posture\",\"status\":\"ran\""));
  // the canned answer of a write-only secret is given without running anything
  const size_t before = r.con.ran.size();
  EXPECT_TRUE(has(r.call("get wifi.pwd"), "wifi.pwd is write-only"));
  EXPECT_EQ(before, r.con.ran.size());
}

TEST(CliRun, TheReplyIsBoundedAndNeverEchoesTheSecret) {
  Rig r;
  r.con.reply = "password now: hunter22";
  const std::string a = r.call("password hunter22");
  EXPECT_TRUE(has(a, "\"reply\":\"password now: ***\"")) << a;
  r.con.reply = std::string(700, 'x');
  const std::string b = r.call("get name");
  EXPECT_TRUE(has(b, "\"truncated\":true")) << b;
  EXPECT_TRUE(has(b, std::string(506, 'x') + " [cut]\"")) << b;
  EXPECT_FALSE(has(b, std::string(507, 'x')));
  r.con.reply = std::string(512, 'y');   // exactly the bound: whole
  const std::string c = r.call("get name");
  EXPECT_TRUE(has(c, "\"truncated\":false")) << c;
  r.con.known = false;
  EXPECT_TRUE(has(r.call("frobnicate"), "\"status\":\"unknown-command\""));
}

TEST(CliRun, TheRecordHoldsTheMaskedLineTheCallerAndTheSigner) {
  Rig r;
  r.call("set wifi.profile 1 pwd hunter2");
  r.call("get prv.key");
  r.call("set vendor.token t0k");
  r.call("set name A");
  r.call("set name B");   // the fifth: the oldest goes
  const CliRunLog& log = cliRunLog();
  ASSERT_EQ(CLI_RUN_LOG_MAX, log.count());
  EXPECT_STREQ("set name B", log.newest(0).line);
  EXPECT_STREQ("set vendor.token ***", log.newest(2).line);
  EXPECT_STREQ("get prv.key", log.newest(3).line);
  EXPECT_STREQ("secret-class", log.newest(3).outcome);
  EXPECT_STREQ("ran", log.newest(0).outcome);
  EXPECT_EQ(Posture::CALLER_MQTT, log.newest(0).caller);
  EXPECT_STREQ("0011223344556677", log.newest(0).issuer);
  for (unsigned i = 0; i < log.count(); i++) {
    EXPECT_EQ(nullptr, strstr(log.newest(i).line, "hunter2"));
    EXPECT_EQ(nullptr, strstr(log.newest(i).line, "t0k"));
  }
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
