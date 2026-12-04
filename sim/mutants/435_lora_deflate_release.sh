# A release's deflate manifest and transfer, and the capability that says who takes them (docs/contract/LORA_UPDATES.md section
# 6, UPDATES.md section 3.1; tools/mecon_release_set.py, tools/lora_ota_manager.py, src/helpers/updates/UpdFeatures.h): hello
# lists update.lora.deflate on every link of a build with the LoRa path and on no other, the manager sends the deflate manifest
# only to a target that lists it, and the release tool refuses a deflate transfer or manifest that is not the image's.
MGR=sim/tests/test_lora_ota_manager.py
MODEL=tools/tests/test_lora_ota_manager_model.py
RS=tools/tests/test_mecon_release_set.py
# the Companion leaves the capability out of a hello over LoRa, as it does an operation the link does not carry
mutate lora_deflate_cap_off_lora_companion examples/companion_radio/MeconIface.cpp '    if (lora && !feature && !loraOpAllowed(cap)) return;' '    if (lora && !loraOpAllowed(cap)) return;' "$MGR::test_the_manager_stages_offers_and_reads_the_job_over_the_radio_signed"
# the same on a Repeater or Room server
mutate lora_deflate_cap_off_lora_server src/helpers/iface/ConsoleIface.cpp '    if (lora && !feature && !loraOpAllowed(cap)) return;' '    if (lora && !loraOpAllowed(cap)) return;' sim/tests/test_lora_management.py::test_hello_over_lora_offers_only_what_this_link_carries
# a build that takes a deflate transfer does not say so
mutate lora_deflate_cap_unlisted examples/companion_radio/MeconIface.cpp '  add(UPD_LORA_DEFLATE_CAPABILITY, true);' '' "$MGR::test_a_target_that_lists_the_deflate_capability_is_sent_the_deflate_manifest"
# a build without the LoRa path lists it too
mutate lora_deflate_cap_without_the_path src/helpers/updates/UpdFeatures.h '#ifdef UPD_LORA
#define UPD_LORA_DEFLATE_CAPABILITY' '#if 1
#define UPD_LORA_DEFLATE_CAPABILITY' "$MGR::test_a_build_without_the_lora_update_path_does_not_list_the_capability"
# the manager sends the deflate manifest to a target that does not list the capability
mutate lora_mgr_deflate_to_any_target tools/lora_ota_manager.py '    if deflate is not None and DEFLATE_CAPABILITY in capabilities:' '    if deflate is not None:' "$MGR::test_a_target_that_does_not_list_it_is_sent_the_raw_manifest" "$MODEL::test_the_manager_reads_every_page_of_hello_and_offers_deflate_only_to_a_target_that_lists_it"
# the manager reads only hello's first page: over LoRa the capability is on a later one
mutate lora_mgr_hello_first_page_only tools/lora_ota_manager.py '        cursor = res["next"]' '        return caps' "$MODEL::test_the_manager_reads_every_page_of_hello_and_offers_deflate_only_to_a_target_that_lists_it" "$MGR::test_the_manager_stages_offers_and_reads_the_job_over_the_radio_signed"
# the release tool makes no deflate manifest or transfer for an ESP32 variant
mutate release_no_deflate_for_esp32 tools/mecon_release_set.py '    return v["kind"] == "app"' '    return False' "$RS::test_an_esp32_variant_gets_a_second_manifest_naming_its_deflate_transfer_and_the_raw_one_is_unchanged"
# the release check does not inflate the published transfer
mutate release_deflate_transfer_not_inflated tools/mecon_release_set.py '            check_transfer(transfer, d["image"]["size"], d["image"]["sha256"], e["variant"])' '' "$RS::test_verify_refuses_a_transfer_that_does_not_inflate_to_the_images_digest"
# the transfer is inflated but the image it gives is not compared with the digest
mutate release_deflate_digest_unchecked tools/mecon_release_set.py '    if hashlib.sha256(out).hexdigest() != image_sha256:' '    if False:' "$RS::test_verify_refuses_a_transfer_that_does_not_inflate_to_the_images_digest"
# a signed deflate manifest that differs from the raw one in another field passes
mutate release_deflate_manifest_not_compared tools/mecon_release_set.py '    if {**d, "image": img} != raw:' '    if False:' "$RS::test_a_signed_deflate_manifest_that_differs_from_the_raw_one_or_a_raw_one_that_names_an_encoding_is_refused"
# the index takes a signed deflate manifest whose transfer_size is not the transfer's
mutate release_index_transfer_size_unchecked tools/mecon_release_set.py '            if len(transfer) != d["image"]["transfer_size"]:' '            if False:' "$RS::test_a_signed_deflate_manifest_that_differs_from_the_raw_one_or_a_raw_one_that_names_an_encoding_is_refused"
# a raw manifest that names an encoding passes: every running image from before the deflate fields would refuse it
mutate release_raw_manifest_may_name_encoding tools/mecon_release_set.py '        if sorted(json.loads(text)["image"]) != ["sha256", "size"]:' '        if False:' "$RS::test_a_signed_deflate_manifest_that_differs_from_the_raw_one_or_a_raw_one_that_names_an_encoding_is_refused"
# an ESP32 entry without its deflate manifest and transfer passes the check
mutate release_deflate_entry_optional tools/mecon_release_set.py '        if (e["kind"] == "app") != any(k in e for k in deflate_keys):' '        if e["kind"] != "app" and any(k in e for k in deflate_keys):' "$RS::test_verify_refuses_an_index_without_the_esp32_variants_deflate_entry_or_with_one_for_an_nrf52"
