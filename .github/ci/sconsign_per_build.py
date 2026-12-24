# A PlatformIO pre: script for .github/workflows/ci.yml (#193), added to every project's own scripts through
# PLATFORMIO_EXTRA_SCRIPTS. With a build cache, PlatformIO keeps SCons' signature file in the cache folder too, so
# builds that run side by side (.github/ci/pio-builds.sh) write the same temporary file, and one of them fails when the
# other has renamed it. Each build keeps its own in its build folder; only the compiled objects are shared. PlatformIO
# sets the file before it runs pre: scripts, and a later run starts with an empty build folder, so nothing is lost.
Import("env")  # noqa: F821 (SCons provides it)

env.SConsignFile(env.subst("$BUILD_DIR/.sconsign"))  # noqa: F821
