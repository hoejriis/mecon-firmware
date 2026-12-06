"""The radio guard for bench scripts that transmit: never on a public preset.

A device stores its frequency as a float, so a setting of 869.618 MHz reads back as 869.6179809. A guard that compares text
never matches it. This module compares whole kilohertz instead, and refuses any frequency within GUARD_KHZ of a public MeshCore
preset. Every bench script that transmits calls `require_private` (a `radio` setting, "freq,bw,sf,cr") or
`require_private_khz` (a frequency in kHz, as the Companion's SELF_INFO frame carries it) before it sends anything.

The safest pattern is the one tools/mecon_reportnow_hw.py follows: set TEST_RADIO for the check, confirm it with `same_radio`
and `require_private`, and put the board's own setting back afterwards.
"""

# The public presets of the MeshCore app, in kHz. A board on any of these shares the air with the public mesh.
PUBLIC_PRESETS_KHZ = {
    869618: "EU/UK narrow",
    869525: "EU/UK long and medium range",
    910525: "USA/Canada",
    915800: "Australia",
    917375: "New Zealand",
}
GUARD_KHZ = 150   # wider than the widest preset's half bandwidth (250 kHz / 2), so a nearby setting overlaps no preset

TEST_RADIO = "868.3,125,10,5"   # a private 1 % band (868.0 to 868.6 MHz), 36 s of airtime an hour


class RadioGuardError(Exception):
    pass


def parse_radio(value):
    """("freq,bw,sf,cr") -> (freq_khz, bw_hz, sf, cr), each a whole number. ValueError on anything else."""
    parts = [p.strip() for p in str(value).split(",")]
    if len(parts) != 4:
        raise ValueError("a radio setting is freq,bw,sf,cr: %r" % (value,))
    return round(float(parts[0]) * 1000), round(float(parts[1]) * 1000), int(parts[2]), int(parts[3])


def public_preset(freq_khz):
    """The name of the public preset this frequency (kHz) is within GUARD_KHZ of, or None."""
    for khz, name in PUBLIC_PRESETS_KHZ.items():
        if abs(int(freq_khz) - khz) <= GUARD_KHZ:
            return name
    return None


def require_private_khz(freq_khz):
    """Raise RadioGuardError when the frequency (kHz) is unknown, or on or near a public preset."""
    if not isinstance(freq_khz, int) or isinstance(freq_khz, bool):
        raise RadioGuardError("refused: no frequency read (%r), so it cannot be shown private" % (freq_khz,))
    name = public_preset(freq_khz)
    if name is not None:
        raise RadioGuardError("refused: %.3f MHz is within %d kHz of the public %s preset; set a private band first (%s)"
                              % (int(freq_khz) / 1000.0, GUARD_KHZ, name, TEST_RADIO))


def require_private_self_info(info):
    """Raise RadioGuardError unless a Companion's SELF_INFO (meshcore_companion.Companion.self_info) names a private band."""
    require_private_khz((info or {}).get("freq_khz"))


def require_private(value):
    """Raise RadioGuardError when a radio setting ("freq,bw,sf,cr") is unreadable or on a public preset."""
    try:
        freq_khz = parse_radio(value)[0]
    except (ValueError, TypeError):
        raise RadioGuardError("refused: the radio setting %r cannot be read, so it cannot be shown private" % (value,))
    require_private_khz(freq_khz)


def same_radio(a, b):
    """Whether two radio settings are the same in whole units (kHz, Hz, SF, CR): 868.2999877 is 868.3."""
    try:
        return parse_radio(a) == parse_radio(b)
    except (ValueError, TypeError):
        return False
