# A release of a variant above the nRF52 apply loader (docs/contract/UPDATES.md section 3.1, LORA_UPDATES.md section 12;
# tools/mecon_release_set.py): its zip carries the loader and main joined, and main alone is published as a kind app stage
# image with its own manifests, plain and deflate. The release tool makes them only for a loader variant, refuses a stage
# image that is not main within the zip, and the check before publishing refuses an index or asset that does not match.
RS=tools/tests/test_mecon_release_set.py
# a loader variant gets no stage manifest
mutate stage_rel_no_stage_manifest tools/mecon_release_set.py '    return {**v, "kind": "app"} if v.get("loader") else None' '    return None' "$RS::test_a_loader_variant_gets_a_kind_app_stage_manifest_for_main_alone"
# the stage manifest keeps the package's kind, so a loader board would take it for a bootloader DFU
mutate stage_rel_stage_keeps_dfu_kind tools/mecon_release_set.py '    return {**v, "kind": "app"} if v.get("loader") else None' '    return dict(v) if v.get("loader") else None' "$RS::test_a_loader_variant_gets_a_kind_app_stage_manifest_for_main_alone"
# a stage image with other bytes than main in the zip passes
mutate stage_rel_bytes_unchecked tools/mecon_release_set.py '    if not stage or fw[off:off + len(stage)] != stage or len(fw) != off + len(stage):' '    if not stage or len(fw) != off + len(stage):' "$RS::test_a_stage_image_that_is_not_main_within_the_zip_is_refused"
# a stage image shorter than main in the zip passes
mutate stage_rel_length_unchecked tools/mecon_release_set.py '    if not stage or fw[off:off + len(stage)] != stage or len(fw) != off + len(stage):' '    if not stage or fw[off:off + len(stage)] != stage:' "$RS::test_a_stage_image_that_is_not_main_within_the_zip_is_refused"
# the check before publishing takes a loader variant without its stage
mutate stage_rel_verify_stage_optional tools/mecon_release_set.py '        if loader != ("stage" in e):' '        if not loader and "stage" in e:' "$RS::test_verify_refuses_a_changed_stage_a_missing_stage_and_a_stage_on_a_variant_without_a_loader"
# the check takes a stage listed on a variant without the loader
mutate stage_rel_verify_stage_anywhere tools/mecon_release_set.py '        if loader != ("stage" in e):' '        if loader and "stage" not in e:' "$RS::test_verify_refuses_a_changed_stage_a_missing_stage_and_a_stage_on_a_variant_without_a_loader"
# the check takes the package's own manifest as the stage's
mutate stage_rel_verify_kind_unchecked tools/mecon_release_set.py '            if sorted(sm["image"]) != ["sha256", "size"] or sm["kind"] != "app" or sm["variant"] != e["variant"]:' '            if False:' "$RS::test_verify_refuses_a_changed_stage_a_missing_stage_and_a_stage_on_a_variant_without_a_loader"
# the check takes a stage image whose bytes are not the signed ones
mutate stage_rel_verify_image_unchecked tools/mecon_release_set.py '            if not hashlib.sha256(stage).hexdigest() == st["image_sha256"] == sm["image"]["sha256"] or len(stage) != st["image_size"]:' '            if False:' "$RS::test_verify_refuses_a_changed_stage_a_missing_stage_and_a_stage_on_a_variant_without_a_loader"
