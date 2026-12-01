#!/usr/bin/env python3
"""Build the starter template against the SDK on GitHub at one commit, from an empty PlatformIO cache.

The release check of an SDK commit as an external project uses it: the template rendered with
lib_deps = https://github.com/cwbrandsdal/nivalo-esp32.git#<full commit SHA>, the pinned platform
installed into an empty PlatformIO core directory, and each reference kit built. Each build must
have resolved exactly that commit and the version its library.json promises, and produced a USB-only
image for its chip whose two OTA slots fit it. Nothing is published or changed on GitHub.

  python scripts/verify_template_release.py --sdk-commit <40-character SHA> --fresh-core-dir C:\\pio-empty

Keep the core directory's path short on Windows: the pinned Xtensa toolchain is not long-path safe.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))

from verify_registry_archives import (  # noqa: E402
    PINNED_PLATFORM,
    fresh_platformio_environment,
    preflight_windows_toolchain,
    run,
)


ROOT = Path(__file__).resolve().parents[1]
REPOSITORY = "https://github.com/cwbrandsdal/nivalo-esp32.git"
SHA = re.compile(r"^[0-9a-f]{40}$")
# The reference kits of templates/platformio and the chip each must build for.
KITS = (("featheresp32", "esp32"), ("esp32-s3-devkitc-1", "esp32s3"), ("esp32-c3-devkitm-1", "esp32c3"))


def resolved_sdk(project: Path, environment: str) -> dict[str, str]:
    """The NivaloDevice package PlatformIO installed for environment: its record, version and clone."""

    found = []
    libraries = project / ".pio/libdeps" / environment
    # A registry package keeps its record in <package>/.piopm; a git one keeps its clone and puts
    # the record in <package>/.git/.piopm.
    for metadata in [*libraries.glob("*/.piopm"), *libraries.glob("*/.git/.piopm")]:
        package = json.loads(metadata.read_text(encoding="utf-8"))
        if package.get("name") != "NivaloDevice":
            continue
        directory = metadata.parent.parent if metadata.parent.name == ".git" else metadata.parent
        manifest = json.loads((directory / "library.json").read_text(encoding="utf-8"))
        clone = directory / ".git"
        found.append(
            {
                "uri": package.get("spec", {}).get("uri") or "",
                "installed": package.get("version") or "",
                "version": manifest.get("version") or "",
                "head": git(directory, "rev-parse", "HEAD") if clone.is_dir() else "",
                "changes": git(directory, "status", "--porcelain", "--untracked-files=no") if clone.is_dir() else "",
            }
        )
    if len(found) != 1:
        raise ValueError(f"{environment}: expected one NivaloDevice package, found {len(found)}")
    return found[0]


def git(directory: Path, *arguments: str) -> str:
    return subprocess.run(
        ["git", "-C", str(directory), *arguments], check=True, capture_output=True, text=True
    ).stdout.strip()


def check_resolution(sdk: dict[str, str], commit: str, version: str, environment: str) -> None:
    # PlatformIO records a git package's source as git+<url>#<ref> and its version as
    # <library.json version>+sha.<short commit>; the clone it built must be at that commit, unchanged.
    if sdk["uri"] != f"git+{REPOSITORY}#{commit}":
        raise ValueError(f"{environment}: the SDK came from {sdk['uri']!r}, not {REPOSITORY}#{commit}")
    if sdk["head"] != commit or sdk["changes"]:
        raise ValueError(f"{environment}: the SDK's clone is at {sdk['head'] or 'no commit'}, not {commit} unchanged")
    if sdk["version"] != version:
        raise ValueError(f"{environment}: the SDK's library.json says {sdk['version']}, not {version}")
    if not sdk["installed"].startswith(f"{version}+sha.") or not commit.startswith(sdk["installed"].split("+sha.", 1)[1]):
        raise ValueError(f"{environment}: PlatformIO installed {sdk['installed']!r}, not {version} at {commit}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--sdk-commit", required=True, help="full 40-character commit SHA of the SDK release")
    parser.add_argument(
        "--version",
        default=json.loads((ROOT / "library.json").read_text(encoding="utf-8"))["version"],
        help="the version that commit's library.json must promise (default: this checkout's)",
    )
    parser.add_argument("--fresh-core-dir", type=Path, required=True, help="an empty PlatformIO core directory")
    arguments = parser.parse_args()
    if not SHA.match(arguments.sdk_commit):
        raise SystemExit("verify_template_release: --sdk-commit must be a full 40-character lowercase commit SHA")
    pio = shutil.which("pio") or shutil.which("platformio")
    if not pio:
        raise SystemExit("verify_template_release: the PlatformIO CLI is not available")

    environment = fresh_platformio_environment(arguments.fresh_core_dir)
    run(pio, "pkg", "install", "--global", "--platform", PINNED_PLATFORM, environment=environment)
    preflight_windows_toolchain(arguments.fresh_core_dir, environment)
    with tempfile.TemporaryDirectory(prefix="nivalo-template-release-") as temporary:
        project = Path(temporary) / "consumer"
        run(
            sys.executable,
            str(ROOT / "scripts/render_template.py"),
            "--output",
            str(project),
            "--sdk-commit",
            arguments.sdk_commit,
        )
        selection = [option for kit, _ in KITS for option in ("--environment", kit)]
        run(pio, "run", "--project-dir", str(project), *selection, "--jobs", "1", environment=environment)
        for kit, chip in KITS:
            check_resolution(resolved_sdk(project, kit), arguments.sdk_commit, arguments.version, kit)
            run(sys.executable, str(ROOT / "scripts/inspect_firmware_image.py"), str(project / ".pio/build" / kit), "--chip", chip)
    print(f"verified the starter template on {len(KITS)} kits from {REPOSITORY}#{arguments.sdk_commit} ({arguments.version})")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(f"verify_template_release: {error}")
