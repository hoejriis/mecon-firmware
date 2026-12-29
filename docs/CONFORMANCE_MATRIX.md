# Conformance matrix: board, role, transport, capability

This page lays [hardware evidence](HARDWARE_VERIFIED.md) out by board and role, so you can see at a glance what has run on which of the four test boards and what has not. HARDWARE_VERIFIED is the record: where this page and that one disagree, that one wins, and this page is the bug. The roles and transports come from [supported hardware](SUPPORTED_HARDWARE.md), [availability](AVAILABILITY.md), [operations](contract/OPERATIONS.md) and the [device interface](contract/DEVICE_INTERFACE.md).

Checked against **v0.4.23** (2026-12-28). The simulator cells and the Test column come from a full run of the suite on `main` after that release. The newest hardware row in HARDWARE_VERIFIED is from v0.4.21 (2026-12-25).

## How to read a cell

| Cell | Meaning |
|---|---|
| `✓ 2026-11-08 a32` | Run on this board, in this role, on real hardware. The date is the row's date in HARDWARE_VERIFIED. The code points to the row in the evidence key at the end. A `*` after the code means the row's build was a test build, not a release. |
| `sim` | No hardware row on this board, its family or in HARDWARE_VERIFIED for this role; the row's test passes in the simulated-board suite. Not hardware evidence. |
| `fam` | Covered by the chip family, not a pass on this board: the other board of the same family (ESP32: Heltec V3 and V4; nRF52: Wio Tracker L1 and T1000-E) has a `✓` in this role, and the two run the same code path. Conformance counts a capability once per chip family and role. Rows for board-specific hardware (BLE, the screen, the battery, serial DFU) never take this mark: each board that has the hardware needs its own row. |
| `n/a` | The board or role does not have it. The reason is under the tables. |
| `—` | Nothing recorded on this board and role, and no simulator test. This is not a pass. |

A `✓` is never taken from a simulator, from another board or from another role. Where a row names two boards or roles, each gets its own mark only if the row names it. A `✓` shows that the named check ran; the row in HARDWARE_VERIFIED says what it covered and what it left out. A build pass proves compilation only.

The **Test** column names what proves the row without a board in the hand: a simulator test (`file::test`, in `sim/tests/`), a bench script (under `tools/`), or `none` with the reason. `ci/matrix_check.py` fails CI when a named test does not exist or a cell does not follow from its row, and prints the count of `none`. After a full simulator run it also checks that each named test passed on a node of the row's role, and that each operation a device offers in `hello` was answered `ok`. After a change to a row or a release, `python3 ci/matrix_check.py --write --checked <tag>` sets the cells no hardware row decides, and the line at the top.

Rows are grouped by capability. Boards are the Heltec V3, Heltec V4, Seeed Wio Tracker L1 and SenseCAP T1000-E. Roles are Companion, Repeater and Room server, each in its own table. Companion cells mean the standalone build on the Heltec boards and the USB or BLE build on the nRF52 boards.

## Companion

| Capability | Heltec V3 | Heltec V4 | Wio L1 | T1000-E | Test |
|---|---|---|---|---|---|
| **Identity and enrolment** | | | | | |
| First provisioning | ✓ 2026-11-08 a32 | ✓ 2026-10-28 b20 | ✓ 2026-11-05 m7 | ✓ 2026-11-06 d1 | `test_deployment_authority.py::test_first_provisioning_over_usb_and_the_read_back` |
| Signed request accepted | ✓ 2026-11-06 a46 | ✓ 2026-10-28 b20 | ✓ 2026-11-05 m7 | ✓ 2026-11-06 d1 | `test_deployment_authority.py::test_a_signed_config_apply_runs_and_a_resend_runs_nothing` |
| Unsigned request refused, enrolled | ✓ 2026-11-12 a55 | ✓ 2026-10-28 b20 | ✓ 2026-11-05 m7 | ✓ 2026-11-06 d1 | `test_deployment_authority.py::test_unsigned_writes_are_refused_once_enrolled_but_reads_work` |
| Replay refused, stored result returned | ✓ 2026-12-24 a66 | ✓ 2026-10-28 b20 | fam | ✓ 2026-11-23 d24 | `test_deployment_authority.py::test_an_older_job_id_is_a_replay_and_a_newer_one_runs`<br>`test_deployment_authority.py::test_a_resend_at_the_mark_is_answered_and_not_run_again` |
| Signed `deployment.reset` | fam | ✓ 2026-10-28 b20 | ✓ 2026-11-05 m7 | ✓ 2026-11-06 d1 | `test_deployment_authority.py::test_a_signed_reset_over_usb_unenrols_and_keeps_the_rest` |
| Signed `identity.rotate` | ✓ 2026-11-06 a46 | ✓ 2026-11-06 b28 | fam | ✓ 2026-11-23 d25 | `test_identity_rotate.py::test_rotation_changes_the_key_and_keeps_everything_else` |
| Management-channel slot bind, rotate, unbind | fam | ✓ 2026-11-23 b52 | fam | ✓ 2026-11-06 d1 | `test_mgmt_channel.py::test_the_cable_binds_a_channel_it_survives_a_reboot_and_a_native_change_makes_it_stale`<br>`test_mgmt_channel.py::test_a_confirmed_rotation_stays_and_a_reboot_while_pending_reverts_it` |
| Recovery from a cut bootloader DFU by the release's application as a UF2 (hand-made UF2) | n/a | n/a | ✓ 2026-11-27 c18 | — | none: the simulator has no bootloader drive; the board run was by hand |
| Channel `favourite` field reported by `channel.list` | ✓ 2026-11-27 a64 | fam | sim | sim | `test_channel_favourite.py::test_the_flag_is_set_by_channel_put_read_back_and_survives_a_reboot` |
| Hardened posture, locked reads | ✓ 2026-10-23 a10 | ✓ 2026-11-07 b39 | fam | ✓ 2026-11-24 d29 | `test_posture_set.py::test_a_locked_cable_in_hardened_reads_only_what_identifies_the_device` |
| Corrupt Deployment record refused | fam | ✓ 2026-10-28 b21 | fam | ✓ 2026-10-31 d5 | `test_deployment_authority.py::test_a_corrupt_record_is_never_absent` |
| **Device interface by transport** | | | | | |
| USB cable, request fixtures | ✓ 2026-10-24 a23 | ✓ 2026-10-24 b17 | ✓ 2026-11-06 c5 | ✓ 2026-11-06 d6 | `test_device_interface.py::test_every_request_fixture_against_the_device` |
| BLE, request fixtures | ✓ 2026-10-24 a23 | ✓ 2026-10-24 b17 | sim | ✓ 2026-11-08 d4 | `test_device_interface.py::test_a_paired_ble_phone_gets_hello`<br>`test_device_interface.py::test_settings_over_ble_follow_the_cli_table` |
| MQTT over TLS broker | ✓ 2026-11-05 m8 | ✓ 2026-10-24 b17 | n/a | n/a | `test_device_interface.py::test_hello_and_config_over_a_verified_broker`<br>`test_device_interface.py::test_an_unverified_broker_is_refused` |
| LoRa point to point, Companion as target | ✓ 2026-12-24 a66 | sim | fam | ✓ 2026-11-24 d27 | `test_lora_management.py::test_a_signed_request_runs_once_and_its_signed_result_comes_back` |
| LoRa management channel, Companion as target | sim | sim | fam | ✓ 2026-11-24 d28 | `test_lora_management.py::test_a_signed_request_runs_over_the_channel_with_the_same_result` |
| BLE PIN pairing, default-PIN refusals | ✓ 2026-10-24 a18 | ✓ 2026-10-21 b6 | sim | ✓ 2026-11-08 d4 | `test_companion_ble.py::test_a_wrong_pin_is_disconnected_and_nothing_is_carried`<br>`test_companion_ble.py::test_with_the_default_pin_management_is_refused_and_messaging_works` |
| Wi-Fi join, profile priority, failover | ✓ 2026-10-24 a19 | ✓ 2026-10-23 b9 | n/a | n/a | `test_companion_wifi.py::test_joins_the_highest_priority_visible_profile`<br>`test_companion_wifi.py::test_fails_over_when_the_network_disappears` |
| Connectivity mode (BLE or Wi-Fi) | ✓ 2026-10-24 a11 | ✓ 2026-10-21 b7 | n/a | n/a | `test_connectivity_mode.py::test_switching_back_and_forth_never_brings_up_both_stacks` |
| **Telemetry streams** | | | | | |
| Paged inventory stream over USB | ✓ 2026-10-28 a38 | fam | fam | ✓ 2026-11-23 d20 | `test_private_streams.py::test_inventory_snapshot_carries_every_contact_and_channel_once_and_no_secret` |
| Signed `logs` stream over MQTT | ✓ 2026-11-04 a24 | fam | n/a | n/a | `test_private_streams.py::test_a_signed_subscriber_takes_the_logs_over_a_verified_broker` |
| Screen stream (frames, PIN withheld) | ✓ 2026-11-06 a41 | ✓ 2026-11-12 a42 | sim | n/a | `test_telemetry_streams.py::test_a_screen_frame_arrives_in_parts_and_is_what_the_display_shows`<br>`test_telemetry_streams.py::test_a_frame_that_shows_the_pairing_pin_is_withheld` |
| Battery, LoRa counters in `status.get` | sim | ✓ 2026-11-23 b51 | sim | ✓ 2026-11-08 d4 | `test_device_interface.py::test_status_snapshot` |
| **Compact reports and standing instructions over LoRa** | | | | | |
| Compact report over LoRa, Companion as target | sim | sim | ✓ 2026-11-15 m25 | fam | `test_lora_management.py::test_a_companion_reports_only_on_its_bound_channel` |
| Standing instruction over LoRa, Companion as target | ✓ 2026-12-24 a66 | sim | ✓ 2026-11-15 m25 | fam | `test_lora_management.py::test_a_standing_instruction_runs_keeps_across_a_reboot_and_can_be_removed` |
| **Signed updates, by transport** | | | | | |
| USB serial or DFU, signed | ✓ 2026-11-11 a53 | ✓ 2026-11-08 b37 | ✓ 2026-11-08 c8 | ✓ 2026-11-11 d13 | `test_update_install.py::test_an_enrolled_device_installs_only_on_a_signed_offer`<br>`test_update_dfu.py::test_a_dfu_offer_resets_into_the_bootloader_and_the_new_image_attests` |
| Bad key and bad signature refused | ✓ 2026-11-11 a53 | ✓ 2026-11-08 b37 | fam | ✓ 2026-11-11 d13 | `test_updates.py::test_staging_refuses_a_wrong_signature_an_unknown_key_and_a_wrong_target` |
| BLE, signed | ✓ 2026-11-08 a32 | ✓ 2026-11-06 b30 | n/a | n/a | `test_update_install.py::test_a_signed_offer_over_ble_installs` |
| Broker push, signed | ✓ 2026-11-06 a39 | fam | n/a | n/a | `test_update_broker_push.py::test_a_whole_image_goes_over_a_companions_session_and_installs` |
| HTTPS download, signed | fam | ✓ 2026-11-05 m10 | n/a | n/a | `test_update_download.py::test_an_https_download_is_encrypted_and_the_digest_decides` |
| **Native messaging operations** | | | | | |
| `message.send` | ✓ 2026-11-04 a25 | fam | fam | ✓ 2026-11-23 d23 | `test_message_ops.py::test_a_direct_message_reaches_a_stock_receiver_and_its_ack_is_correlated`<br>`test_message_ops.py::test_a_channel_message_reaches_a_stock_receiver_and_ends_transmitted` |
| `inbox.list`, `inbox.ack` | ✓ 2026-11-05 a26 | fam | fam | ✓ 2026-11-24 d26 | `test_inbox.py::test_a_direct_message_is_read_and_the_stock_app_still_has_it`<br>`test_inbox.py::test_a_message_acknowledged_by_the_manager_is_still_the_stock_apps` |
| `message.deliver` | ✓ 2026-11-05 m2 | ✓ 2026-11-14 m20 | sim | sim | `test_message_deliver.py::test_a_supplied_message_reaches_the_stock_app_marked_and_nothing_goes_on_the_air` |
| Contacts: capacity and storage | ✓ 2026-10-22 a2 | fam | ✓ 2026-10-21 c1 | ✓ 2026-10-31 d2 | `test_contacts.py::test_capacity_and_cache_follow_the_heap_the_board_reports`<br>`test_contacts.py::test_app_sync_returns_every_stored_contact_beyond_the_cache` |
| Contact reads: `contact.capacity`, `audit.list` | ✓ 2026-11-12 a55 | fam | ✓ 2026-11-12 c10 | ✓ 2026-11-12 d14 | `test_companion_settings_ops.py::test_contact_capacity_gives_the_cli_figures`<br>`test_audit_list.py::test_the_history_newest_first_as_the_cli_has_it` |
| DM over LoRa, ACK confirmed | ✓ 2026-10-23 a14 | ✓ 2026-11-14 m19 | fam | ✓ 2026-11-14 m19 | `test_mesh_protocol.py::test_direct_message_is_acknowledged_flood_and_direct` |
| `rf.request` | ✓ 2026-12-12 a68 | fam | ✓ 2026-11-09 c9 | fam | `test_lora_management.py::test_a_signed_request_runs_once_and_its_signed_result_comes_back` |
| **Server-role settings and actions, `packet.transmit`** | | | | | |
| Neighbour, `packet.transmit`, `room.post`, server actions | n/a | n/a | n/a | n/a | n/a |
| **Continuity package, recovery, measurements** | | | | | |
| `deployment.continuity.export` | fam | ✓ 2026-11-23 b53 | fam | ✓ 2026-11-18 d17 | `test_continuity.py::test_a_member_stores_the_package_and_the_cable_exports_it_unchanged_across_a_reboot` |
| `device.reset` scopes | fam | ✓ 2026-11-23 b54 | fam | ✓ 2026-11-23 d22 | `test_device_reset.py::test_radio_goes_back_to_the_builds_default_and_nothing_else`<br>`test_device_reset.py::test_network_removes_every_stored_profile_and_keeps_the_rest`<br>`test_device_reset.py::test_contacts_removes_the_table_and_keeps_the_channels`<br>`test_device_reset.py::test_channels_keeps_only_the_public_one_and_the_contacts`<br>`test_device_reset.py::test_factory_is_the_native_reset` |
| `ble.bonds`, `ble.pin.get`, key export, `device.reset` bonds | sim | sim | sim | sim | `test_device_reset.py::test_bonds_are_counted_and_cleared_from_the_cable_only_at_the_next_ble_start`<br>`test_ble_pin.py::test_the_cable_reads_the_pin_before_and_after_enrolment_and_a_paired_phone_never`<br>`test_key_export.py::test_clear_with_no_record_wrapped_for_the_signing_member_once_enrolled` |
| Signed `posture.set` over a broker or LoRa | sim | sim | sim | sim | `test_deployment_authority.py::test_a_signed_posture_change_over_a_broker_lowers_and_raises`<br>`test_lora_management.py::test_a_signature_changes_the_posture_over_lora` |
| Factory reset by rescue-console `erase` | ✓ 2026-10-24 a13 | fam | sim | sim | `test_deployment_authority.py::test_the_rescue_erase_is_a_cable_recovery_and_clears_the_marker` |
| Upgrade keeps identity and contacts | ✓ 2026-10-24 a15 | ✓ 2026-10-24 b10 | ✓ 2026-11-06 c6 | ✓ 2026-11-06 m14 | none: the simulator runs one build, so no test upgrades from an older release |
| Clock unset until a real source sets it | ✓ 2026-11-05 m3 | fam | ✓ 2026-11-05 m4 | fam | `test_clock_known.py::test_a_message_has_no_received_time_until_the_clock_is_set`<br>`test_clock_known.py::test_a_contacts_time_runs_the_clock_on_but_does_not_set_it` |
| `clock.back` (cable) | ✓ 2026-11-05 a27 | fam | fam | ✓ 2026-11-23 d19 | `test_companion_settings_ops.py::test_clock_back_from_the_cable_goes_back_says_how_far_and_is_audited` |
| Heap and loop stack measured | ✓ 2026-10-24 a22 | ✓ 2026-10-24 b16 | ✓ 2026-11-09 c9 | ✓ 2026-11-01 d3 | none: a simulated node has no board heap or loop stack; CI bounds the stack from the call graph |
| Cable host that stops reading | fam | ✓ 2026-11-14 m21 | ✓ 2026-11-14 c14 | ✓ 2026-11-14 d15 | `test_lora_management.py::test_an_rf_reply_waits_for_room_behind_observations` |
| Large requests over the cable | ✓ 2026-11-13 a59 | fam | fam | ✓ 2026-11-23 d21 | `test_device_interface.py::test_a_request_split_over_several_frames`<br>`test_provenance.py::test_the_largest_config_apply_answers_signed_well_under_the_limit` |
| Duty-cycle floor by band | ✓ 2026-11-05 m1 | fam | fam | ✓ 2026-11-23 d18 | `test_duty_cycle.py::test_sustained_load_stays_within_the_regulatory_limit`<br>`test_duty_cycle.py::test_get_dutycycle_reports_band_limit_floor_and_use` |

## Repeater

| Capability | Heltec V3 | Heltec V4 | Wio L1 | T1000-E | Test |
|---|---|---|---|---|---|
| **Identity and enrolment** | | | | | |
| First provisioning | fam | ✓ 2026-11-08 m16 | ✓ 2026-11-14 c15 | ✓ 2026-11-06 d10 | `test_deployment_authority_server.py::test_first_provisioning_over_the_console_and_the_read_back` |
| Signed request accepted | ✓ 2026-11-05 m11 | ✓ 2026-11-05 m11 | ✓ 2026-11-14 c15 | ✓ 2026-11-14 d16 | `test_deployment_authority_server.py::test_a_signed_config_apply_runs_once_and_its_duplicate_and_replay_run_nothing` |
| Unsigned request refused | ✓ 2026-11-05 m12 | ✓ 2026-11-12 b44 | ✓ 2026-11-14 c15 | ✓ 2026-11-14 d16 | `test_deployment_authority_server.py::test_unsigned_writes_are_refused_once_enrolled_over_the_console` |
| Signed `deployment.reset` | fam | ✓ 2026-11-23 b57 | ✓ 2026-10-29 c2* | ✓ 2026-11-06 d10 | `test_deployment_authority_server.py::test_a_signed_reset_over_the_console_unenrols_and_keeps_the_rest` |
| Management-channel slot, `identity.rotate` | ✓ 2026-11-05 m11 | ✓ 2026-11-05 m11 | sim | sim | `test_mgmt_channel_server.py::test_the_cable_binds_the_one_slot_and_it_survives_a_reboot`<br>`test_identity_rotate.py::test_a_server_rotation_changes_the_key_drops_the_acl_and_keeps_the_rest` |
| **Device interface by transport** | | | | | |
| USB console, request fixtures | ✓ 2026-10-25 a29 | ✓ 2026-10-25 b18 | ✓ 2026-11-06 c5 | ✓ 2026-11-06 d6 | `test_device_interface_server.py::test_every_request_fixture_against_a_server` |
| BLE | n/a | n/a | n/a | n/a | n/a |
| MQTT over TLS broker | ✓ 2026-11-05 m12 | ✓ 2026-11-05 m12 | n/a | n/a | `test_server_mqtt.py::test_a_server_answers_the_device_interface_over_a_verified_broker` |
| LoRa point to point | ✓ 2026-12-24 a67 | ✓ 2026-11-08 m16 | ✓ 2026-11-14 c15 | ✓ 2026-11-14 d16 | `test_lora_management.py::test_a_signed_request_runs_once_and_its_signed_result_comes_back` |
| LoRa management channel | fam | ✓ 2026-11-08 m16 | sim | sim | `test_lora_management.py::test_a_signed_request_runs_over_the_channel_with_the_same_result` |
| Stock remote-admin CLI over LoRa | ✓ 2026-10-22 a7 | fam | sim | sim | `test_postures_admin.py::test_hardened_remote_admin_is_read_only_plus_reboot` |
| Long console lines (to 1,600 B, the limit before v0.3.21) | fam | ✓ 2026-11-04 b27 | sim | sim | `test_console_line.py::test_a_line_that_just_fits_still_runs` |
| Console request line of 4,096 B (`limits.line_bytes`) | fam | ✓ 2026-11-26 b60 | sim | sim | `test_device_interface_server.py::test_the_line_bound_counts_the_envelope_after_the_prefix` |
| nRF52 hardware watchdog | n/a | n/a | — | ✓ 2026-11-25 d33 | none: the simulator has no hardware watchdog |
| Reports kept for later (`keep`, `report.list`, `report.ack`), ESP32 flash path | fam | ✓ 2026-11-26 b62 | sim | sim | `test_kept_reports.py::test_a_keeping_instruction_keeps_signed_reports_nobody_heard`<br>`test_kept_reports.py::test_report_ack_releases_what_was_listed_and_a_reboot_keeps_the_rest` |
| **Telemetry streams** | | | | | |
| Signed `logs` stream over broker | ✓ 2026-11-05 m12 | ✓ 2026-11-05 m12 | n/a | n/a | `test_server_mqtt.py::test_signed_logs_over_a_verified_broker_on_a_server` |
| `runtime` stream, heap floor flag | fam | ✓ 2026-11-11 b42 | sim | sim | `test_heap_floor_server.py::test_the_runtime_stream_carries_heap_low_on_a_server` |
| `radio` stream counters over MQTT | fam | ✓ 2026-11-12 b47 | n/a | n/a | `test_server_mqtt.py::test_the_radio_counters_move_over_the_broker_and_a_signed_clear_zeroes_them` |
| Screen stream | ✓ 2026-11-06 a41 | sim | sim | n/a | `test_telemetry_streams.py::test_a_repeater_with_a_display_streams_it_over_the_console_and_one_without_has_no_stream` |
| **Compact reports and standing instructions over LoRa** | | | | | |
| Signed compact report over LoRa | fam | ✓ 2026-11-08 m16 | ✓ 2026-11-14 c15 | ✓ 2026-11-14 d16 | `test_lora_management.py::test_a_report_now_reaches_the_manager_signed_with_what_was_asked` |
| `standing.put`, `standing.remove` over LoRa | ✓ 2026-12-24 a67 | ✓ 2026-11-08 m16 | fam | ✓ 2026-11-14 d16 | `test_lora_management.py::test_a_standing_instruction_runs_keeps_across_a_reboot_and_can_be_removed` |
| Scheduled report runs, survives reboot | fam | ✓ 2026-11-08 m15 | sim | sim | `test_lora_management.py::test_a_standing_instruction_runs_keeps_across_a_reboot_and_can_be_removed` |
| **Signed updates, by transport** | | | | | |
| USB console, signed | fam | ✓ 2026-11-11 b41 | sim | sim | `test_update_server.py::test_a_signed_offer_over_the_console_installs` |
| BLE | n/a | n/a | n/a | n/a | n/a |
| Broker push, signed | sim | sim | n/a | n/a | `test_update_broker_push.py::test_a_whole_image_goes_over_the_session_and_installs` |
| HTTPS download, signed (offer over broker) | fam | ✓ 2026-11-12 b45 | n/a | n/a | `test_update_server.py::test_a_signed_offer_over_the_broker_has_the_server_fetch_the_image` |
| Serial DFU by the bootloader, signed | n/a | n/a | sim | sim | `test_update_dfu.py::test_a_dfu_offer_resets_into_the_bootloader_and_the_new_image_attests` |
| **Native messaging operations** | | | | | |
| `message.send`, inbox, `message.deliver`, contacts | n/a | n/a | n/a | n/a | n/a |
| **Server-role settings and actions, `packet.transmit`** | | | | | |
| `packet.transmit` | fam | ✓ 2026-11-14 b48 | ✓ 2026-11-14 m18 | ✓ 2026-11-14 m18 | `test_packet_transmit.py::test_a_repeater_transmits_a_captured_packet_once_and_a_stock_companion_receives_it` |
| Repeating beside a manager packet | sim | sim | ✓ 2026-11-14 m19 | fam | `test_packet_transmit.py::test_a_repeater_goes_on_repeating_beside_a_managers_packet` |
| `neighbour.list`, `discover.neighbors` | fam | ✓ 2026-11-12 b43 | ✓ 2026-11-06 c6 | fam | `test_server_actions_ops.py::test_the_repeater_lists_removes_and_discovers_neighbours` |
| Server reads: `board.get`, `sensor.list`, `gps.get`, `audit.list` | fam | ✓ 2026-11-12 b43 | fam | ✓ 2026-11-25 d32 | `test_server_settings_ops.py::test_board_get_is_a_read_of_what_the_board_can_tell`<br>`test_server_gps_sensor_ops.py::test_sensor_settings_list_in_pages_get_and_set`<br>`test_audit_list.py::test_the_repeater_console_has_it_too` |
| Signed `config.apply` of flood limits | fam | ✓ 2026-11-12 b46 | fam | ✓ 2026-11-25 d32 | `test_server_settings_ops.py::test_the_flood_limits_are_keys_of_the_cli_range` |
| Signed `stats.clear` over MQTT | fam | ✓ 2026-11-12 b47 | n/a | n/a | `test_server_mqtt.py::test_the_radio_counters_move_over_the_broker_and_a_signed_clear_zeroes_them` |
| Other v0.3.3 server settings and actions, signed | sim | sim | sim | sim | `test_server_actions_ops.py::test_stats_clear_temp_radio_and_clock_reset`<br>`test_server_actions_ops.py::test_the_packet_log_starts_stops_reads_in_pages_and_erases`<br>`test_server_settings_ops.py::test_the_board_writes_take_the_cli_answer` |
| Unsigned server writes refused (`log.*`, `clock.reset`, ...) | fam | ✓ 2026-11-12 b44 | fam | ✓ 2026-11-25 d32 | `test_server_actions_ops.py::test_an_enrolled_server_refuses_each_unsigned_write` |
| Stale remote-admin login refused, audited | fam | ✓ 2026-11-08 m6 | sim | sim | `test_stale_login.py::test_a_stale_login_is_refused_and_audited` |
| Duty-cycle floor | ✓ 2026-10-17 a8 | fam | fam | ✓ 2026-11-25 d32 | `test_duty_cycle.py::test_sustained_load_stays_within_the_regulatory_limit` |
| **Continuity package, recovery, measurements** | | | | | |
| `deployment.continuity.export` | fam | ✓ 2026-11-23 b59 | fam | ✓ 2026-11-25 d31 | `test_continuity.py::test_a_server_holds_and_exports_one_too` |
| `device.reset` scopes, factory reset | fam | ✓ 2026-11-23 b58 | fam | ✓ 2026-11-25 d30 | `test_device_reset.py::test_radio_goes_back_to_the_builds_default_and_nothing_else`<br>`test_device_reset.py::test_factory_is_the_native_reset` |
| Heap and loop stack with a verified session | ✓ 2026-11-05 m13 | ✓ 2026-11-05 m13 | fam | ✓ 2026-11-06 d10 | none: a simulated node has no board heap or loop stack; CI bounds the stack from the call graph |
| Role installed by serial DFU over a Companion's store | n/a | n/a | — | ✓ 2026-11-07 d7 | none: no simulator test starts one role on the store of another |

## Room server

| Capability | Heltec V3 | Heltec V4 | Wio L1 | T1000-E | Test |
|---|---|---|---|---|---|
| **Identity and enrolment** | | | | | |
| First provisioning | fam | ✓ 2026-11-08 m16 | fam | ✓ 2026-11-06 d8 | `test_deployment_authority_server.py::test_first_provisioning_over_the_console_and_the_read_back` |
| Signed request accepted | ✓ 2026-11-05 m11 | ✓ 2026-11-05 m11 | ✓ 2026-11-15 m22 | ✓ 2026-11-06 d8 | `test_deployment_authority_server.py::test_a_signed_config_apply_runs_once_and_its_duplicate_and_replay_run_nothing` |
| Unsigned request refused | ✓ 2026-11-05 m12 | ✓ 2026-11-12 b44 | fam | ✓ 2026-11-15 m23 | `test_deployment_authority_server.py::test_unsigned_writes_are_refused_once_enrolled_over_the_console` |
| Signed `deployment.reset` | fam | ✓ 2026-11-23 b57 | fam | ✓ 2026-11-06 d8 | `test_deployment_authority_server.py::test_a_signed_reset_over_the_console_unenrols_and_keeps_the_rest` |
| Management-channel slot, `identity.rotate` | ✓ 2026-11-05 m11 | ✓ 2026-11-05 m11 | sim | sim | `test_mgmt_channel_server.py::test_the_cable_binds_the_one_slot_and_it_survives_a_reboot`<br>`test_identity_rotate.py::test_a_server_rotation_changes_the_key_drops_the_acl_and_keeps_the_rest` |
| **Device interface by transport** | | | | | |
| USB console, request fixtures | fam | ✓ 2026-10-25 b19 | ✓ 2026-11-06 c5 | ✓ 2026-11-06 d8 | `test_device_interface_server.py::test_every_request_fixture_against_a_server` |
| BLE | n/a | n/a | n/a | n/a | n/a |
| MQTT over TLS broker | ✓ 2026-11-05 m12 | ✓ 2026-11-05 m12 | n/a | n/a | `test_server_mqtt.py::test_a_server_answers_the_device_interface_over_a_verified_broker` |
| LoRa point to point | fam | ✓ 2026-11-08 m16 | sim | sim | `test_lora_management.py::test_a_signed_request_runs_once_and_its_signed_result_comes_back` |
| LoRa management channel | fam | ✓ 2026-11-08 m16 | sim | sim | `test_lora_management.py::test_a_signed_request_runs_over_the_channel_with_the_same_result` |
| Stock remote-admin CLI over LoRa | sim | sim | sim | sim | `test_postures_admin.py::test_hardened_remote_admin_is_read_only_plus_reboot` |
| **Telemetry streams** | | | | | |
| Signed `logs` stream over broker | ✓ 2026-11-05 m12 | ✓ 2026-11-05 m12 | n/a | n/a | `test_server_mqtt.py::test_signed_logs_over_a_verified_broker_on_a_server` |
| Screen stream | — | — | — | n/a | none: no simulated Room server has a screen |
| **Compact reports and standing instructions over LoRa** | | | | | |
| Signed compact report over LoRa | fam | ✓ 2026-11-08 m16 | sim | sim | `test_lora_management.py::test_a_report_now_reaches_the_manager_signed_with_what_was_asked` |
| `standing.put`, `standing.remove` over LoRa | fam | ✓ 2026-11-08 m16 | sim | sim | `test_lora_management.py::test_a_standing_instruction_runs_keeps_across_a_reboot_and_can_be_removed` |
| **Signed updates, by transport** | | | | | |
| USB console, signed | fam | ✓ 2026-11-23 b55 | sim | sim | `test_update_server.py::test_a_signed_offer_over_the_console_installs` |
| BLE | n/a | n/a | n/a | n/a | n/a |
| Broker push, signed | sim | sim | n/a | n/a | `test_update_broker_push.py::test_a_whole_image_goes_over_the_session_and_installs` |
| HTTPS download, signed | sim | sim | n/a | n/a | `test_update_server.py::test_a_signed_offer_over_the_broker_has_the_server_fetch_the_image` |
| Serial DFU by the bootloader, signed | n/a | n/a | sim | sim | `test_update_dfu.py::test_a_dfu_offer_resets_into_the_bootloader_and_the_new_image_attests` |
| **Native messaging operations** | | | | | |
| `message.send`, inbox, `message.deliver`, contacts | n/a | n/a | n/a | n/a | n/a |
| **Server-role settings and actions, `packet.transmit`** | | | | | |
| `packet.transmit` | n/a | n/a | n/a | n/a | n/a |
| Server reads (`neighbour.list` answers not-on-this-device) | fam | ✓ 2026-11-12 b43 | fam | ✓ 2026-11-25 d32 | `test_server_settings_ops.py::test_board_get_is_a_read_of_what_the_board_can_tell`<br>`test_server_gps_sensor_ops.py::test_sensor_settings_list_in_pages_get_and_set` |
| Unsigned server writes refused (`room.post`, `log.*`, ...) | fam | ✓ 2026-11-12 b44 | fam | ✓ 2026-11-25 d32 | `test_server_actions_ops.py::test_an_enrolled_server_refuses_each_unsigned_write` |
| `room.post`, signed | fam | ✓ 2026-11-23 b56 | ✓ 2026-11-15 m22 | ✓ 2026-11-15 m22 | `test_server_actions_ops.py::test_the_room_server_posts` |
| Other v0.3.3 server settings and actions, signed | sim | sim | sim | sim | `test_server_actions_ops.py::test_stats_clear_temp_radio_and_clock_reset`<br>`test_server_actions_ops.py::test_the_packet_log_starts_stops_reads_in_pages_and_erases`<br>`test_server_settings_ops.py::test_the_board_writes_take_the_cli_answer` |
| Stale remote-admin login refused, audited | fam | ✓ 2026-11-08 m6 | sim | sim | `test_stale_login.py::test_a_stale_login_is_refused_and_audited` |
| **Continuity package, recovery, measurements** | | | | | |
| `deployment.continuity.export` | fam | ✓ 2026-11-23 b59 | fam | ✓ 2026-11-25 d31 | `test_continuity.py::test_a_server_holds_and_exports_one_too` |
| `device.reset` scopes, factory reset | fam | ✓ 2026-11-23 b58 | fam | ✓ 2026-11-25 d30 | `test_device_reset.py::test_radio_goes_back_to_the_builds_default_and_nothing_else`<br>`test_device_reset.py::test_factory_is_the_native_reset` |
| Heap and loop stack with a verified session | ✓ 2026-11-05 m13 | ✓ 2026-11-05 m13 | fam | ✓ 2026-11-06 d8 | none: a simulated node has no board heap or loop stack; CI bounds the stack from the call graph |
| Role installed by serial DFU over a Companion's store | n/a | n/a | — | ✓ 2026-11-07 d7 | none: no simulator test starts one role on the store of another |

## Operations no simulator test sees answered

An operation a role offers in `hello` is answered `ok` by that role in a simulator test, apart from these. `ci/matrix_check.py` fails a full run that finds another, or one of these answered after all.

| Operation | Roles | Why |
|---|---|---|
| `board.adc.set` | Repeater, Room server | the simulated board has no adjustable battery divider, so its answer is `unsupported` |

## Since v0.4.0

Almost every `✓` above is older than v0.4.0. The later checks are in [hardware evidence](HARDWARE_VERIFIED.md#v040-release-meshcore-1190-base), for v0.4.0 and for v0.4.1 to v0.4.21. Of the rows above that had no mark, they decide one: `rf.request` on a Heltec V3 Companion. The others repeat a row that has its `✓`, or check something no row names (discovery by mDNS, Wi-Fi back-off, the advert interval). What ran for v0.4.0 itself:

- **The release's own files flashed and read:** Heltec V3 Companion (standalone), Heltec V4 Repeater, Wio Tracker L1 USB Companion, T1000-E BLE Companion. No other board or role.
- **`cli.run` over USB:** Heltec V3, 30 of 30.
- **`report.now` and the duty window over USB:** Heltec V3, 8 of 8.
- **The nRF52 file-system guard:** Wio Tracker L1 only.
- **Protective sleep:** Heltec V3 and V4, as the evidence page words it. On the Wio Tracker L1 and T1000-E it is built since v0.4.1; only an armed guard on USB power has run on a Wio Tracker L1, with no sleep or wake.
- **Not run on a board:** a signed update onto any v0.4 release, a signed operation on an nRF52 board with the signing worker, a signed update over LoRa between two boards.

## Why a cell says n/a

- **Wi-Fi, MQTT and HTTPS download on the Wio Tracker L1 and T1000-E:** the boards have no Wi-Fi and no IP link.
- **BLE on a Repeater or Room server:** none, by design decision. Local management is the USB console.
- **BLE update on the Wio Tracker L1 and T1000-E:** none, by design decision. nRF52 updates are signed offers followed by the bootloader's serial DFU over USB, and on the Wio Tracker L1 Repeater and Room server also a staged image applied by the loader (since v0.4.3).
- **Serial DFU on a Heltec board:** ESP32 images are written by the device itself, not by a bootloader DFU.
- **Screen stream on the T1000-E:** the board has no screen.
- **Messaging operations on a Repeater or Room server:** Companion only.
- **`packet.transmit` on a Companion or Room server:** Repeater only.
- **Wi-Fi join, profiles and connectivity mode on the nRF52 boards:** no Wi-Fi.
- **A UF2 recovery on a Heltec board:** ESP32 images are written by the device itself, with no bootloader drive.
- **The nRF52 hardware watchdog on a Heltec board:** ESP32 builds already reset themselves on a hang.

## Limits worth knowing before trusting a cell

- A `*` cell ran on a test build that was not a release.
- Where a row names a hardware test peer, such as a Heltec V3 Companion acting as the manager's radio, the mark belongs to the board under test, not the peer.
- A BLE `✓` on the T1000-E Companion is 33 of 34 fixtures: the one failure is a fixture that sets a Wi-Fi key, which a board without Wi-Fi refuses by design.
- The T1000-E reset-scope cells (`d30`) cover every scope but `factory`: the board's node key had to stay for a Backend row. The factory reset over the interface on an nRF52 server role has no row.
- On the Heltec V4 Repeater, the console update (`b41`) was run with 1,024-byte chunks. Chunks of 2,304 bytes moved nothing because the console line limit was 1,600 bytes. It is 4,096 bytes from v0.3.21.
- A Wio Tracker L1 row marked `c8` was reported by the reference Backend's tooling through the Reader, not run by this repository's own tools.
- The row `m24`, LoRa management on the Wio Tracker L1 and T1000-E pair, does not say which board held the Room server and which the Repeater, so no cell takes a mark from it.
- The Heltec V4 screen cell (`a42`) is filed under the Heltec V3 heading in HARDWARE_VERIFIED, but the row itself names a Heltec V4 Companion.

## Known gaps

Every `sim` and every `—` above is a gap on hardware; a `fam` cell is not. One in a family whose other board also has no `✓`, or in a board-specific hardware row, is what conformance still needs. These are the larger ones.

- **LoRa management with a Companion as the target, on a Heltec board.** The T1000-E Companion answered on both paths, one hop (the Wio cells take `fam` from it). The Heltec V3 Companion answered point to point and returned the stored result for a resend under the same `xid` (`a66`); on the management channel its change took effect but the reply was lost. A flood across a hop and a Heltec V4 Companion as the target have no row. `rf.request` was admitted and its frame sent on a Heltec V3 (`a68`), with no reply recorded. Multi-frame replies still lose a frame now and then.
- **LoRa management of a Heltec V3 Repeater or Room server.** The V3 Repeater answered point to point and took `standing.put` and `standing.remove` (`a67`); on the management channel its change took effect but the reply was lost, and `report.now` was refused for the duty window in the same run. The V3 Room server has not been the target.
- **Room server on the Wio Tracker L1.** The fixtures (24 of 24), a stock GETTING_STARTED run and a signed `room.post` are recorded. First provisioning, an unsigned refusal, LoRa and updates are not.
- **Room server on the T1000-E.** Console fixtures, enrolment, a signed `room.post` and an unsigned request refused are recorded. No LoRa mark and no update. One LoRa management run on the Wio Tracker L1 and T1000-E pair names a Room server, but not which board held it.
- **Room server on the Heltec V3.** No fixture row for the Room server build. Rotation, broker interface and heap are recorded.
- **Channel-mode replies on the nRF52 server roles.** A `standing.put` or channel-mode request lost a frame on the air. So did the first frame of 2 of 6 channel replies; a resend returned the stored result.
- **Standing instructions that actually run (scheduled report, reboot) on anything but a Heltec V4 Repeater and a Wio Tracker L1 Companion.** The Wio run had no reboot.
- **Compact report cadence and airtime.** Cadence is measured on a Wio Tracker L1 Companion only (902.9 s, then 931.2 s, for every 900 s). Airtime per report has no hardware row.
- **BLE bonds, BLE PIN reads and key export on a board, and the `network` and `radio` reset scopes on a Companion.** Simulator only. The `contacts`, `channels` and `factory` scopes, and the redirect of `deployment` and `identity`, ran on a Heltec V4 and a T1000-E Companion. On the server roles every scope ran on the Heltec V4 and the T1000-E, and the factory reset on the Heltec V4 only.
- **Deployment continuity destroyed by Hardened.** Storage, export and destruction by a signed reset ran in both chip families on all three roles; destruction under Hardened ran in the simulator only.
- **Server-role actions and settings v0.3.3 added** beyond the flood limits and `stats.clear`, run for real on an enrolled board. Needs a signed request a reference Backend cannot send yet.
- **`packet.transmit` on the Heltec V3 Repeater.**
- **Signed updates on the server roles** by USB console on the nRF52 boards, by broker push, and by HTTPS download on the Room server.
- **Signed updates on the Heltec V3 by HTTPS download**, and on the Heltec V4 Companion by broker push.
- **Messaging on the nRF52 Companions:** `message.deliver`. `message.send` and `inbox.*` with a received message ran on the T1000-E.
- **T1000-E Companion over BLE:** the Reader connecting directly, and resource use under BLE and RF load together.
- **Wio Tracker L1 Companion over BLE:** no device-interface row.
- **Screen stream on the Wio Tracker L1**, and the stream over BLE or a broker on any board.
- **Factory reset over the interface** on the nRF52 server roles; the Companion has it in both chip families and the server roles on the Heltec V4. The rescue-console `erase` is recorded on the Heltec V3 only.
- **Software-only boards.** Other board environments get software checks only; they are not in this matrix.

## Evidence key

Each code is a row of [HARDWARE_VERIFIED](HARDWARE_VERIFIED.md) under the named heading, counted from the top of that table. The text is the row's feature column.

- `a2` Heltec V3: Adaptive contacts
- `a7` Heltec V3: CLI over LoRa (Repeater build)
- `a8` Heltec V3: Duty-cycle floor (Repeater)
- `a10` Heltec V3: Hardened posture (default PIN)
- `a11` Heltec V3: Device screen and button (standalone build)
- `a13` Heltec V3: Rescue console (standalone build)
- `a14` Heltec V3: Companion-to-Companion messaging over LoRa (with a Heltec V4 test board)
- `a15` Heltec V3: ESP-IDF 5.3: upgrade without erase (standalone)
- `a18` Heltec V3: ESP-IDF 5.3: BLE (NimBLE)
- `a19` Heltec V3: ESP-IDF 5.3: Wi-Fi + TLS MQTT (standalone)
- `a22` Heltec V3: ESP-IDF 5.3: loop task stack (standalone)
- `a23` Heltec V3: Device interface (standalone)
- `a24` Heltec V3: Logs over MQTT, signed (standalone, provisioned with the public test keys)
- `a25` Heltec V3: `message.send` over USB (standalone), to a Heltec V4 on stock MeshCore companion-v1.18.0
- `a26` Heltec V3: `inbox.list` and `inbox.ack` over USB (standalone), from a Wio Tracker L1 sending on a private setting
- `a27` Heltec V3: `clock back` over USB
- `a29` Heltec V3: Device interface (Repeater build, USB console)
- `a32` Heltec V3: Signed update over BLE on an enrolled board, from the real releases (standalone)
- `a38` Heltec V3: Paged inventory stream, Companion over USB, 100 made-up contacts
- `a39` Heltec V3: A push over a verified broker session with other requests beside it (enrolled, all ten streams, 1.74 MB, 0 ...
- `a41` Heltec V3: Screen stream, Companion and Repeater
- `a42` Heltec V3: Screen stream and message text, Normal and Hardened (Heltec V4 standalone Companion; Wio Tracker L1 Compani...
- `a46` Heltec V3: `identity.rotate` over a verified broker (standalone, public test keys, bench timing marks)
- `a53` Heltec V3: † v0.3.0 signed update over USB from the signed v0.2.1, from the release's own assets (standalone)
- `a55` Heltec V3: v0.3.3 Companion interface keys and reads (standalone, enrolled on the reference Backend, the release's image in both app slots)
- `a59` Heltec V3: Large requests over the USB cable (v0.3.5 standalone, enrolled on the reference Backend, the release's image in both app slots)
- `a64` Heltec V3: The channel favourite field on a standalone Companion (v0.3.21 release image)
- `a65` Heltec V3: Heap with a TLS broker session, and a reconnect (v0.3.20 release)
- `a66` Heltec V3: LoRa management with a Companion as the target (Heltec V3 standalone Companion, enrolled with the public test keys; a Heltec V4 Companion ...
- `a67` Heltec V3: LoRa management with a Repeater as the target (Heltec V3 Repeater, the v0.4.20 `Heltec_v3_repeater` image ...
- `a68` v0.4.1 to v0.4.21 releases: v0.4.14 on a Heltec V3 Companion, `rf.request` just after boot: `busy` while the duty window was full, then admitted and its frame sent (no reply recorded)
- `b6` Heltec V4: Default-PIN BLE refusals
- `b7` Heltec V4: Connectivity mode
- `b9` Heltec V4: Wi-Fi failover between two access points
- `b10` Heltec V4: ESP-IDF 5.3: upgrade without erase (standalone)
- `b16` Heltec V4: ESP-IDF 5.3: loop task stack (standalone)
- `b17` Heltec V4: Device interface (standalone)
- `b18` Heltec V4: Device interface (Repeater build, USB console)
- `b19` Heltec V4: Device interface (Room server build, USB console)
- `b20` Heltec V4: Authority layer (standalone, USB)
- `b21` Heltec V4: Authority layer: corrupt record over USB
- `b27` Heltec V4: Longest interface line on the Repeater's native USB
- `b28` Heltec V4: `identity.rotate` over a verified broker (standalone Companion, few contacts)
- `b30` Heltec V4: Signed update over BLE, enrolled (standalone)
- `b37` Heltec V4: † v0.2.1 signed update over USB from the signed v0.2.0, from the release's own assets (standalone)
- `b39` Heltec V4: Unsigned cable, enrolled, in Hardened (standalone)
- `b41` Heltec V4: † v0.3.1 signed update over the console from the signed v0.3.0, from the release's own assets (Repeater, `h...
- `b42` Heltec V4: Heap floor on a server build (Repeater, the v0.3.0 release)
- `b43` Heltec V4: v0.3.3 Repeater and Room server reads (enrolled on the reference Backend, the release's images in both app slots)
- `b44` Heltec V4: v0.3.3 Repeater and Room server writes over an unsigned cable (enrolled)
- `b45` Heltec V4: v0.3.3 by a signed update from a reference Backend (Repeater, enrolled, from v0.3.2)
- `b46` Heltec V4: Flood limits by a signed `config.apply` from a reference Backend (v0.3.3 Repeater, enrolled)
- `b47` Heltec V4: `stats.clear` signed by a reference Backend over MQTT (v0.3.3 Repeater, enrolled)
- `b51` Heltec V4: `status.get` battery and LoRa counters (standalone Companion, v0.3.17)
- `b52` Heltec V4: Management-channel slot over the cable (standalone Companion, v0.3.17)
- `b53` Heltec V4: Continuity package storage (standalone Companion, v0.3.17)
- `b54` Heltec V4: `device.reset` scopes over the cable (standalone Companion, v0.3.17)
- `b55` Heltec V4: † v0.3.17 signed update over the console from the signed v0.3.16 (Room server)
- `b56` Heltec V4: `room.post` signed, and busy, revert and replay over the console (Room server, v0.3.17)
- `b57` Heltec V4: Signed `deployment.reset` over the console (Repeater and Room server, v0.3.17)
- `b58` Heltec V4: `device.reset` scopes and the factory reset over the console (Repeater and Room server, v0.3.17)
- `b59` Heltec V4: Continuity package storage over the console (Repeater and Room server, v0.3.17)
- `b60` Heltec V4: Console request line of 4,096 bytes (Repeater, v0.3.21)
- `b61` Heltec V4: The v0.3.22 Repeater release image
- `b62` Heltec V4: Reports kept for later (Repeater, main build 24d743bd)
- `b48` Heltec V4: `packet.transmit` on a Repeater (`heltec_v4_repeater`, main 13fcd703, enrolled with the public test authori...
- `c1` Wio Tracker L1: Adaptive contacts capacity
- `c2` Wio Tracker L1: nRF52 interface worker
- `c5` Wio Tracker L1: Device interface (Companion USB, Repeater and Room server console)
- `c6` Wio Tracker L1: `GETTING_STARTED` walked from a fresh clone, Repeater and USB Companion builds
- `c8` Wio Tracker L1: v0.2.0 signed update through the Reader over USB (`WioTrackerL1_companion_radio_usb`), run by the reference Backend's tooling...
- `c9` Wio Tracker L1: Loop stack through the Companion's radio paths (v0.2.1 USB Companion, unenrolled, Heltec V3 as the peer, pr...
- `c10` Wio Tracker L1: v0.3.3 by release DFU over v0.3.2 (USB Companion, enrolled on the reference Backend)
- `c14` Wio Tracker L1: A cable host that stops reading (USB Companion; main 13fcd703, then the build with the fix, the fix)
- `c15` Wio Tracker L1: Repeater management over LoRa (Repeater package, enrolled with the public test keys; Heltec V4 standalone C...
- `c16` Wio Tracker L1: 12-hour soak under a standing USB hold (USB Companion, v0.3.20)
- `c17` Wio Tracker L1: The v0.3.21 release package by serial DFU (USB Companion)
- `c18` Wio Tracker L1: A bootloader DFU cut, and what recovers it (USB Companion, v0.3.20 and v0.3.21)
- `d1` SenseCAP T1000-E: Public T1000-E Companion USB build, enrolled
- `d2` SenseCAP T1000-E: Companion on a board carrying the private firmware's data
- `d3` SenseCAP T1000-E: Companion heap and loop stack (USB build)
- `d4` SenseCAP T1000-E: Device interface over BLE (`t1000e_companion_radio_ble`), a PIN of the device's own
- `d5` SenseCAP T1000-E: Management writes with the private firmware's Deployment record
- `d6` SenseCAP T1000-E: Device interface (Companion USB, Repeater console)
- `d7` SenseCAP T1000-E: Repeater and Room server on a store left by a Companion, serial DFU with no erase
- `d8` SenseCAP T1000-E: Room server on cleared marker pages
- `d10` SenseCAP T1000-E: Repeater enrolment with the public test keys (`tools/mecon_worker_hw.py`)
- `d13` SenseCAP T1000-E: v0.3.1 signed update through the bootloader from the signed v0.3.0, from the release's own assets (`t1000e_...
- `d14` SenseCAP T1000-E: v0.3.3 by release DFU over v0.3.2 (USB Companion, enrolled on the reference Backend)
- `d15` SenseCAP T1000-E: A cable host that stops reading (USB Companion; main 13fcd703, then the build with the fix, the fix)
- `d16` SenseCAP T1000-E: Repeater management over LoRa (Repeater package, enrolled with the public test keys; Heltec V4 standalone C...
- `d17` SenseCAP T1000-E: Continuity package storage (SenseCAP T1000-E USB Companion, v0.3.8, enrolled with the public test authority, over its cable)
- `d18` SenseCAP T1000-E: `get dutycycle` (USB Companion, v0.3.17)
- `d19` SenseCAP T1000-E: `clock back` over USB (USB Companion, v0.3.17)
- `d20` SenseCAP T1000-E: Paged inventory stream over USB (USB Companion, v0.3.17)
- `d21` SenseCAP T1000-E: Large requests over the USB cable (USB Companion, v0.3.17)
- `d22` SenseCAP T1000-E: `device.reset` scopes over the cable (USB Companion, v0.3.17)
- `d23` SenseCAP T1000-E: `message.send` on a private channel (USB Companion, v0.3.17)
- `d24` SenseCAP T1000-E: Replay and the reserved mark (USB Companion, v0.3.17)
- `d25` SenseCAP T1000-E: Signed `identity.rotate` (USB Companion, v0.3.17)
- `d26` SenseCAP T1000-E: `inbox.list`, `inbox.ack` with a received message (USB Companion, v0.3.19)
- `d27` SenseCAP T1000-E: Device interface over LoRa point to point, Companion as target (USB Companion, v0.3.19)
- `d28` SenseCAP T1000-E: Device interface on the LoRa management channel, Companion as target (USB Companion, v0.3.19)
- `d29` SenseCAP T1000-E: Hardened posture and locked reads over the cable (USB Companion, v0.3.19)
- `d30` SenseCAP T1000-E: `device.reset` scopes over the console (Repeater and Room server, v0.3.19)
- `d31` SenseCAP T1000-E: Continuity package storage over the console (Repeater and Room server, v0.3.19)
- `d32` SenseCAP T1000-E: Server reads, unsigned writes, flood limits, duty floor (Repeater and Room server, v0.3.19)
- `d33` SenseCAP T1000-E: The nRF52 hardware watchdog (Repeater, build of the change)
- `m1` More than one board: `get dutycycle` per band (Heltec V3 standalone Companion)
- `m2` More than one board: `message.deliver` (Heltec V3 standalone Companion, USB)
- `m3` More than one board: Clock unset until a real source sets it (Heltec V3)
- `m4` More than one board: Clock unset until a real source sets it (Wio Tracker L1)
- `m6` More than one board: A stale login refused and audited (Heltec V4 Repeater, then Room server, as the server; Heltec V3 standalon...
- `m7` More than one board: Public Wio Tracker L1 Companion USB build
- `m8` More than one board: `online` means requests are accepted (Heltec V3 standalone Companion, verified broker)
- `m10` More than one board: HTTPS download beside a verified broker session (Heltec V4 standalone Companion, test key, budget lowered)
- `m11` More than one board: Management-channel slot and `identity.rotate` (Heltec V3 and V4, Repeater and Room server, USB console)
- `m12` More than one board: Device interface over a TLS-verified broker (Heltec V3 and V4, Repeater and Room server)
- `m13` More than one board: Repeater and Room server heap with a verified session (Heltec V3, V4)
- `m14` More than one board: USB Companion build over an earlier build, by serial DFU (`t1000e_companion_radio_usb`)
- `m15` More than one board: A standing instruction runs over LoRa (Heltec V4 Repeater, Heltec V3 standalone Companion as the manager's ...
- `m16` More than one board: LoRa management, point to point and on the management channel (Heltec V4 Repeater, then Room server; Heltec...
- `m18` More than one board: `packet.transmit` from two Repeaters (Wio Tracker L1 and SenseCAP T1000-E Repeaters, test keys; Heltec V4 s...
- `m19` More than one board: Repeating beside a manager packet, and two Companions through a Repeater with no Backend (Heltec V4 and Sen...
- `m20` More than one board: `message.deliver` bounds (Heltec V4 standalone Companion, USB)
- `m21` More than one board: A cable host that stops reading, control (Heltec V4 standalone Companion, main 13fcd703, no fix)
- `m22` More than one board: Room server console with the public test keys (Wio Tracker L1 and SenseCAP T1000-E, v0.3.7)
- `m23` More than one board: `log.read` on a Room server console (SenseCAP T1000-E, v0.3.7, test keys)
- `m24` More than one board: LoRa management to a Room server and a Repeater (Wio Tracker L1 and SenseCAP T1000-E, each as the other's USB Companion manager, v0.3.7)
- `m25` More than one board: A standing report with the manager's Backend away (Seeed Wio Tracker L1 USB Companion as the target, v0.3.6)
