# MQTT anchors (#685): never leave a site with no anchored discovery profile, and the anchor's SHA-256 read
U=unit:test_mqtt_prefs
O=unit:test_net_profile_ops
S=sim/tests/test_net_profile_ops.py
F=src/helpers/mqtt/MqttProfiles.cpp
H=src/helpers/mqtt/MqttProfiles.h
G=src/helpers/iface/NetProfileOps.cpp
C=examples/companion_radio/MyMesh.cpp
mutate never_zero_off $F '      if (cable || !pr.strandsSite(idx, disc_after, site_after, anchored_after)) return false;' '      return false;' "$U"
mutate never_zero_binds_the_cable $F '      if (cable || !pr.strandsSite(idx, disc_after, site_after, anchored_after)) return false;' '      if (!pr.strandsSite(idx, disc_after, site_after, anchored_after)) return false;' "$U"
mutate never_zero_profile_clear_unguarded $F '      if (strands(false, "", false)) return true;
      pr.clear(idx);' '      pr.clear(idx);' "$U"
mutate never_zero_type_static_unguarded $F '        if (strands(false, "", false)) return true;
        q.kind = MqttProfile::Static;' '        q.kind = MqttProfile::Static;' "$U"
mutate never_zero_anchor_clear_unguarded $F '        if (strands(true, q.site, false)) return true;
        q.anchor[0] = 0;' '        q.anchor[0] = 0;' "$U"
mutate never_zero_ca_clear_unguarded $F '        if (q.hasCa() && strands(true, q.site, false)) return true;' '' "$U"
mutate never_zero_site_move_unguarded $F '      else if (strands(true, v, true)) return true;' '' "$U"
mutate never_zero_any_site_counts $H '      if (j != i && p[j].kind == MqttProfile::Discovery && configured(j) && strcmp(p[j].site, p[i].site) == 0) return false;' '      if (j != i && p[j].kind == MqttProfile::Discovery && configured(j)) return false;' "$U"
mutate never_zero_keeping_the_site_refused $H '    if (disc_after && anchored_after && strcmp(site_after, p[i].site) == 0) return false;' '' "$U"
mutate never_zero_refusal_unnamed $G '    if (strstr(reply, "last anchored discovery profile")) { c.error = "last-anchor"; return ST_REFUSED; }' '' "$S::test_a_signed_manager_may_not_leave_a_site_with_no_anchored_discovery_profile"
mutate never_zero_companion_everyone_is_the_cable $C '                 Cli::principalOf(_cli_ctx) == Cli::P_CABLE)) return true;' '                 true)) return true;' "$S::test_a_signed_manager_may_not_leave_a_site_with_no_anchored_discovery_profile"
mutate anchor_answer_without_sha256 $G '  if (sp && strlen(sp + 1) == 64) { w.key("sha256"); w.str(sp + 1); }' '' "$S::test_the_anchor_read_shows_the_hash_ca_begin_stated"
mutate anchor_read_hashes_the_wrong_bytes $F '    mesh::Utils::sha256(h, sizeof(h), der, n);' '    mesh::Utils::sha256(h, sizeof(h), der, n - 1);' "$U"
# the Repeater: its console is never the cable, so it may not remove a site's last anchored profile either
mutate never_zero_repeater_console_not_cable examples/simple_repeater/MyMesh.cpp '    const bool cable = sender_timestamp == 0 &&
        Cli::principalOf(Cli::withServerCaller(Cli::Context(Cli::T_USB, Cli::A_CABLE, _prefs.posture))) == Cli::P_CABLE;' '    const bool cable = false;' sim/tests/test_net_profile_ops.py::test_a_repeater_keeps_a_sites_last_anchored_profile_from_the_broker_and_lets_its_cable_remove_it
# the Repeater: a line a signed request over the broker runs counts as the cable
mutate never_zero_repeater_broker_is_cable examples/simple_repeater/MyMesh.cpp '    const bool cable = sender_timestamp == 0 &&
        Cli::principalOf(Cli::withServerCaller(Cli::Context(Cli::T_USB, Cli::A_CABLE, _prefs.posture))) == Cli::P_CABLE;' '    const bool cable = sender_timestamp == 0;' sim/tests/test_net_profile_ops.py::test_a_repeater_keeps_a_sites_last_anchored_profile_from_the_broker_and_lets_its_cable_remove_it
