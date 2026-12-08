# Mutants for sim/mutate.sh, sourced in file-name order into its shell (variables set here are seen by later files).
# The boot's GPS detection window (src/helpers/sensors/GpsDetectWindow.h): silence settles it as absent only at the
# deadline, data heard settles it as found (at the deadline too), a settled answer stays, and the deadline survives the wrap
mutate gpsdw_deadline_ignored src/helpers/sensors/GpsDetectWindow.h '    else if ((int32_t)(now_ms - deadline) >= 0) state = NONE;' '' unit:test_gps_detect_window
mutate gpsdw_deadline_one_late src/helpers/sensors/GpsDetectWindow.h '    else if ((int32_t)(now_ms - deadline) >= 0) state = NONE;' '    else if ((int32_t)(now_ms - deadline) > 0) state = NONE;' unit:test_gps_detect_window
mutate gpsdw_deadline_before_data src/helpers/sensors/GpsDetectWindow.h '    if (heard) state = FOUND;
    else if ((int32_t)(now_ms - deadline) >= 0) state = NONE;' '    if ((int32_t)(now_ms - deadline) >= 0) state = NONE;
    else if (heard) state = FOUND;' unit:test_gps_detect_window
mutate gpsdw_settled_answer_changes src/helpers/sensors/GpsDetectWindow.h '    if (state != PENDING) return state;' '    if (state == IDLE) return state;' unit:test_gps_detect_window
mutate gpsdw_deadline_unsigned src/helpers/sensors/GpsDetectWindow.h '    else if ((int32_t)(now_ms - deadline) >= 0) state = NONE;' '    else if (now_ms >= deadline) state = NONE;' unit:test_gps_detect_window
mutate gpsdw_timeout_shortened src/helpers/sensors/GpsDetectWindow.h '  #define GPS_DETECT_TIMEOUT_MS 5000' '  #define GPS_DETECT_TIMEOUT_MS 500' unit:test_gps_detect_window
