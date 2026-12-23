"""PlatformIO build script of the SDK library (library.json, build.extraScript): defines NIVALO_SDK_COMMIT
for the SDK's own sources from the git checkout it is built from, when that checkout has no changes, so
the board's birth names the commit (src/NivaloSdkCommit.h). A checkout with any change, an untracked file
included, gets none. A build without git, or from an archive, is left as it is."""

import os
import re
import subprocess

Import("env")  # noqa: F821  (PlatformIO's SCons environment of this library)


def checkout_commit(directory):
    if not os.path.exists(os.path.join(directory, ".git")):
        return None
    try:
        head = subprocess.run(["git", "-C", directory, "rev-parse", "HEAD"], capture_output=True, text=True,
                              timeout=10, check=True).stdout.strip()
        # Untracked files count too: PlatformIO compiles a new file under src/ the commit doesn't hold.
        changes = subprocess.run(["git", "-C", directory, "status", "--porcelain", "--untracked-files=normal"],
                                 capture_output=True, text=True, timeout=10, check=True).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return None
    return head if re.fullmatch(r"[0-9a-f]{40}", head) and not changes else None


try:
    # The library's own builder, which PlatformIO exports to its build script: its folder is the SDK's.
    Import("pio_lib_builder")  # noqa: F821
    commit = checkout_commit(pio_lib_builder.path)  # noqa: F821
except Exception:  # noqa: BLE001  (a PlatformIO without the export: no commit)
    commit = None
defines = [item[0] if isinstance(item, (list, tuple)) else item for item in env.get("CPPDEFINES", [])]  # noqa: F821
if commit is not None and "NIVALO_SDK_COMMIT" not in defines:
    env.Append(CPPDEFINES=[("NIVALO_SDK_COMMIT", '\\"%s\\"' % commit)])  # noqa: F821
