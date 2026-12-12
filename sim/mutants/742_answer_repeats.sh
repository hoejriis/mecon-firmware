# LoRa update block answers: repeat counts after a resume and after a reboot (#742; src/helpers/iface/LoraTransfer.h)
# only the last answer remembered: an earlier one that comes round after a resume goes out plain and is dropped as seen
mutate lt_answers_kept_one src/helpers/iface/LoraTransfer.h '  static const unsigned SENT_KEPT = 16;' '  static const unsigned SENT_KEPT = 1;' unit:test_lora_transfer
# counts restart at zero after a reboot: the first repeat is the packet sent before it
mutate lt_repeat_seed_ignored src/helpers/iface/LoraTransfer.cpp '  repeats_ = repeat_seed;' '  repeats_ = 0;' unit:test_lora_transfer
