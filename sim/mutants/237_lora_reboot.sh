# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# device.reboot over LoRa (#800): carried point to point and on the management channel, signed only.
LL=src/helpers/iface/LoraLink.h
mutate lora_reboot_off_the_list $LL '"job.confirm", "posture.set", "device.reboot", "report.now",
                                    "standing.put"' '"job.confirm", "posture.set", "report.now",
                                    "standing.put"' unit:test_lora_link
mutate lora_reboot_off_the_list_sim $LL '"job.confirm", "posture.set", "device.reboot", "report.now",
                                    "standing.put"' '"job.confirm", "posture.set", "report.now",
                                    "standing.put"' "sim/tests/test_lora_management.py::test_a_signed_reboot_goes_over_lora_answers_first_then_reboots[repeater]"
mutate lora_reboot_off_the_channel $LL '"region.home", "region.default",
                                    "device.reboot"' '"region.home", "region.default"' unit:test_lora_link
mutate lora_reboot_off_the_channel_sim $LL '"region.home", "region.default",
                                    "device.reboot"' '"region.home", "region.default"' sim/tests/test_lora_management.py::test_a_signed_reboot_goes_over_the_channel
