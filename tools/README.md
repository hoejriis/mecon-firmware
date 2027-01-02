# tools

Helper scripts for releases, manager reference code, test vectors and checks on a real board. Most scripts say in their docstring or header how to run them. The tests that exist are in `tests/`.

- **Releases:** `sign_release_by_hand.sh`, `mecon_release_key.py`, `mecon_release_set.py`, `mecon_factory_image.py` (an ESP32 build's full-flash image), `draft_releases.py` (releases left as drafts too long).
- **Build:** `pio_fetch.py` (installs an environment's PlatformIO packages, retrying a failed download), `lib_lock.py`, `gen_release_anchors.py`, `stack_callgraph.py`.
- **Reference code for a manager:** `mecon_iface.py`, `mecon_kx.py`, `mecon_dl.py`, `mecon_lora_bulk.py`, `lora_ota_manager.py`, `mecon_report.py`, `mecon_schema.py`, `meshcore_grp.py` (a MeshCore channel message built as the firmware builds it).
- **Test vectors:** `mecon_auth_vectors.py`, `mecon_update_vectors.py` (signed updates), `mecon_kx_vectors.py` (key export), `mecon_dl_vectors.py`.
- **Checks on a real board,** with public test keys where a key is needed: the `*_hw.py` scripts. Among them `mecon_jobs_hw.py` (commit-or-revert), `mecon_marker_hw.py` (the nRF52 provisioned marker) and `mecon_stream_hw.py` (the cost of the inventory stream). `mecon_fixture.py` says which request fixtures apply to a device.
- **Other:** `mecon_debug.py`, `mecon_snapshot.py`, `serial_lines.py`, `mqtt_ca_commands.py`, `splash_preview.py`, `mecon_loader_image.py`, and the [bench client](bench/README.md).
