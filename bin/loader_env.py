# The nRF52 apply loader's build (env WioTrackerL1_loader): no framework, so the register headers come from the
# framework and CMSIS packages the env names in platform_packages, and the link is freestanding: the platform's newlib-nano gives
# memcpy and memset (src/loader/nrf52/LdrStartup.cpp starts it).
Import("env")

platform = env.PioPlatform()
fw = platform.get_package_dir("framework-arduinoadafruitnrf52")
cmsis = platform.get_package_dir("framework-cmsis")
if not fw or not cmsis:
    raise SystemExit("loader_env.py: the framework-arduinoadafruitnrf52 and framework-cmsis packages are needed")

env.Append(
    CPPPATH=[
        fw + "/cores/nRF5/nordic/nrfx/mdk",
        cmsis + "/CMSIS/Core/Include",
    ],
)
env.Append(
    LINKFLAGS=[
        "-nostartfiles",
        "-Wl,--gc-sections",
        "-Wl,-Map," + env.subst("$BUILD_DIR/loader.map"),
    ],
)
