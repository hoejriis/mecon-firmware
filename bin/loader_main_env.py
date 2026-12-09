# A main image linked above the nRF52 apply loader (boards/nrf52840_s140_v7_loader_main.ld, at 0x2C000). PlatformIO's own
# serial DFU package of it holds main alone, and the bootloader writes a package's image at 0x27000: installed, it would
# leave the board with no loader and main at the wrong address. So the package is removed once made. The release's package,
# UF2 and stage image are made from the loader and main joined (tools/mecon_loader_image.py package), as the signed release
# does; the bench joins them the same way.
import os

Import("env")

zip_path = env.subst("$BUILD_DIR/${PROGNAME}.zip")


def remove_main_only_package(source, target, env):
    if os.path.exists(zip_path):
        os.remove(zip_path)
    print("loader_main_env.py: removed %s (main alone, unsafe to install); package with "
          "tools/mecon_loader_image.py package <loader .hex> %s <prefix>" % (zip_path, env.subst("$BUILD_DIR/${PROGNAME}.hex")))


env.AddPostAction(zip_path, remove_main_only_package)
