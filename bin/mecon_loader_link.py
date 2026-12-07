"""PlatformIO pre-script for the nRF52 apply loader's env (WioTrackerL1_loader): links without the C runtime's start files.

The loader has its own vector table and reset handler (src/loader/nrf52/loader.cpp) and runs no static constructors, so
crt0 (which wants main()) and crtbegin (which adds an .init_array entry) must stay out; boards/apply_loader_s140_v7.ld
fails the link if any constructor gets in. build_flags cannot carry -nostartfiles to the link line, hence this script.
"""
Import("env")  # noqa: F821  (PlatformIO's SCons)
env.Append(LINKFLAGS=["-nostartfiles"])  # noqa: F821
