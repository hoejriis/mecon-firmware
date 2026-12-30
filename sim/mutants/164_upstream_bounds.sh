# --- receive-side bounds from upstream MeshCore dev after v1.19.0: undo each check and its test must go red
UPSTREAM_BOUNDS=sim/tests/test_upstream_bounds.py
mutate path_payload_overrun src/Mesh.cpp "                if (k + hash_size*hash_count + 1 > len) break;  // bounds check: need path bytes + extra_type byte
" "" $UPSTREAM_BOUNDS::test_a_returned_path_longer_than_its_data_is_dropped
mutate anon_regions_reply_path_overrun examples/simple_repeater/MyMesh.cpp "uint8_t MyMesh::handleAnonRegionsReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data, size_t data_len) {
  if (anon_limiter.allow(rtc_clock.getCurrentTime())) {
    // request data has: {reply-path-len}{reply-path}
    if (data_len < 1) return 0;
    reply_path_len = *data++;
    if (!mesh::Packet::isValidPathLen(reply_path_len)) return 0;  // reject - bad encoding
    // reject if the declared path overruns the received payload
    if (1 + (size_t)(reply_path_len & 63) * ((reply_path_len >> 6) + 1) > data_len) return 0;" "uint8_t MyMesh::handleAnonRegionsReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data, size_t data_len) {
  if (anon_limiter.allow(rtc_clock.getCurrentTime())) {
    // request data has: {reply-path-len}{reply-path}
    if (data_len < 1) return 0;
    reply_path_len = *data++;
    if (!mesh::Packet::isValidPathLen(reply_path_len)) return 0;  // reject - bad encoding" $UPSTREAM_BOUNDS::test_an_anonymous_request_whose_reply_path_overruns_its_data_gets_no_reply
mutate contact_response_unclamped examples/companion_radio/MyMesh.cpp "  if (len > MAX_FRAME_SIZE - 4) { // largest frame below writes 8-byte header + (len - 4) bytes
    len = MAX_FRAME_SIZE - 4;
  }
" "" $UPSTREAM_BOUNDS::test_a_status_response_of_the_largest_size_reaches_the_app_clamped
