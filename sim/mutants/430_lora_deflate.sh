# A deflate transfer over LoRa (docs/contract/LORA_UPDATES.md sections 6 and 7; src/helpers/updates/UpdInflate.cpp, UpdService.cpp,
# tools/lora_ota_manager.py): the inflater refuses what is not a deflate transfer of the image, the digest is over the inflated
# image, a resume starts again at a piece's first frame, and the manager sends the transfer a manifest names.
DF=sim/tests/test_update_lora_deflate.py
INF=src/helpers/updates/UpdInflate.cpp
# a stream that does not inflate ends its frame quietly instead of failing the transfer
mutate lora_inflate_corrupt_stream_passes $INF '    if (st < TINFL_STATUS_DONE) return bad();' '    if (st < TINFL_STATUS_DONE) break;' unit:test_lora_inflate "$DF::test_a_corrupt_stream_fails_the_job_and_frees_the_slot"
# a piece whose stream ends before the piece is whole counts as whole
mutate lora_inflate_short_piece_passes $INF '      if (piece_out_ != piece_len_) return bad();   // a piece that ends short' '      if (piece_out_ > piece_len_) return bad();   // a piece that ends short' unit:test_lora_inflate
# a piece that inflates past its 64 KB (or the image's end) is written before it is refused
mutate lora_inflate_piece_overflow_written $INF '      if (out > piece_len_ - piece_out_) return bad();   // more than the piece holds' '' unit:test_lora_inflate
# a transfer whose last frame leaves the image short is taken as whole
mutate lora_inflate_truncated_passes $INF '  if (index + 1 == frames_ && !complete()) return bad();' '' unit:test_lora_inflate
# bytes after a piece's stream are not checked
mutate lora_inflate_padding_unchecked $INF '        if (data[pos]) return bad();' '        if (false) return bad();' unit:test_lora_inflate
U=src/helpers/updates/UpdService.cpp
# the frames are written as they came, not inflated: the digest of the slot is then not the manifest's
mutate lora_deflate_written_raw $U '  if (!s->_inflate) return slotWrite(offset, data, len);' '  if (true) return slotWrite(offset, data, len);' "$DF::test_a_deflate_transfer_is_inflated_as_it_is_written_and_the_inflated_image_installs"
# the digest of the inflated image is not checked after a LoRa transfer
mutate lora_deflate_digest_unchecked $U '  if (!Dep::constTimeEqual(got, _image_sha, 32)) { failJob("digest-mismatch"); return; }' '' "$DF::test_a_transfer_that_inflates_to_another_image_fails_its_digest_and_activates_nothing"
# the job keeps the frame the transfer reached, not its piece's first frame: a resume starts inside a stream
mutate lora_deflate_keeps_the_live_next $U '  l.next = _inflate->restartFrame();' '' "$DF::test_a_reboot_in_the_middle_of_a_piece_goes_on_from_that_pieces_first_frame"
# a resume reopens the slot at the kept frame's place in the transfer, not at the kept piece's place in the image
mutate lora_deflate_resume_at_the_frames_offset $U 'deflate ? kept.piece * INFLATE_PIECE : kept.next * (uint32_t)BULK_DATA;' 'kept.next * (uint32_t)BULK_DATA;' "$DF::test_a_reboot_in_the_middle_of_a_piece_goes_on_from_that_pieces_first_frame"
# the manager sends the image's bytes in place of the transfer the manifest names
mutate lora_mgr_sends_the_image_not_the_transfer tools/lora_ota_manager.py '                          self.payload[index * bulk.BULK_DATA:index * bulk.BULK_DATA + n])' '                          self.image[index * bulk.BULK_DATA:index * bulk.BULK_DATA + n])' sim/tests/test_lora_ota_manager.py::test_the_manager_moves_a_deflate_transfer_through_loss_reordering_and_a_lost_answer
# the manager sends a transfer without checking that it inflates to the image
mutate lora_mgr_transfer_unchecked tools/lora_ota_manager.py '    if out != image:
        raise ManagerError("the deflate transfer does not inflate to the image")' '    if False:
        raise ManagerError("the deflate transfer does not inflate to the image")' tools/tests/test_lora_ota_manager_model.py::test_the_manager_sends_the_transfer_a_manifest_names_and_checks_it_against_the_image
# Found by the deflate manager test: an answer the target sends again unchanged went out as the same packet, which the gateway
# (and any repeater) dropped as already seen, so an answer lost after the gateway relayed it was never heard again.
LT=src/helpers/iface/LoraTransfer.cpp
MGR=sim/tests/test_lora_ota_manager.py
# a repeated answer goes out without its repeat count: the same bytes as the first, the same packet
mutate lora_answer_repeat_without_its_count $LT '    n += ANSWER_REPEAT_LEN;' '' unit:test_lora_transfer "$MGR::test_an_answer_the_gateway_relayed_but_the_manager_lost_is_heard_when_the_block_is_sent_again"
# the gateway takes only zeros after an answer: a repeated answer is dropped there
mutate lora_gateway_drops_a_repeated_answer src/helpers/iface/LoraDispatch.h '  for (size_t i = ANSWER_LEN + ANSWER_REPEAT_LEN; i < n; i++) if (d[i]) return false;' '  for (size_t i = ANSWER_LEN; i < n; i++) if (d[i]) return false;' unit:test_lora_dispatch "$MGR::test_an_answer_the_gateway_relayed_but_the_manager_lost_is_heard_when_the_block_is_sent_again"
