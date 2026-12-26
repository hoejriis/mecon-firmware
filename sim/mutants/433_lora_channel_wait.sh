# On the management channel the settle, the frame gap and the reassembly window follow the radio's airtime (#81)
TS=sim/tests/test_lora_channel_reply_loss.py::test_every_channel_reply_arrives_whole_at_sf10_with_repeaters_in_range
mutate lora_ch_wait_fixed src/helpers/iface/LoraLink.h '    return loraChannelWait(_air(_air_user, loraChannelPacketBytes(frame, LORA_CH_PATH_ALLOW)), floor_ms);' '    return floor_ms;' "$TS"
mutate lora_ch_gap_fixed src/helpers/iface/LoraLink.h '      _next_send = now + (p.channel ? channelWait(LORA_FRAME_GAP_MS) : LORA_FRAME_GAP_MS);' '      _next_send = now + LORA_FRAME_GAP_MS;' unit:test_lora_link
mutate lora_ch_wait_no_repeat_window src/helpers/iface/LoraLink.h '  const uint64_t w = (uint64_t)airtime_ms * 9 / 2 + LORA_CH_REPEAT_MARGIN_MS;' '  const uint64_t w = (uint64_t)airtime_ms + LORA_CH_REPEAT_MARGIN_MS;' unit:test_lora_link
mutate lora_ch_window_fixed src/helpers/iface/LoraLink.h '    return w > LORA_REASSEMBLY_MS ? w : LORA_REASSEMBLY_MS;' '    return LORA_REASSEMBLY_MS;' unit:test_lora_link
