# The bench radio guard (tools/bench/radio_guard.py): a public preset is refused in whole kHz, so a device's float read-back
# (869.618 stored as 869.6179809) cannot slip past it, and an unreadable setting is refused too
F=tools/bench/radio_guard.py
T=tools/tests/test_radio_guard.py
mutate radio_guard_exact_match $F '        if abs(int(freq_khz) - khz) <= GUARD_KHZ:' '        if int(freq_khz) == khz:' "$T"
mutate radio_guard_truncates $F '    return round(float(parts[0]) * 1000), round(float(parts[1]) * 1000), int(parts[2]), int(parts[3])' '    return int(float(parts[0]) * 1000), int(float(parts[1]) * 1000), int(parts[2]), int(parts[3])' "$T"
mutate radio_guard_skipped $F '    require_private_khz(freq_khz)


def same_radio' '    pass


def same_radio' "$T"
mutate radio_guard_unreadable_passes $F '        raise RadioGuardError("refused: the radio setting %r cannot be read, so it cannot be shown private" % (value,))' '        return' "$T"
mutate radio_guard_unknown_freq_passes $F '    if not isinstance(freq_khz, int) or isinstance(freq_khz, bool):
        raise RadioGuardError("refused: no frequency read (%r), so it cannot be shown private" % (freq_khz,))' '    if freq_khz is None:
        return' "$T"
mutate radio_guard_flood_unguarded tools/bench/scoped_flood.py '        radio_guard.require_private_khz(struct.unpack_from' '        (struct.unpack_from' "$T"
mutate radio_guard_companion_unguarded tools/bench/companion_checks.py '        radio_guard.require_private_self_info(c.self_info)' '        pass' "$T"
