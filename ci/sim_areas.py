"""The source areas of the simulator plan (ci/sim_plan.py, Issue #44): which simulator test files cover which firmware
sources. A pull request that changes only files placed in areas runs those areas' tests instead of the whole suite.

Every tracked file under src/, examples/ and variants/ is in exactly one of four places (sim/tests/test_sim_areas.py fails
with the file's name when a new one is in none):

- SHARED: sources every test runs through: the mesh core, the device-interface core, the storage classes the roles compile,
  and the simulator's own variant. A change to one runs every test.
- ROLES: a role's own sources (its example directory), which no other role compiles. A change to one runs the tests that
  boot that role (sim/boots.py reads which from the tests) and the shared mesh tests (Issue #171).
- AREAS: sources one part of the firmware owns, with the test files that cover them. A file may name more than one area
  (the longest matching path wins; at equal length the areas are added together).
- NOT_BUILT: sources no simulated board compiles: the other boards' variants (the board builds cover them), and
  hardware-only classes the simulator has no build flag for. They add no tests of their own; see sim_plan.py.

A path ending in "/" places every file under it. When unsure whether a test covers an area it is listed: a test run too
many costs minutes, a test left out costs a missed failure.
"""

TESTS = "sim/tests/"


def tests(names):
    """"a b" -> ["sim/tests/test_a.py", "sim/tests/test_b.py"]."""
    return tuple(TESTS + "test_" + n + ".py" for n in names.split())


# Sources every test runs through.
SHARED = (
    "src/Dispatcher.cpp", "src/Dispatcher.h", "src/Identity.cpp", "src/Identity.h",
    "src/Mesh.cpp", "src/Mesh.h", "src/MeshCore.h", "src/Packet.cpp", "src/Packet.h", "src/Utils.cpp",
    "src/Utils.h", "src/helpers/AbstractBridge.h", "src/helpers/AdvertDataHelpers.cpp",
    "src/helpers/AdvertDataHelpers.h", "src/helpers/ArduinoHelpers.h", "src/helpers/AtomicFile.h",
    "src/helpers/BaseChatMesh.cpp",
    "src/helpers/BaseChatMesh.h", "src/helpers/ClientACL.cpp", "src/helpers/ClientACL.h",
    "src/helpers/CompanionNodePrefs.h", "src/helpers/ConfigSerializer.cpp", "src/helpers/ConfigSerializer.h",
    "src/helpers/CryptoRNG.h", "src/helpers/DebugRing.cpp", "src/helpers/DebugRing.h",
    "src/helpers/iface/DebugOps.cpp", "src/helpers/iface/DebugOps.h", "src/helpers/DynamicConfigSerializer.cpp",
    "src/helpers/DynamicConfigSerializer.h",
    "src/helpers/EntropyPool.h",
    "src/helpers/IdentityStore.cpp", "src/helpers/IdentityStore.h", "src/helpers/KeyValueStore.h",
    "src/helpers/MeconVersion.h", "src/helpers/MeshEventListener.h", "src/helpers/MsgEvents.cpp", "src/helpers/MsgEvents.h",
    "src/helpers/NrfFlashWords.h", "src/helpers/NrfWorker.cpp",
    "src/helpers/NrfWorker.h", "src/helpers/PassBlame.h", "src/helpers/PrefsBatch.h",
    "src/helpers/ReplyEchoGuard.h", "src/helpers/RoutingPolicy.h", "src/helpers/SimpleMeshTables.h",
    "src/helpers/StaticPoolPacketManager.cpp", "src/helpers/StaticPoolPacketManager.h",
    "src/helpers/StatsFormatHelper.h", "src/helpers/TransportKeyStore.cpp", "src/helpers/TransportKeyStore.h",
    "src/helpers/TxtDataHelpers.cpp", "src/helpers/TxtDataHelpers.h", "src/helpers/UTF8Helpers.h",
    "src/helpers/esp32/NativeUsbTx.h", "src/helpers/esp32/SpiffsBoot.h", "src/helpers/iface/DeviceMeta.h",
    "src/helpers/iface/FmcPing.h", "src/helpers/iface/IfaceCache.h", "src/helpers/iface/IfaceConfig.cpp",
    "src/helpers/iface/IfaceConfig.h", "src/helpers/iface/IfaceDispatch.cpp", "src/helpers/iface/IfaceDispatch.h",
    "src/helpers/iface/IfaceEnvelope.cpp", "src/helpers/iface/IfaceEnvelope.h",
    "src/helpers/iface/IfaceFrames.cpp", "src/helpers/iface/IfaceFrames.h", "src/helpers/iface/IfaceJson.cpp",
    "src/helpers/iface/IfaceJson.h", "src/helpers/iface/JobFsStore.h", "src/helpers/iface/JobService.cpp",
    "src/helpers/iface/JobService.h", "src/helpers/iface/Jobs.h", "src/helpers/iface/PacketTransmit.h",
    "src/helpers/iface/RawHeader.h", "src/helpers/iface/ScreenFeed.h", "src/helpers/iface/SharedOps.h",
    "src/helpers/iface/StandingOps.cpp",
    "src/helpers/iface/StandingOps.h", "src/helpers/iface/jsmn.h", "variants/sim/",
)

# A role's own sources, which only that role's simulated boards compile (test_sim_areas.py follows the includes to check it).
ROLES = {
    "companion": ("examples/companion_radio/", "src/helpers/LazySaveRetry.h"),
    "repeater": ("examples/simple_repeater/",),
    "room_server": ("examples/simple_room_server/",),
    "sensor": ("examples/simple_sensor/",),
}

# The mesh tests a role change runs as well as the tests that boot the role: what every role does on the air.
ROLE_SHARED_TESTS = tests("mesh mesh_protocol")

# Sources the simulator never builds. The other boards' variants are built by the board builds (ci/board_plan.py), not
# here; src/ entries are hardware-only classes behind flags no simulated environment sets.
NOT_BUILT = (
    "variants/",   # every board but the simulator (variants/sim/ is SHARED, a longer path)
    "src/armstubs.cpp",   # stubs for the ARM board builds
    # no simulated board's sources include these (the board classes, the hardware clocks, the image descriptor)
    "src/helpers/AutoDiscoverRTCClock.cpp", "src/helpers/AutoDiscoverRTCClock.h", "src/helpers/ESP32Board.cpp",
    "src/helpers/ESP32Board.h", "src/helpers/MeconImageDesc.cpp", "src/helpers/NRF52Board.cpp",
    "src/helpers/NRF52Board.h", "src/helpers/NrfFlashWords.cpp", "src/helpers/RTC_RX8130CE.cpp",
    "src/helpers/RTC_RX8130CE.h", "src/helpers/RefCountedDigitalPin.h",
    "src/helpers/bridges/", "src/helpers/esp32/ESPNOWRadio.cpp", "src/helpers/esp32/ESPNOWRadio.h",
    "src/helpers/esp32/TBeamBoard.cpp", "src/helpers/esp32/TBeamBoard.h", "src/helpers/ethernet/RAK13800/",
    "src/helpers/ethernet/ch390/", "src/helpers/radiolib/CustomLLCC68.h",
    "src/helpers/radiolib/CustomLLCC68Wrapper.h", "src/helpers/radiolib/CustomLR1110.h",
    "src/helpers/radiolib/CustomLR1110Wrapper.h", "src/helpers/radiolib/CustomLR1121.h",
    "src/helpers/radiolib/CustomLR1121Wrapper.h", "src/helpers/radiolib/CustomLR2021.h",
    "src/helpers/radiolib/CustomLR2021Wrapper.h", "src/helpers/radiolib/CustomSTM32WLx.h",
    "src/helpers/radiolib/CustomSTM32WLxWrapper.h", "src/helpers/radiolib/CustomSX1262.h",
    "src/helpers/radiolib/CustomSX1262Wrapper.h", "src/helpers/radiolib/CustomSX1268.h",
    "src/helpers/radiolib/CustomSX1268Wrapper.h", "src/helpers/radiolib/CustomSX1276.h",
    "src/helpers/radiolib/CustomSX1276Wrapper.h", "src/helpers/radiolib/LR11x0Reset.h",
    "src/helpers/radiolib/SX126xReset.h", "src/helpers/sensors/AirohaGpsDriver.h",
    "src/helpers/sensors/GpsDriver.h", "src/helpers/sensors/MicroNMEALocationProvider.h",
    "src/helpers/sensors/NmeaGpsDriver.h", "src/helpers/sensors/RakI2cGpsDriver.h",
    "src/helpers/sensors/RakLocationProvider.h", "src/helpers/stm32/",
)

AREAS = {
    "mqtt": {
        # The MQTT client and its transports (MqttNetEsp32.cpp is the board's network class: the simulator builds sim_mqtt_net.cpp in its place, so the tests cover the client logic it shares).
        "paths": (
            "src/helpers/mqtt/MqttController.cpp", "src/helpers/mqtt/MqttController.h", "src/helpers/mqtt/MqttCore.cpp",
            "src/helpers/mqtt/MqttCore.h", "src/helpers/mqtt/MqttNet.h", "src/helpers/mqtt/MqttNetEsp32.cpp",
            "src/helpers/mqtt/MqttWs.cpp", "src/helpers/mqtt/MqttWs.h", "src/helpers/mqtt/MqttWsClient.cpp",
            "src/helpers/mqtt/MqttWsClient.h",
        ),
        "tests": tests("""
            companion_mqtt mqtt_interleave mqtt_nonblocking mqtt_ws mqtt_broker_roles server_mqtt
            broker_switch_replay disconnect_before_reboot net_restart net_profile_ops
            update_broker_push update_mqtt_bound update_download connectivity_mode connmode_reply
            report_connectivity companion_wifi companion_cli_secrets companion_transport
            companion_frame_gate postures_companion provenance device_id_binding debug_events
        """),
    },
    "wifi": {
        # The Wi-Fi controller and the serial Wi-Fi interface.
        "paths": (
            "src/helpers/wifi/SerialWifiInterface.cpp", "src/helpers/wifi/SerialWifiInterface.h",
            "src/helpers/wifi/WifiController.cpp", "src/helpers/wifi/WifiController.h", "src/helpers/wifi/WifiCore.cpp",
            "src/helpers/wifi/WifiCore.h",
        ),
        "tests": tests("""
            companion_wifi companion_cli_secrets companion_mqtt server_mqtt net_restart
            no_wifi_companion connectivity_mode connmode_reply report_connectivity companion_transport
            mqtt_broker_roles net_profile_ops mqtt_interleave mqtt_nonblocking companion_frame_gate
            postures_companion
        """),
    },
    "net_profiles": {
        # The Wi-Fi and broker profile stores, the network settings keys and commands, connectivity mode: the keys the interface and the CLI read and write on every role (lora_management reads the profile passwords over LoRa).
        "paths": (
            "src/helpers/cli/CliMqtt.h", "src/helpers/cli/NetConsole.h", "src/helpers/connmode/",
            "src/helpers/iface/IfaceNetKeys.inc", "src/helpers/iface/NetProfileHost.cpp",
            "src/helpers/iface/NetProfileOps.cpp", "src/helpers/iface/NetProfileOps.h",
            "src/helpers/mqtt/MqttProfiles.cpp", "src/helpers/mqtt/MqttProfiles.h", "src/helpers/net/",
            "src/helpers/wifi/WifiProfiles.cpp", "src/helpers/wifi/WifiProfiles.h",
        ),
        "tests": tests("""
            companion_mqtt mqtt_interleave mqtt_nonblocking mqtt_ws mqtt_broker_roles server_mqtt
            broker_switch_replay disconnect_before_reboot net_restart net_profile_ops
            update_broker_push update_mqtt_bound update_download connectivity_mode connmode_reply
            report_connectivity companion_wifi companion_cli_secrets companion_transport
            companion_frame_gate postures_companion provenance device_id_binding no_wifi_companion
            cli_run cli_unified companion_remote_cli deployment_authority device_interface
            device_interface_server device_ops device_reset server_actions_ops server_gps_sensor_ops
            ui_captures telemetry_streams private_streams lora_management cli_reference_sync
        """),
    },
    "battery": {
        # The battery guard, level and protective sleep.
        "paths": (
            "src/helpers/BatteryGuard.h", "src/helpers/BatteryGuardCfg.h", "src/helpers/BatteryGuardPrefs.h",
            "src/helpers/BatteryLevel.h", "src/helpers/BatterySleep.h", "src/helpers/BatterySleepEsp32.cpp",
            "src/helpers/BatterySleepNrf52.cpp", "src/helpers/BatterySleepNrf52.h", "src/helpers/BatterySleepRun.h",
            "src/helpers/BusyGate.h",
        ),
        "tests": tests("""
            battery_guard battery_level battery_sleep cli_run device_interface server_settings_ops
            telemetry_streams
        """),
    },
    "diagnostics": {
        # Boot, heap, hang and uptime diagnostics, the reboot loop.
        "paths": (
            "src/helpers/BootGuard.h", "src/helpers/BootPresence.h", "src/helpers/BootTimes.h", "src/helpers/BootTrace.h",
            "src/helpers/ExternalWatchdogManager.h", "src/helpers/HangCrumb.h", "src/helpers/HeapFloor.h",
            "src/helpers/HeapWatch.h", "src/helpers/MemStats.h", "src/helpers/RebootLoop.cpp", "src/helpers/RebootLoop.h",
            "src/helpers/Uptime.h",
        ),
        "tests": tests("""
            boot_times hang_crumb heap_floor heap_floor_server heap_watch uptime contacts mecon_version
            telemetry_streams disconnect_before_reboot net_restart device_ops malformed_input
        """),
    },
    "duty": {
        # Duty cycle, adverts, radio preferences and the radio wrappers.
        "paths": (
            "src/helpers/AdvertBudget.h", "src/helpers/CommonRadioPrefs.cpp", "src/helpers/CommonRadioPrefs.h",
            "src/helpers/DutyWindow.h", "src/helpers/RegulatoryDutyCycle.cpp", "src/helpers/RegulatoryDutyCycle.h",
            "src/helpers/RxDelay.h", "src/helpers/iface/IfaceRadioKeys.inc", "src/helpers/radiolib/RadioLibWrappers.cpp",
            "src/helpers/radiolib/RadioLibWrappers.h",
        ),
        "tests": tests("""
            advert_budget duty_cycle duty_roles ether_physics lockstep toa radio_prefs
            observation_counters observation_fields report_counters mesh mesh_protocol packet_transmit
            rf_relay lora_management region_neutral server_settings_ops update_lora_radio
            malformed_input sensor
        """),
    },
    "contacts": {
        # The contact store, channels and their interface operations.
        "paths": (
            "src/helpers/ChannelDetails.h", "src/helpers/ChannelFavourite.h", "src/helpers/ContactInfo.h",
            "src/helpers/ContactPlatform.h", "src/helpers/ContactStore.cpp", "src/helpers/ContactStore.h",
            "src/helpers/iface/ChannelOps.cpp", "src/helpers/iface/ChannelOps.h", "src/helpers/iface/ContactOps.cpp",
            "src/helpers/iface/ContactOps.h", "src/helpers/iface/IfaceContactPolicyKeys.inc",
        ),
        "tests": tests("""
            contacts contacts_small_fs contact_ops contact_policy_keys contact_type channel_ops
            channel_favourite inventory_after_write boot_times clock_known companion_settings_ops
            companion_frame_gate companion_remote_cli companion_discovery delegates device_interface
            device_reset identity_rotate inbox message_ops message_deliver mesh mesh_protocol
            upstream_119 atomic_blobs_acl atomic_storage operations_matrix mgmt_channel private_streams
            telemetry_streams screen_privacy kept_reports posture_set postures_companion
        """),
    },
    "messages": {
        # Messages and the inbox over the interface.
        "paths": (
            "src/helpers/iface/InboxOps.cpp", "src/helpers/iface/InboxOps.h", "src/helpers/iface/MessageOps.cpp",
            "src/helpers/iface/MessageOps.h",
        ),
        "tests": tests("""
            message_ops message_deliver inbox mesh mesh_protocol channel_favourite upstream_119
            inventory_after_write screen_privacy companion_transport contacts channel_ops msg_events
        """),
    },
    "regions": {
        # Region tree, scopes and region-neutral forwarding.
        "paths": (
            "src/helpers/RegionMap.cpp", "src/helpers/RegionMap.h", "src/helpers/iface/RegionOps.cpp",
            "src/helpers/iface/RegionOps.h", "src/helpers/iface/ScopeOps.cpp", "src/helpers/iface/ScopeOps.h",
        ),
        "tests": tests("""
            regions region_map region_neutral region_scope_replay scope server_actions_ops
            server_settings_ops device_ops device_reset message_ops lora_management result_schemas
            cli_reference_sync rf_relay repeater_cli
        """),
    },
    "authority": {
        # The Deployment authority, signing, postures and identity.
        "paths": (
            "src/helpers/Posture.h", "src/helpers/deployment/", "src/helpers/iface/DelegateSeal.cpp",
            "src/helpers/iface/DelegateSeal.h", "src/helpers/iface/DeployAuth.cpp", "src/helpers/iface/DeployAuth.h",
            "src/helpers/iface/DevIdHello.h", "src/helpers/iface/DevIdSig.h", "src/helpers/iface/DeviceId.h",
            "src/helpers/iface/IdentityRotation.cpp", "src/helpers/iface/IdentityRotation.h",
            "src/helpers/iface/IdentityRotationFile.h", "src/helpers/iface/KeyExportOps.cpp",
            "src/helpers/iface/KeyExportOps.h", "src/helpers/iface/KeyWrap.cpp", "src/helpers/iface/KeyWrap.h",
            "src/helpers/iface/Provenance.cpp", "src/helpers/iface/Provenance.h", "src/helpers/iface/SignDispatch.h",
        ),
        "tests": tests("""
            continuity delegates deployment_authority deployment_authority_server device_id_binding
            identity_rotate key_export posture_set postures_admin postures_companion provenance
            cache_caller repeater_prvkey stale_login audit_list companion_frame_gate
            companion_transport device_interface device_interface_server device_ops device_reset
            result_schemas mgmt_channel mgmt_channel_server cli_run lora_management private_streams
            telemetry_streams kept_reports ble_pin broker_switch_replay jobs lora_ota_manager
            update_install updates debug_events shared_ops
        """),
    },
    "updates": {
        # Signed updates (and the nRF52 apply loader under src/loader/); lora_management lists the operations a build carries.
        "paths": (
            "src/helpers/updates/", "src/loader/",
        ),
        "tests": tests("""
            updates update_broker_push update_dfu update_download update_floor_recover update_install
            update_loader_board update_lora update_lora_deflate update_lora_radio update_mqtt_bound
            update_stage_board release_set lora_ota_manager operations_matrix battery_sleep posture_set
            mqtt_broker_roles device_interface device_interface_server result_schemas lora_management
            boot_times identity_rotate net_profile_ops packet_transmit repeater_cli server_settings_ops
            mecon_version debug_events shared_ops
        """),
    },
    "cli": {
        # The command-line engine, CommonCLI, the console and the Ethernet console.
        "paths": (
            "src/helpers/ArduinoSerialInterface.cpp", "src/helpers/ArduinoSerialInterface.h", "src/helpers/AuditLog.h",
            "src/helpers/AuditRing.h", "src/helpers/AuditStore.h", "src/helpers/BaseSerialInterface.h",
            "src/helpers/CommonCLI.cpp", "src/helpers/CommonCLI.h", "src/helpers/LineAssembler.h",
            "src/helpers/MultiSerialInterface.h", "src/helpers/SerialTxGate.h", "src/helpers/cli/CliCaller.h",
            "src/helpers/cli/CliEngine.h", "src/helpers/cli/CliPolicy.h", "src/helpers/cli/CliRegistry.h",
            "src/helpers/cli/MeconCli.h", "src/helpers/ethernet/EthernetInterface.h",
            "src/helpers/ethernet/SerialEthernetInterface.cpp", "src/helpers/ethernet/SerialEthernetInterface.h",
            "src/helpers/iface/AuditOps.cpp", "src/helpers/iface/AuditOps.h", "src/helpers/iface/CableLine.h",
            "src/helpers/iface/CliRunOps.cpp", "src/helpers/iface/CliRunOps.h", "src/helpers/iface/ConsoleIface.cpp",
            "src/helpers/iface/ConsoleIface.h", "src/helpers/nrf52/EthernetCLI.h", "src/helpers/nrf52/EthernetMac.h",
        ),
        "tests": tests("""
            cli_run cli_unified cli_reference_sync companion_remote_cli companion_cli_secrets
            console_line repeater_cli repeater_prvkey ethernet_console clock_back
            companion_settings_ops audit_list sensor postures_admin postures_companion stale_login
            server_settings_ops server_actions_ops server_gps_sensor_ops device_interface_server
            device_ops malformed_input companion_transport companion_frame_gate battery_guard ble_pin shared_ops
        """),
    },
    "ble": {
        # BLE (the simulator replaces the radio class with sim_ble.h).
        "paths": (
            "src/helpers/BleDfuPolicy.h", "src/helpers/BleEvents.cpp", "src/helpers/BleEvents.h", "src/helpers/BleStart.h",
            "src/helpers/esp32/SerialBLEInterface.cpp",
            "src/helpers/esp32/SerialBLEInterface.h", "src/helpers/esp32/SerialNimBLEInterface.cpp",
            "src/helpers/esp32/SerialNimBLEInterface.h", "src/helpers/nrf52/SerialBLEInterface.cpp",
            "src/helpers/nrf52/SerialBLEInterface.h", "src/helpers/rp2040/",
        ),
        "tests": tests("""
            companion_ble ble_pin companion_transport companion_frame_gate connectivity_mode
            postures_companion cache_caller update_dfu key_export device_id_binding ui_captures
            screen_privacy debug_events
        """),
    },
    "sensors": {
        # Sensors, GPS and the LPP encoder.
        "paths": (
            "src/helpers/CommonGpsPrefs.cpp", "src/helpers/CommonGpsPrefs.h", "src/helpers/GPSLocHelper.h",
            "src/helpers/GnssHealth.h", "src/helpers/SensorManager.h", "src/helpers/iface/Lpp.cpp",
            "src/helpers/iface/Lpp.h", "src/helpers/sensors/EnvironmentSensorManager.cpp",
            "src/helpers/sensors/EnvironmentSensorManager.h", "src/helpers/sensors/GpsDetectWindow.h",
            "src/helpers/sensors/GpsGuard.h", "src/helpers/sensors/LPPDataHelpers.h",
            "src/helpers/sensors/LocationProvider.h", "src/helpers/sensors/RAK12035_SoilMoisture.cpp",
            "src/helpers/sensors/RAK12035_SoilMoisture.h",
        ),
        "tests": tests("""
            sensor server_gps_sensor_ops duty_roles contact_policy_keys telemetry_streams kept_reports
            private_streams companion_frame_gate lora_management
        """),
    },
    "ui": {
        # Screens, displays and the UI tasks.
        "paths": (
            "src/helpers/DisplayPrivacy.h", "src/helpers/ui/",
        ),
        "tests": tests("""
            ui_captures ui_render screen_privacy channel_favourite connectivity_mode companion_ble
            private_streams telemetry_streams
        """),
    },
    "roles": {
        # Roles with no simulated board of their own (KISS modem, secure chat): only the duty-cycle check builds them.
        "paths": (
            "examples/kiss_modem/", "examples/simple_secure_chat/",
        ),
        "tests": tests("""
            duty_roles mesh mesh_protocol sensor
        """),
    },
    "lora_link": {
        # The device interface over LoRa (bulk, transfer, link).
        "paths": (
            "src/helpers/iface/JobLora.h", "src/helpers/iface/LoraBulk.cpp", "src/helpers/iface/LoraBulk.h",
            "src/helpers/iface/LoraDispatch.h", "src/helpers/iface/LoraLink.h", "src/helpers/iface/LoraTransfer.cpp",
            "src/helpers/iface/LoraTransfer.h", "src/helpers/iface/LoraTxTrace.h", "src/helpers/iface/RfRoute.h",
        ),
        "tests": tests("""
            lora_management lora_ota_manager update_lora update_lora_deflate update_lora_radio
            update_stage_board rf_relay fmc_ping packet_transmit mgmt_channel mgmt_channel_server
            duty_cycle advert_budget observation_counters report_counters mesh
        """),
    },
    "mgmt": {
        # The management channel binding.
        "paths": (
            "src/helpers/iface/MgmtChannel.cpp", "src/helpers/iface/MgmtChannel.h", "src/helpers/iface/MgmtFsStore.h",
            "src/helpers/iface/MgmtSlot.h",
        ),
        "tests": tests("""
            mgmt_channel mgmt_channel_server fmc_ping lora_management channel_ops inventory_after_write
            device_interface result_schemas kept_reports
        """),
    },
    "telemetry": {
        # Telemetry streams, kept and compact reports.
        "paths": (
            "src/helpers/iface/CompactReport.h", "src/helpers/iface/ConfigSnap.h", "src/helpers/iface/KeptFsStore.h",
            "src/helpers/iface/KeptReports.cpp", "src/helpers/iface/KeptReports.h", "src/helpers/iface/Observe.h",
            "src/helpers/iface/Streams.cpp", "src/helpers/iface/Streams.h",
        ),
        "tests": tests("""
            telemetry_streams kept_reports stream_sizes observation_counters observation_fields
            report_counters report_connectivity private_streams battery_level inventory_after_write
            lora_management result_schemas device_interface device_interface_server heap_watch
            ui_captures
        """),
    },
    "reset": {
        # Device reset and wipe.
        "paths": (
            "src/helpers/iface/ResetOps.cpp", "src/helpers/iface/ResetOps.h", "src/helpers/iface/Wipe.h",
        ),
        "tests": tests("""
            device_reset deployment_authority deployment_authority_server continuity identity_rotate
            device_interface device_interface_server atomic_storage key_export posture_set
        """),
    },
}

# Tests that read the whole source tree, so any firmware source change reaches them: the CLI reference check walks src/ and
# examples/ for registered commands.
SOURCE_SCANNERS = tests("cli_reference_sync")

# A board's platformio.ini is not built by the simulator, but tests read every variants/*/platformio.ini: the board plan
# (by a glob) and the bench-offset check (by a walk).
INI_TESTS = tests("board_plan battery_sleep")

# Documentation the tests read, by a path they build at run time, so a literal name match cannot see it. Any other docs/
# file is read by no test (checked 2026-12 over sim/, tools/ and ci/), so sim_plan.py picks no test for it: a test that
# merely mentions one in a docstring or a comment is no reason to run it.
# docs/contract/ has rules of its own in sim_plan.py: its documents are here, its schemas and fixtures run the tests that
# load them.
DOCS = {
    "docs/ui/": tests("ui_captures"),
    "docs/UI.md": tests("ui_captures"),
    "docs/CLI_REFERENCE.md": tests("cli_reference_sync"),
    "docs/contract/OPERATIONS.md": tests("operations_matrix"),
}

# File names too common to match a test's text by name alone: matched by their whole path.
GENERIC = frozenset(("main.cpp", "MyMesh.cpp", "MyMesh.h", "UITask.cpp", "UITask.h", "SerialBLEInterface.cpp",
                     "SerialBLEInterface.h", "target.cpp", "target.h", "variant.h", "variant.cpp", "platformio.ini"))

FIRMWARE = ("src/", "examples/", "variants/")


def place(path):
    """Where a firmware file is placed: ("shared", []), ("roles", [role]), ("areas", [area names]), ("not_built", []) or
    (None, []) for a file the map does not know. The longest matching path wins; at equal length SHARED beats roles, which
    beat areas, which beat NOT_BUILT."""
    best, kinds, names = -1, set(), []
    for kind, name, entries in ([("shared", None, SHARED), ("not_built", None, NOT_BUILT)]
                                + [("roles", r, paths) for r, paths in ROLES.items()]
                                + [("areas", a, d["paths"]) for a, d in AREAS.items()]):
        for e in entries:
            if path == e or (e.endswith("/") and path.startswith(e)):
                if len(e) > best:
                    best, kinds, names = len(e), {kind}, [name] if name else []
                elif len(e) == best:
                    kinds.add(kind)
                    if name:
                        names.append(name)
    for kind in ("shared", "roles", "areas", "not_built"):
        if kind in kinds:
            return kind, (sorted(set(names)) if kind in ("roles", "areas") else [])
    return None, []

# Data files no simulator test opens: only the board builds read them (ci/board_plan.py names the budget file; a test
# that lists it by name is still matched). The directory rule in sim_plan.py, which matches a test that reads a whole
# directory, would add every test that says "ci" for them.
NO_DIRECTORY_MATCH = ("ci/size-budget.txt",)
