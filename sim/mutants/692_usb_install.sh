# The nRF52 apply loader over a USB install (src/helpers/updates/UpdLoader.h): the bootloader keeps the record across a
# serial DFU and a UF2, so the loader recognises a whole self-described image in main that is neither image the record
# names, ends the apply in the clear's order and starts it, where it would halt or stay in DFU and before it writes main.
# Not listed, equivalent under the test regions: dropping the "length past main's end" bound (a read past a region's
# end fails there, as the Region contract allows), and a guard on the record's state before the final check (a record
# with no backup digest never reads as a USB install).
F=src/helpers/updates/UpdLoader.h
T=unit:test_lora_loader
mutate usb_install_stays_in_dfu $F '  if (!usbInstalled(r, main, pageBuf())) return o;' '  if (true) return o;' $T
mutate usb_install_unhashed $F '  if (!describedTrailer(main, &len, t) || mainWhole(r, main, buf) || !shaEquals(main, len, t, buf, PAGE_MAX))' '  if (!describedTrailer(main, &len, t) || mainWhole(r, main, buf))' $T
mutate usb_install_over_a_named_image $F '  if (!describedTrailer(main, &len, t) || mainWhole(r, main, buf) || !shaEquals(main, len, t, buf, PAGE_MAX))' '  if (!describedTrailer(main, &len, t) || !shaEquals(main, len, t, buf, PAGE_MAX))' $T
mutate usb_trailer_crc_unchecked $F '  return tm == IMG_END_MAGIC && tl == *len && tc == Dep::markerCrc32(t, 40);' '  return tm == IMG_END_MAGIC && tl == *len;' $T
mutate usb_trailer_length_unchecked $F '  return tm == IMG_END_MAGIC && tl == *len && tc == Dep::markerCrc32(t, 40);' '  return tm == IMG_END_MAGIC && tc == Dep::markerCrc32(t, 40);' $T
mutate usb_length_inside_the_descriptor $F '  if (*len < IMG_DESC_OFF + sizeof(d) || (*len & 3) || *len > g.size() || g.size() - *len < IMG_TRAILER_LEN)' '  if ((*len & 3) || *len > g.size() || g.size() - *len < IMG_TRAILER_LEN)' $T
mutate usb_length_unaligned $F '  if (*len < IMG_DESC_OFF + sizeof(d) || (*len & 3) || *len > g.size() || g.size() - *len < IMG_TRAILER_LEN)' '  if (*len < IMG_DESC_OFF + sizeof(d) || *len > g.size() || g.size() - *len < IMG_TRAILER_LEN)' $T
mutate usb_descriptor_magic_unchecked $F '  if (!g.read(IMG_DESC_OFF, d, sizeof(d)) || d[0] != IMG_MAGIC) return false;' '  if (!g.read(IMG_DESC_OFF, d, sizeof(d))) return false;' $T
mutate usb_end_skips_the_clear $F '  clearSteps(rec, r, s, stage, backup);
  return {BOOT_MAIN, recordState(rec)};' '  return {BOOT_MAIN, recordState(rec)};' $T
mutate usb_programming_writes_over_it $F '            if (usbInstalled(r, main, buf)) return usbEnd(rec, r, s, stage, backup);' '            if (false) return usbEnd(rec, r, s, stage, backup);' $T
mutate usb_revert_writes_over_it $F '          if (usbInstalled(r, main, buf, &backup)) return usbEnd(rec, r, s, stage, backup);' '          if (false) return usbEnd(rec, r, s, stage, backup);' $T
mutate usb_revert_part_way_taken_for_usb $F '          if (usbInstalled(r, main, buf, &backup)) return usbEnd(rec, r, s, stage, backup);' '          if (usbInstalled(r, main, buf)) return usbEnd(rec, r, s, stage, backup);' $T
mutate usb_revert_source_trailer_ignored $F '    if (describedTrailer(*not_from, &blen, u) && blen == len && memcmp(u, t, IMG_TRAILER_LEN) == 0 &&
        shaEquals(*not_from, len, t, buf, PAGE_MAX))' '    if (describedTrailer(*not_from, &blen, u) && blen == len)' $T
