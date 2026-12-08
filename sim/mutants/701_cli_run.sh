# cli.run, one console line signed (src/helpers/iface/CliRunOps.cpp, docs/contract/OPERATIONS.md "A console line, signed"): only a
# signature runs a line, the secret class is refused, the line is decided with the device's posture state, and the record masks
# every secret argument
F=src/helpers/iface/CliRunOps.cpp
T=sim/tests/test_cli_run.py
U=unit:test_cli_run
mutate clirun_accepts_unsigned $F '  if (h.ctx.auth != Cli::A_SIGNED) refusal = "signature-required";
  else if' '  if (false) refusal = "signature-required";
  else if' $T::test_an_unsigned_caller_is_refused_standalone_and_enrolled
mutate clirun_secret_class_allowed $F '  else if (r.cls == Cli::C_SECRET) refusal = "secret-class";' '' $T::test_the_secret_class_destructive_lines_and_reboots_are_refused
mutate clirun_posture_unchecked examples/companion_radio/MeconIface.cpp '  ctx.posture = postureNow(); ctx.enrolled = _auth.enrolled(); ctx.has_unlock_secret = _auth.hasUnlockSecret();' '' $T::test_hardened_rules_apply_to_the_signed_line
mutate clirun_record_unmasked $F '  snprintf(out, cap, "%.*s***", (int)(rest - line), line);' '  snprintf(out, cap, "%s", line);' $T::test_the_record_masks_every_secret_and_the_reply_does_not_echo_it
# the reply scrub is belt and braces since CommonCLI's `password` stopped echoing the new password, so no sim reply carries the
# secret any more; the native case's console stub still echoes it
mutate clirun_reply_unscrubbed $F '  if (secret) scrub(reply, cap, secret, secret_len);' '' $U
mutate clirun_reboot_runs $F '  else if (r.cls == Cli::C_REBOOT || reboots(cmd)) refusal = "reboots";' '  else if (r.cls == Cli::C_REBOOT) refusal = "reboots";' $U
mutate clirun_unit_unsigned $F '  if (h.ctx.auth != Cli::A_SIGNED) refusal = "signature-required";
  else if' '  if (h.ctx.auth == Cli::A_NONE) refusal = "signature-required";
  else if' $U
mutate clirun_unit_mask_spacing $F '      if (*p != '"' '"') return false;
      while (*p == '"' '"') p++;
      continue;' '      if (*p != '"' '"') return false;
      p++;
      continue;' $U
