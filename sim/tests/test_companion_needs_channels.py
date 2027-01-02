"""A Companion with the device interface must have a channel table: the interface always offers the channel operations
(Issue #240). Without one the build stops, and says which macro is missing. Only the preprocessor runs here."""
import subprocess

import pytest

HEADER = "examples/companion_radio/MeconIface.h"
MESSAGE = "needs MAX_GROUP_CHANNELS"


def stops(*flags):
    """Whether the check in the header stops a build with these flags."""
    # the headers it includes are not found here, which is another error: only this one's text counts
    r = subprocess.run(["g++", "-E", "-x", "c++", *flags, HEADER], capture_output=True, text=True)
    return any("#error" in line and MESSAGE in line for line in r.stderr.splitlines())


@pytest.mark.parametrize("flags", [[], ["-DMAX_GROUP_CHANNELS=0"]], ids=["not_set", "zero"])
def test_the_interface_without_a_channel_table_stops_the_build(flags):
    assert stops("-DENABLE_MECON_IFACE", *flags)


@pytest.mark.parametrize("flags", [["-DENABLE_MECON_IFACE", "-DMAX_GROUP_CHANNELS=1"], []], ids=["with_channels", "no_interface"])
def test_other_builds_pass_the_check(flags):
    assert not stops(*flags)
