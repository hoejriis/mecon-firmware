# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# --- issue #696: a line too long for the screen ends in "..." on one row (src/helpers/ui/GfxTextWidth.h, DisplayDriver.h)
mutate ellipsis_measured_with_wrap_on src/helpers/ui/GfxTextWidth.h '  wrap = false;   // measure one row (issue #696)' '' unit:test_display_ellipsis
mutate ellipsis_wrap_not_put_back src/helpers/ui/GfxTextWidth.h '  wrap = was;' '' unit:test_display_ellipsis
mutate ellipsis_measured_apart src/helpers/ui/DisplayDriver.h '      if (cut == 0 || getTextWidth(temp_str) <= max_width) break;' '      temp_str[cut] = 0; if (cut == 0 || getTextWidth(temp_str) + getTextWidth(ellipsis) <= max_width) { memcpy(temp_str + cut, ellipsis, ellipsis_len + 1); break; }' unit:test_display_ellipsis
