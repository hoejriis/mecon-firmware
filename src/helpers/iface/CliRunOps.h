#pragma once
// cli.run {"line": "<console line>"} (OPERATIONS.md, "A console line, signed"): one console line, run as a Deployment
// member. Only a request that carries a member's signature runs one; the line is then decided by the CLI privilege table
// for the signed principal (src/helpers/cli/CliPolicy.h), with the device's posture, exactly as the console decides it.
// cli.run adds no privilege of its own and takes some away:
//   - the secret class (key export and import) is refused (`secret-class`): keys travel only in their wrapped operations;
//   - a line that reboots at once (the Companion's `reboot`; on the servers any line starting with `reboot` or `clkreboot`)
//     is refused (`reboots`): its answer would never leave, and device.reboot answers first;
//   - `region load`, which holds the console in a multi-line mode, is refused (`multi-line`): region.put does the same.
// Every line that reaches the handler is recorded with its caller, its signer and the line, with any argument that is
// secret by definition masked (cliRunMask). The record is in RAM, newest last, and is read with audit.list {"kind":"cli.run"};
// a line that ran also leaves a `cli-run` entry in the audit ring, which holds no argument.
//
// Logic only: the role runs the line (CliRunHost.run) and gives the context; the native unit tests drive it with a fake.
#include <stddef.h>
#include <stdint.h>
#include "IfaceDispatch.h"
#include "IfaceConfig.h"
#include "helpers/cli/CliPolicy.h"

namespace Iface {

const size_t CLI_RUN_LINE_MAX = 159;    // the console's own line buffer holds 160 bytes with its terminator
const size_t CLI_RUN_REPLY_MAX = 512;   // the reply in the result; a longer one is cut and ends in CLI_RUN_CUT
const unsigned CLI_RUN_LOG_MAX = 4;     // lines the record keeps, and the most an audit.list page of them holds
extern const char CLI_RUN_CUT[];

struct CliRunHost {
  CliRunFn run;          // runs one line as the caller of this request and writes its reply; false: an unknown line
  void* user;
  uint8_t role;          // Cli::ROLE_COMPANION or Cli::ROLE_REPEATER
  Cli::Context ctx;      // the caller as the console's gate sees it: transport, signature, posture, record, unlock secret
  const KeyDef* keys;    // the role's settings table: every write-only key's argument is masked in the record
  size_t nkeys;
  const char* issuer;    // the signing member's id, 16 hex digits; "" when unsigned
  uint32_t now;          // the clock for the audit entries
};

Status opCliRun(OpContext& c, const CliRunHost& h);

// The line with each argument that is secret by definition replaced by "***": the write-only settings of `keys` and the
// fixed secret lines (passwords, the BLE PIN, the private key, the bridge secret). Leading spaces are dropped, and a space
// in a pattern matches any run of spaces. Returns true when something was masked; *secret and *secret_len then give the
// masked value as it stands in `line`, so a reply that echoes it can be scrubbed too.
bool cliRunMask(const char* line, const KeyDef* keys, size_t nkeys, char* out, size_t cap, const char** secret = nullptr,
                size_t* secret_len = nullptr);

// The record of cli.run lines (RAM only, lost at a reboot): allocated when the first line arrives.
struct CliRunEntry {
  uint32_t ts;
  uint8_t caller;        // Posture::Caller
  uint8_t cls;           // Cli::Class of the line
  const char* outcome;   // "ran", "unknown-command", or the refusal's code; a static string
  char issuer[17];
  char line[CLI_RUN_LINE_MAX + 4];   // masked
};

class CliRunLog {
public:
  void add(const CliRunEntry& e);
  unsigned count() const { return _e ? _n : 0; }
  const CliRunEntry& newest(unsigned i) const { return _e[(_head + CLI_RUN_LOG_MAX - 1 - i) % CLI_RUN_LOG_MAX]; }
  void clear();
private:
  CliRunEntry* _e = nullptr;
  unsigned _n = 0, _head = 0;   // _head: where the next entry goes
};
CliRunLog& cliRunLog();

// audit.list {"kind":"cli.run","cursor","limit"}: the record, newest first.
Status writeCliRunLog(OpContext& c, int64_t cursor, int64_t limit);

}  // namespace Iface
