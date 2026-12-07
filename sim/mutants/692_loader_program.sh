# The nRF52 apply loader as a program: what it starts and when it resets (src/helpers/updates/UpdLoaderBoot.h), the join of
# the loader and the main image into one serial-DFU image (bin/mecon_loader.py), and the loader layout's record page in
# the floor-layout check (ci/floor_layout.py). Not listed: the hardware side (src/loader/nrf52/loader.cpp), which no host
# test runs.
F=src/helpers/updates/UpdLoaderBoot.h
T=unit:test_loader_program
mutate loader_prog_jumps_into_arm_state $F '  if (!(reset & 1)) return false;' '  if (false) return false;' $T
mutate loader_prog_jumps_into_the_loader $F '  return pc >= MAIN_START + Ldr::IMG_DESC_OFF && pc < MAIN_END;' '  return pc >= LOADER_START && pc < MAIN_END;' $T
mutate loader_prog_jumps_past_main $F '  return pc >= MAIN_START + Ldr::IMG_DESC_OFF && pc < MAIN_END;' '  return pc >= MAIN_START + Ldr::IMG_DESC_OFF;' $T
mutate loader_prog_any_stack $F '  if ((sp & 3) || sp <= APP_RAM_START || sp > RAM_END) return false;' '  if (sp & 3) return false;' $T
mutate loader_prog_starts_unstartable_main $F '      return main_startable ? JUMP_MAIN : ENTER_DFU;' '      return JUMP_MAIN;' $T
mutate loader_prog_uncounted_halt_resets $F '      return o.state == Ldr::CORRUPT ? ENTER_DFU : RESET;' '      return RESET;' $T
mutate loader_prog_halt_starts_main $F '      return o.state == Ldr::CORRUPT ? ENTER_DFU : RESET;' '      return o.state == Ldr::CORRUPT ? ENTER_DFU : JUMP_MAIN;' $T
mutate loader_prog_halt_stays_in_dfu $F '      return o.state == Ldr::CORRUPT ? ENTER_DFU : RESET;' '      return ENTER_DFU;' $T
J=bin/mecon_loader.py
JT=tools/tests/test_mecon_loader.py
mutate loader_join_over_its_room $J '    if len(image) > LOADER_MAX:' '    if len(image) > LOADER_MAX + 0x1000:' $JT
mutate loader_join_any_loader_base $J '    if base != LOADER_START:
        raise ImageError("the loader starts' '    if False:
        raise ImageError("the loader starts' $JT
mutate loader_join_any_stack $J '    if sp & 3 or not LOADER_RAM[0] < sp <= LOADER_RAM[1]:' '    if sp & 3:' $JT
mutate loader_join_any_reset $J '    if not reset & 1 or not LOADER_START <= (reset & ~1) < LOADER_START + len(image):' '    if not reset & 1:' $JT
mutate loader_join_old_layout_main $J '    if base != MAIN_START:' '    if base not in (MAIN_START, LOADER_START):' $JT
mutate loader_join_over_the_record $J '    if MAIN_START + len(image) > RECORD_PAGE:' '    if MAIN_START + len(image) > RECORD_PAGE + 0x1000:' $JT
mutate loader_join_unhashed_main $J '    if tm != mi.IMG_END_MAGIC or tl != length or tc != mi.crc32(t[:40]) or t[:32] != hashlib.sha256(image[:length]).digest():' '    if tm != mi.IMG_END_MAGIC or tl != length or tc != mi.crc32(t[:40]):' $JT
mutate loader_join_no_gap $J '    return LOADER_START, bytes(loader) + b"\xFF" * (MAIN_START - LOADER_START - len(loader)) + bytes(main)' '    return LOADER_START, bytes(loader) + bytes(main)' $JT
mutate loader_join_gap_not_erased $J '    return LOADER_START, bytes(loader) + b"\xFF" * (MAIN_START - LOADER_START - len(loader)) + bytes(main)' '    return LOADER_START, bytes(loader) + b"\x00" * (MAIN_START - LOADER_START - len(loader)) + bytes(main)' $JT
L=ci/floor_layout.py
LT=tools/tests/test_floor_layout.py
mutate loader_layout_over_the_record $L '            if end > record:' '            if False:' $LT
mutate loader_layout_record_on_the_floor $L '            if record >= floor:' '            if record > floor:' $LT
mutate loader_layout_parent_flags_unread $L '        flags = expand(cp, cp.get(section, "build_flags", fallback=""))' '        flags = cp.get(section, "build_flags", fallback="")' $LT
