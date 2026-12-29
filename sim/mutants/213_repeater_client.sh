# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# --- issue #213: the Companion's login, status and command line against a Repeater, and the bench check built on them
T=tools/tests/test_meshcore_companion.py
F=tools/bench/meshcore_companion.py
mutate repeater_login_fail_read_as_success $F '    r = {"ok": f[0] == PUSH_LOGIN_SUCCESS, "prefix": bytes(f[2:8])}' '    r = {"ok": True, "prefix": bytes(f[2:8])}' "$T::test_the_repeater_check_fails_a_refused_or_unanswered_login"
mutate repeater_push_from_any_server $F '            return p[2:8] == bytes(pub_key[:6])' '            return True' "$T::test_a_login_push_from_another_server_is_not_this_answer"
mutate repeater_plain_message_taken_for_cli_reply $F 'if m["kind"] == "direct" and m["txt_type"] == TXT_TYPE_CLI_DATA' 'if m["kind"] == "direct"' "$T::test_a_plain_message_from_the_repeater_is_not_the_reply"
mutate repeater_check_any_ver_reply_passes tools/bench/companion_checks.py '            step("ver", VER_REPLY.match(reply) is not None, repr(reply))' '            step("ver", True, repr(reply))' "$T::test_the_repeater_check_fails_an_unusable_ver_answer"
